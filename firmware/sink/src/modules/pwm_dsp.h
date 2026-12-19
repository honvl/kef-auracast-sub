/*
 * AuracastSub rev A: audio out as PWM (2026-11-27). The signal processing, in plain C with no
 * Zephyr or nrfx calls, so the same file runs in the firmware (audio_pwm.c) and in the host test
 * (test/pwm). Hardware: hw/auracast_sub.py "audio out: PWM + LM358".
 *
 * Per 48 kHz input sample (from the datapath's 0.5 ms blocks, 24 stereo int16 frames):
 *   mono (L+R)/2 -> source: the block, or (no block) the last few ms played backwards
 *   -> mute gain, a smoothstep ramp of PWM_DSP_RAMP_MS -> 2nd-order Butterworth low-pass, 300 Hz
 * Per PWM period (63,492 Hz, 16 MHz / 252):
 *   linear interpolation at an adjustable ratio (drift compensation) -> scale and clamp to the
 *   headroom -> 2nd-order error-feedback noise shaper (NTF (1 - z^-1)^2) -> integer level q
 *   -> BD modulation: channel A compare MID + q, channel B MID - q (same polarity, both centre-
 *   aligned in the up-down counter), so A - B averages 2q / TOP x VDD and q = 0 makes A and B the
 *   same waveform.
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef _PWM_DSP_H_
#define _PWM_DSP_H_

#include <stdbool.h>
#include <stdint.h>

#ifndef PWM_DSP_RAMP_MS
#ifdef CONFIG_AURACASTSUB_PWM_RAMP_MS
#define PWM_DSP_RAMP_MS CONFIG_AURACASTSUB_PWM_RAMP_MS
#else
#define PWM_DSP_RAMP_MS 5
#endif
#endif

/* ---- PWM timing ---- */
#define PWM_DSP_CLK_HZ	     16000000 /* PWM_CLK, PRESCALER DIV_1 */
/* COUNTERTOP. Even, so that MID = TOP / 2 is a whole compare value and silence (A = B = 50 %) exists
 * with A + B = TOP; 125 would give 64.000 kHz but no exact middle.
 */
#define PWM_DSP_TOP	     126
#define PWM_DSP_MID	     (PWM_DSP_TOP / 2)
#define PWM_DSP_PERIOD_TICKS (2 * PWM_DSP_TOP) /* up-down: 252 ticks = 15.75 us, 63,492.06 Hz */
#define PWM_DSP_SEQ_LEN	     64		       /* PWM periods per sequence buffer: 1.008 ms */
#define PWM_DSP_CH	     4		       /* values per period (DECODER.LOAD = Individual) */
#define PWM_DSP_POL	     0x8000	       /* bit 15: first edge falling, duty = compare / TOP */

/* ---- input ---- */
#define PWM_DSP_IN_HZ	   48000
#define PWM_DSP_BLK_FRAMES 24 /* 0.5 ms, the datapath's block (BLK_PERIOD_US) */

/* Input samples per PWM period = IN_HZ * PERIOD_TICKS / CLK_HZ = 0.756 = 189 / 250 */
#define PWM_DSP_STEP_NUM 189
#define PWM_DSP_STEP_DEN 250
#if (PWM_DSP_IN_HZ * PWM_DSP_PERIOD_TICKS * PWM_DSP_STEP_DEN) != (PWM_DSP_CLK_HZ * PWM_DSP_STEP_NUM)
#error "PWM_DSP_STEP_NUM / PWM_DSP_STEP_DEN must equal IN_HZ * PERIOD_TICKS / CLK_HZ"
#endif

/* ---- resampler ratio: the "audio clock" of audio_clock.h in the PWM build, in ppm ---- */
#define PWM_DSP_RATIO_ONE 1000000
#define PWM_DSP_RATIO_MIN 990000  /* -1 %, as the nRF5340 audio PLL's range */
#define PWM_DSP_RATIO_MAX 1010000 /* +1 % */

/* ---- levels ----
 * int16 full scale (and the Q30 internal full scale 2^30) maps to FS = 40.75 levels, about
 * 1.45 V peak at the LM358's output (35.6 mV per level at 40 Hz), and the signal is clamped at
 * LIMIT = 42.1 levels, about 1.50 V. The analog window (hw/auracast_sub.py "audio out", review of
 * 2026-11-27): the LM358 on 6 V reaches 4.3 V at worst (VOH = VCC - 1.7 V); near ground it
 * sinks only tens of uA, so R18 (2.2k) must out-pull the load and keep it sourcing, which holds
 * down to about 0.6 V into a 10k sub input. Around the 2.40 V bias that is +1.90 / -1.80 V; full scale
 * and clamp leave 0.35-0.4 V. (Until 2026-11-27: 55.125 / 56.7 levels, 2.02 V, which did not fit.)
 * The board maps +-VDD differential to about +-2.25 V. With the clamp, the quantiser input stays
 * within +-(LIMIT + 1.5) levels, so it never saturates and the shaper error stays within half a
 * level: stable for any input.
 */
#define PWM_DSP_FS_Q16	  (163 * 65536 / 4)	     /* 40.75 levels in Q16 */
#define PWM_DSP_LIMIT_Q16 (421 * 65536 / 10)	     /* 42.1 levels */
#define PWM_DSP_KSCALE	  ((int64_t)163 << 16)	     /* Q30 -> Q16 levels: x * KSCALE >> 32 (= FS x 2^18) */
_Static_assert(PWM_DSP_KSCALE == (int64_t)PWM_DSP_FS_Q16 * 4, "PWM_DSP_KSCALE must equal PWM_DSP_FS_Q16 x 4");


