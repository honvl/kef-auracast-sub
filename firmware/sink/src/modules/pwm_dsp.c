/*
 * AuracastSub rev A: audio out as PWM, the signal processing (2026-11-27). See pwm_dsp.h.
 * No Zephyr or nrfx calls: test/pwm builds this same file on the PC.
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "pwm_dsp.h"

#include <stddef.h>
#include <string.h>

/* 2nd-order Butterworth low-pass, fc = 300 Hz at 48 kHz (bilinear transform, RBJ form), Q30.
 * a1 = -1.9444776578, a2 = 0.9459779362, b0 = b2 = 0.0003750696, b1 = 2 b0.
 * B0 = (2^30 + A1 + A2) / 4 exactly, so the DC gain is exactly 1. -0.78 dB at 200 Hz, -3 dB at
 * 300 Hz, -21 dB at 1 kHz, -40 dB at 3 kHz. Checked by test/pwm (lpf_check).
 */
#define LPF_A1 (-2087866987)
#define LPF_A2 1015736075
#define LPF_B0 402728

#ifdef PWM_DSP_TEST
/* Host test hooks (test/pwm/pwm_test.c): every input sample and every PWM period */
void pwm_dsp_test_in(const struct pwm_dsp *d, int32_t x, int32_t xg);
void pwm_dsp_test_out(const struct pwm_dsp *d, int32_t u, int32_t q);
#define TEST_IN(d, x, xg) pwm_dsp_test_in(d, x, xg)
#define TEST_OUT(d, u, q) pwm_dsp_test_out(d, u, q)
#else
#define TEST_IN(d, x, xg)
#define TEST_OUT(d, u, q)
#endif

void pwm_dsp_init(struct pwm_dsp *d)
{
	memset(d, 0, sizeof(*d));
	d->muted = true;
	d->running = false;
	d->blk = NULL;
	d->blk_pos = PWM_DSP_BLK_FRAMES;
	d->src = PWM_DSP_SRC_MIRROR;
	d->mir_left = 0;
	d->zero_run = PWM_DSP_ZERO_RESET; /* states are zero already */
	d->cm = 0;
	pwm_dsp_ratio_set(d, PWM_DSP_RATIO_ONE);
}

void pwm_dsp_ratio_set(struct pwm_dsp *d, uint32_t ratio)
{
	if (ratio < PWM_DSP_RATIO_MIN) {
		ratio = PWM_DSP_RATIO_MIN;
	} else if (ratio > PWM_DSP_RATIO_MAX) {
		ratio = PWM_DSP_RATIO_MAX;
	}

	/* 0.756 * ratio / 1e6 in Q32; at most 1.01e6 * 2^32 * 189 = 8.2e17, fits */
	d->step = (uint32_t)((((uint64_t)ratio << 32) * PWM_DSP_STEP_NUM) /
			     ((uint64_t)PWM_DSP_STEP_DEN * PWM_DSP_RATIO_ONE));
}

void pwm_dsp_mute(struct pwm_dsp *d, bool mute)
{
	d->muted = mute;
}

void pwm_dsp_start(struct pwm_dsp *d, const int16_t *first)
{
	d->blk = first;
	d->blk_pos = 0;
	d->running = true;
}

void pwm_dsp_stop(struct pwm_dsp *d)
{
	d->running = false;
	d->blk = NULL;
}

/* Gain in Q15 for position g: smoothstep 3p^2 - 2p^3, so the ramp starts and ends with zero slope */
static int32_t gain_q15(uint32_t g)
{
	if (g == 0) {
		return 0;
	}
	if (g >= PWM_DSP_RAMP_LEN) {
		return 32768;
	}

	uint32_t p = (g * 32768u + PWM_DSP_RAMP_LEN / 2) / PWM_DSP_RAMP_LEN; /* Q15 */
	uint32_t p2 = (p * p) >> 15;

	return (int32_t)((p2 * ((3u * 32768u - 2u * p) >> 1)) >> 14);
}

/*
 * Take the next input sample (in_count advances by one) and return the low-pass output, Q30.
 * j and mu tell where the PWM output is when this sample is taken: it is the sample that the
 * output reaches (1 - mu) / step periods after period j of the buffer being filled.
 */