/* ---- mute ramp, mirror history, zero detection ---- */
#define PWM_DSP_RAMP_LEN   (PWM_DSP_RAMP_MS * PWM_DSP_IN_HZ / 1000) /* input samples, 0 -> 1 */
#define PWM_DSP_HIST_LEN   (PWM_DSP_RAMP_LEN + 2)
/* After this many exact-zero samples into the low-pass (16 ms; its output has decayed by more
 * than 180 dB) every filter and shaper state is cleared, so the output is exactly MID / MID.
 */
#define PWM_DSP_ZERO_RESET 768
/* Common-mode soft start at power-up: both channels ramp together from 0 % to 50 % duty, one
 * compare step every 4 sequence buffers (63 steps, about 254 ms). A and B stay equal throughout.
 */
#define PWM_DSP_CM_FILLS   4

/* ---- timing offsets (16 MHz ticks), from test/pwm/pwm_test.c's models ----
 * The reported block time is when the block's first sample reaches the board's output (C31):
 *   centre of the PWM period carrying it (the waveform of each period is symmetric about it)
 * + the 300 Hz low-pass's group delay at 50 Hz (770 us; 750 us at DC)
 * + the analog path's group delay at 50 Hz (179 us: two 4.7k/10n RCs, the difference amplifier's
 *   1.6 kHz pole, 470R/100n).
 */
#define PWM_DSP_LPF_DELAY_TICKS	   (770 * 16)
#define PWM_DSP_ANALOG_DELAY_TICKS (179 * 16)
#define PWM_DSP_OUT_DELAY_TICKS                                                                    \
	(PWM_DSP_PERIOD_TICKS / 2 + PWM_DSP_LPF_DELAY_TICKS + PWM_DSP_ANALOG_DELAY_TICKS)

/**
 * @brief Get the next input block. Called from pwm_dsp_fill() only while running, when the
 *	  first sample of a new block is needed.
 *
 * @param ctx		Caller's context.
 * @param pos_ticks	When that first sample reaches the output, in 16 MHz ticks after the
 *			start of the first PWM period of the buffer being filled.
 *
 * @return 24 interleaved stereo int16 frames, or NULL for "no data" (underrun).
 */
typedef const int16_t *(*pwm_dsp_next_blk_t)(void *ctx, int32_t pos_ticks);

enum pwm_dsp_src {
	PWM_DSP_SRC_DATA,   /* samples from the blocks */
	PWM_DSP_SRC_MIRROR, /* no block: the history backwards, fading out; then zeros */
};

struct pwm_dsp {
	/* commands */
	bool muted;   /* target gain 0 (datapath not locked, or start/stop) */
	bool running; /* blocks are consumed through next_blk */

	/* input */
	const int16_t *blk; /* block being read, or NULL */
	uint8_t blk_pos;    /* next frame in blk; PWM_DSP_BLK_FRAMES = need a new block */
	enum pwm_dsp_src src;
	int16_t hist[PWM_DSP_HIST_LEN]; /* pre-gain mono samples (frozen while mirroring) */
	uint16_t hist_w;
	uint16_t mir;
	uint16_t mir_left;
	uint16_t g; /* gain position 0..PWM_DSP_RAMP_LEN */
	int32_t ge; /* gain, Q15, smoothstep of g */
	uint32_t zero_run;

	/* 300 Hz low-pass, DF1, Q30 */
	int32_t x1, x2, y1, y2;

	/* resampler */
	uint32_t step; /* input samples per PWM period, Q32 */
	uint32_t mu;   /* position between y_prev and y_cur, Q32 */
	int32_t y_prev, y_cur;

	/* noise shaper, Q16 */
	int32_t e1, e2;

	/* common mode (compare value of both channels at silence) */
	uint8_t cm;
	uint8_t cm_div;

	/* statistics (read only) */
	uint32_t in_count;    /* input samples taken since init */
	uint32_t clamp_count; /* PWM periods clamped at the headroom limit */
	uint32_t blocks;      /* blocks requested */
	uint32_t no_data;     /* of which "no data" */
};

/** Set up silent and muted, outputs at 0 % (common-mode soft start pending), ratio 1. */
void pwm_dsp_init(struct pwm_dsp *d);

/** Resampler ratio in ppm of nominal (clamped to PWM_DSP_RATIO_MIN..MAX). Higher = input consumed
 *  faster, i.e. blocks complete sooner, like a faster audio clock.
 */
void pwm_dsp_ratio_set(struct pwm_dsp *d, uint32_t ratio);

/** Mute (ramp to silence) or unmute (ramp up). */
void pwm_dsp_mute(struct pwm_dsp *d, bool mute);

/** Start consuming blocks: @p first is read now, the next ones come from next_blk. */
void pwm_dsp_start(struct pwm_dsp *d, const int16_t *first);

/** Stop consuming blocks at once (the current block is dropped, never read again); the output
 *  continues the last samples backwards and fades out.
 */
void pwm_dsp_stop(struct pwm_dsp *d);

/** Fill one sequence buffer: PWM_DSP_SEQ_LEN periods x 4 values (channels 2 and 3 are left as
 *  they are). @p next_blk is only called while running.
 */
void pwm_dsp_fill(struct pwm_dsp *d, uint16_t *vals, pwm_dsp_next_blk_t next_blk, void *ctx);

#endif /* _PWM_DSP_H_ */