static int32_t in_sample(struct pwm_dsp *d, unsigned int j, uint32_t mu,
			 pwm_dsp_next_blk_t next_blk, void *ctx)
{
	if (d->blk_pos >= PWM_DSP_BLK_FRAMES) {
		d->blk_pos = 0;
		if (d->running) {
			int32_t pos = (int32_t)(j * PWM_DSP_PERIOD_TICKS) +
				      (int32_t)((((uint64_t)1 << 32) - mu) * PWM_DSP_PERIOD_TICKS /
						d->step) +
				      PWM_DSP_OUT_DELAY_TICKS;

			d->blk = next_blk(ctx, pos);
			d->blocks++;
			if (d->blk == NULL) {
				d->no_data++;
			}
		} else {
			d->blk = NULL;
		}
	}

	const int16_t *b = d->blk;
	int32_t x = 0;

	if (b != NULL) {
		x = ((int32_t)b[2 * d->blk_pos] + (int32_t)b[2 * d->blk_pos + 1]) >> 1;
	}
	d->blk_pos++;
	d->in_count++;

	/* Source. A missing block starts the mirror: the last samples played backwards
	 * (..., x[n-2], x[n-1], x[n-1], x[n-2], ...), so the waveform stays continuous while it fades.
	 * Data comes back only once the gain is at zero, so switching never steps.
	 */
	if (d->src == PWM_DSP_SRC_DATA) {
		if (b == NULL) {
			d->src = PWM_DSP_SRC_MIRROR;
			d->mir = d->hist_w;
			d->mir_left = PWM_DSP_HIST_LEN;
		}
	} else if ((b != NULL) && (d->g == 0)) {
		d->src = PWM_DSP_SRC_DATA;
	}

	if (d->src == PWM_DSP_SRC_DATA) {
		d->hist[d->hist_w] = (int16_t)x;
		d->hist_w = (d->hist_w + 1 < PWM_DSP_HIST_LEN) ? (d->hist_w + 1) : 0;
	} else if ((d->g > 0) && (d->mir_left > 0)) {
		d->mir = (d->mir > 0) ? (d->mir - 1) : (PWM_DSP_HIST_LEN - 1);
		d->mir_left--;
		x = d->hist[d->mir];
	} else {
		x = 0;
	}

	/* Mute ramp */
	uint32_t target = ((d->src == PWM_DSP_SRC_DATA) && !d->muted) ? PWM_DSP_RAMP_LEN : 0;

	if (d->g != target) {
		d->g += (d->g < target) ? 1 : -1;
		d->ge = gain_q15(d->g);
	}

	int32_t xg = x * d->ge; /* Q15 x Q15 = Q30, |xg| <= 2^30 */

	TEST_IN(d, x, xg);

	/* Exact silence: clear every state, so A and B become identical */
	if (xg == 0) {
		if (d->zero_run < PWM_DSP_ZERO_RESET) {
			if (++d->zero_run == PWM_DSP_ZERO_RESET) {
				d->x1 = d->x2 = d->y1 = d->y2 = 0;
				d->y_prev = 0;
				d->e1 = d->e2 = 0;
				return 0;
			}
		} else {
			return 0; /* states are zero: the low-pass gives zero */
		}
	} else {
		d->zero_run = 0;
	}

	/* 300 Hz low-pass. |a1 y1| <= 2^61, the sum fits in 64 bits. */
	int64_t acc = (int64_t)LPF_B0 * ((int64_t)xg + 2 * (int64_t)d->x1 + (int64_t)d->x2) -
		      (int64_t)LPF_A1 * d->y1 - (int64_t)LPF_A2 * d->y2;
	int32_t y = (int32_t)((acc + (1 << 29)) >> 30);

	d->x2 = d->x1;
	d->x1 = xg;
	d->y2 = d->y1;
	d->y1 = y;

	return y;
}

void pwm_dsp_fill(struct pwm_dsp *d, uint16_t *vals, pwm_dsp_next_blk_t next_blk, void *ctx)
{
	/* Common mode soft start (power-up only): A = B = cm, q held at 0 */
	if (d->cm < PWM_DSP_MID) {
		if (++d->cm_div >= PWM_DSP_CM_FILLS) {
			d->cm_div = 0;
			d->cm++;
		}
	}

	const uint32_t cm = d->cm;
	const bool hold_q = (cm < PWM_DSP_MID);

	for (unsigned int j = 0; j < PWM_DSP_SEQ_LEN; j++) {
		/* Resampler: the output is at input time (index of y_prev) + mu */
		uint32_t mu = d->mu + d->step;

		if (mu < d->mu) {
			/* Passed y_cur: take the next input sample. next_blk may run here and
			 * change d->step (drift compensation); it is read again next period.
			 */
			d->y_prev = d->y_cur;
			d->y_cur = in_sample(d, j, mu, next_blk, ctx);
		}
		d->mu = mu;

		int32_t q = 0;

		/* Past the zero reset every state is zero and q is 0: skip the arithmetic */
		if (d->zero_run < PWM_DSP_ZERO_RESET) {
			/* Linear interpolation, Q30 */
			int32_t z = d->y_prev +
				    (int32_t)((((int64_t)d->y_cur - d->y_prev) * (int64_t)(mu >> 1)) >> 31);

			/* Q30 -> Q16 levels, clamp at the headroom limit */
			int32_t u = (int32_t)(((int64_t)z * PWM_DSP_KSCALE) >> 32);

			if (u > PWM_DSP_LIMIT_Q16) {
				u = PWM_DSP_LIMIT_Q16;
				d->clamp_count++;
			} else if (u < -PWM_DSP_LIMIT_Q16) {
				u = -PWM_DSP_LIMIT_Q16;
				d->clamp_count++;
			}

			/* Error feedback, NTF (1 - z^-1)^2: q = u + e - 2 e1 + e2 */
			int32_t v = u - 2 * d->e1 + d->e2;

			q = (v + 0x8000) >> 16;
			d->e2 = d->e1;
			d->e1 = (q << 16) - v;

			if (hold_q) {
				q = 0;
			}

			TEST_OUT(d, u, q);
		} else {
			TEST_OUT(d, 0, 0);
		}

		/* BD modulation: A = cm + q, B = cm - q, same polarity, centre-aligned */
		uint32_t a = (uint32_t)((int32_t)cm + q) | PWM_DSP_POL;
		uint32_t b = (uint32_t)((int32_t)cm - q) | PWM_DSP_POL;

		vals[PWM_DSP_CH * j] = (uint16_t)a;
		vals[PWM_DSP_CH * j + 1] = (uint16_t)b;
	}
}
