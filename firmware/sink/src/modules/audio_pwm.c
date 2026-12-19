/*
 * AuracastSub rev A: audio out as PWM on PWM20, P1.06 = PWM_A (OUT0), P1.07 = PWM_B (OUT1)
 * (2026-11-27). Replaces audio_i2s.c when CONFIG_AURACASTSUB_PWM_OUT=y and implements the same API
 * (audio_i2s.h), so audio_datapath.c drives it as it drove the I2S. The signal processing is
 * pwm_dsp.c; this file is the hardware and the datapath glue.
 *
 * PWM20: 16 MHz, up-down counter, COUNTERTOP 126 (63,492 Hz), DECODER.LOAD Individual (A and B get
 * different values; channels 2 and 3 have no pins), two sequence buffers of 64 periods (1.008 ms)
 * played alternately through LOOP with the LOOPSDONE -> SEQ[0].START short, so it never stops.
 * SEQSTARTED[n] interrupts: when sequence n starts, the other buffer is refilled (it plays next).
 * SEQSTARTED[0] and [1] also capture the GRTC over DPPI (audio_sync_timer.c), which times every
 * block: a block's frame_start_ts is when its first sample reaches the board's output.
 *
 * The PWM runs from power-up to power-down: at init both pins ramp together from 0 % to 50 % (the
 * common mode soft start), and afterwards silence is A = B = 50 %. Start and stop only switch the
 * input on and off, with ramps (pwm_dsp.c), so the pins never jump.
 *
 * NOT RUN ON HARDWARE (no board yet). Assumed from the nRF54L docs and the nRF52 PWM's behaviour:
 * SEQSTARTED[n] marks the start of the sequence's first period; LOOPSDONE -> SEQ[0].START
 * continues without a gap; compare values load at the start of each up-down period.
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "audio_i2s.h"
#include "audio_pwm.h"
#include "pwm_dsp.h"

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/pinctrl.h>
#include <hal/nrf_pwm.h>

#include "audio_sync_timer.h"

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(audio_pwm, CONFIG_AUDIO_DATAPATH_LOG_LEVEL);

#define PWM_NL	DT_NODELABEL(pwm20)
#define PWM_REG ((NRF_PWM_Type *)DT_REG_ADDR(PWM_NL))

BUILD_ASSERT(DT_NODE_HAS_STATUS_OKAY(PWM_NL), "AURACASTSUB_PWM_OUT needs pwm20 enabled");
BUILD_ASSERT(CONFIG_AUDIO_SAMPLE_RATE_HZ == PWM_DSP_IN_HZ, "The PWM output takes 48 kHz");
BUILD_ASSERT(IS_ENABLED(CONFIG_AUDIO_BIT_DEPTH_16), "The PWM output takes 16-bit samples");
BUILD_ASSERT(CONFIG_AUDIO_OUTPUT_CHANNELS == 2, "The PWM output takes interleaved stereo");
BUILD_ASSERT(BLOCK_SIZE_BYTES == PWM_DSP_BLK_FRAMES * 2 * sizeof(int16_t),
	     "The datapath's block must be 0.5 ms");
/* A sequence buffer lasts a whole number of microseconds (GRTC units) */
BUILD_ASSERT(PWM_DSP_SEQ_LEN * PWM_DSP_PERIOD_TICKS % 16 == 0);

/* Length of one sequence buffer in microseconds: 64 x 15.75 = 1008 */
#define SEQ_US (PWM_DSP_SEQ_LEN * PWM_DSP_PERIOD_TICKS / 16)

/* Statistics are logged this often (in sequence buffers, about a minute) */
#define STATS_FILLS 60000

PINCTRL_DT_DEFINE(PWM_NL);

enum audio_pwm_state {
	AUDIO_PWM_STATE_UNINIT,
	AUDIO_PWM_STATE_IDLE,
	AUDIO_PWM_STATE_STARTING, /* start() seen, waiting for set_next_buf() */
	AUDIO_PWM_STATE_STARTED,
};

static enum audio_pwm_state state = AUDIO_PWM_STATE_UNINIT;

static uint16_t __aligned(4) seq_vals[2][PWM_DSP_SEQ_LEN * PWM_DSP_CH];
static struct pwm_dsp dsp;
static i2s_blk_comp_callback_t blk_comp_callback;

/* The datapath's blocks: the one being played and the next one (NULL = no data) */
static const uint8_t *blk_cur;
static const uint8_t *blk_next;

/* Handed back as "released" for a block the datapath gave as NULL (an underrun): the datapath
 * treats a NULL release as an error. It only compares the pointer with its spare buffers.
 */
static const uint32_t no_data_blk[1];

/* GRTC time (us) of the first period of the buffer being filled */
static uint32_t fill_t0_us;

static struct {
	uint32_t fills;
	uint32_t late;
	uint32_t isr_max_us;
} stats;

/* Timing checks kept in RAM for a debugger (the release build has no log) */
volatile struct {
	uint32_t seq_bad;	 /* Sequence starts not 1008 us after the one before */
	int32_t seq_delta_us[8]; /* The last 8 such distances, newest at (seq_bad - 1) % 8 */
	uint32_t seq_t_us[8];
	uint32_t blk_bad;	 /* Block times not 500 +-20 us after the one before */
	int32_t blk_delta_us[8];
	int32_t blk_pos_ticks[8];
	uint32_t blk_t_us[8];
	uint32_t both;		 /* Interrupts that found both sequence events set */
	uint32_t prev_seq_us;
	uint32_t prev_blk_us;
} sub_pwm_diag;

static const int16_t *next_blk_get(void *ctx, int32_t pos_ticks)
{
	ARG_UNUSED(ctx);

	uint32_t blk_us = fill_t0_us + (uint32_t)((pos_ticks + 8) / 16);
	int32_t blk_delta = (int32_t)(blk_us - sub_pwm_diag.prev_blk_us);

	if ((blk_delta < 480) || (blk_delta > 520)) {
		uint32_t i = sub_pwm_diag.blk_bad % 8;

		sub_pwm_diag.blk_delta_us[i] = blk_delta;
		sub_pwm_diag.blk_pos_ticks[i] = pos_ticks;
		sub_pwm_diag.blk_t_us[i] = blk_us;
		sub_pwm_diag.blk_bad++;
	}
	sub_pwm_diag.prev_blk_us = blk_us;

	const uint8_t *released = blk_cur;

	blk_cur = blk_next;
	blk_next = NULL;

	if (blk_comp_callback != NULL) {
		/* The datapath calls audio_i2s_set_next_buf() from here (and may call
		 * audio_clock_set(), which changes the ratio from the next PWM period on).
		 */
		blk_comp_callback(fill_t0_us + (uint32_t)((pos_ticks + 8) / 16), NULL,
				  (released != NULL) ? (const uint32_t *)released : no_data_blk);
	}

	return (const int16_t *)blk_cur;
}

static void pwm_isr(const void *arg)
{
	ARG_UNUSED(arg);

	for (int s = 0; s < 2; s++) {
		const nrf_pwm_event_t ev = s ? NRF_PWM_EVENT_SEQSTARTED1 : NRF_PWM_EVENT_SEQSTARTED0;
		const nrf_pwm_event_t other = s ? NRF_PWM_EVENT_SEQSTARTED0 : NRF_PWM_EVENT_SEQSTARTED1;

		if (!nrf_pwm_event_check(PWM_REG, ev)) {
			continue;
		}
		nrf_pwm_event_clear(PWM_REG, ev);

		uint32_t t_start = k_cycle_get_32();

		/* Sequence s has started; the other buffer plays right after it */
		uint32_t seq_us = audio_sync_timer_frame_start_capture_get();
		int32_t seq_delta = (int32_t)(seq_us - sub_pwm_diag.prev_seq_us);

		if (seq_delta != SEQ_US) {
			uint32_t i = sub_pwm_diag.seq_bad % 8;

			sub_pwm_diag.seq_delta_us[i] = seq_delta;
			sub_pwm_diag.seq_t_us[i] = seq_us;
			sub_pwm_diag.seq_bad++;
		}
		sub_pwm_diag.prev_seq_us = seq_us;
		if (nrf_pwm_event_check(PWM_REG, other)) {
			sub_pwm_diag.both++;
		}

		fill_t0_us = seq_us + SEQ_US;
		pwm_dsp_fill(&dsp, seq_vals[s ^ 1], next_blk_get, NULL);

		if (nrf_pwm_event_check(PWM_REG, other)) {
			/* The other buffer started before it was filled */
			stats.late++;
		}

		uint32_t isr_us = k_cycle_get_32() - t_start;

		stats.isr_max_us = MAX(stats.isr_max_us, isr_us);
		if (++stats.fills >= STATS_FILLS) {
			LOG_INF("PWM out: late %u, max fill %u us, no-data blocks %u of %u, clamped %u",
				stats.late, stats.isr_max_us, dsp.no_data, dsp.blocks,
				dsp.clamp_count);
			stats.fills = 0;
			stats.late = 0;
			stats.isr_max_us = 0;
		}
	}
}

void audio_pwm_mute(bool mute)
{
	pwm_dsp_mute(&dsp, mute);
}

void audio_pwm_ratio_set(uint32_t ratio)
{
	/* One 32-bit store; the fill reads it every period */
	pwm_dsp_ratio_set(&dsp, ratio);
}

/* Prevent function from being inlined when LTO is enabled (as audio_i2s.c) */
void __noinline audio_i2s_set_next_buf(const uint8_t *tx_buf, uint32_t *rx_buf)
{
	ARG_UNUSED(rx_buf);

	/* tx_buf may be NULL: the datapath's underrun (no data for this block) */
	unsigned int key = irq_lock();

	__ASSERT_NO_MSG((state == AUDIO_PWM_STATE_STARTED) || (state == AUDIO_PWM_STATE_STARTING));

	blk_next = tx_buf;

	if (state == AUDIO_PWM_STATE_STARTING) {
		/* Both blocks given: consume from the next period on */
		state = AUDIO_PWM_STATE_STARTED;
		pwm_dsp_start(&dsp, (const int16_t *)blk_cur);
	}

	irq_unlock(key);
}

void __noinline audio_i2s_start(const uint8_t *tx_buf, uint32_t *rx_buf)
{
	ARG_UNUSED(rx_buf);

	unsigned int key = irq_lock();

	__ASSERT_NO_MSG(state == AUDIO_PWM_STATE_IDLE);

	blk_cur = tx_buf;
	blk_next = NULL;
	state = AUDIO_PWM_STATE_STARTING;

	irq_unlock(key);
}

void audio_i2s_stop(void)
{
	unsigned int key = irq_lock();

	__ASSERT_NO_MSG((state == AUDIO_PWM_STATE_STARTED) || (state == AUDIO_PWM_STATE_STARTING));

	/* The datapath's buffers are never read again; the output fades out on its own */
	pwm_dsp_stop(&dsp);
	blk_cur = NULL;
	blk_next = NULL;
	state = AUDIO_PWM_STATE_IDLE;

	irq_unlock(key);
}

void audio_i2s_blk_comp_cb_register(i2s_blk_comp_callback_t blk_comp_callback_in)
{
	blk_comp_callback = blk_comp_callback_in;
}

void audio_i2s_init(void)
{
	int ret;

	__ASSERT_NO_MSG(state == AUDIO_PWM_STATE_UNINIT);

	pwm_dsp_init(&dsp);

	/* Both buffers at 0 % on both channels, as the pins are before the PWM starts */
	for (int s = 0; s < 2; s++) {
		for (int j = 0; j < PWM_DSP_SEQ_LEN * PWM_DSP_CH; j++) {
			seq_vals[s][j] = PWM_DSP_POL;
		}
	}

	nrf_pwm_disable(PWM_REG);

	ret = pinctrl_apply_state(PINCTRL_DT_DEV_CONFIG_GET(PWM_NL), PINCTRL_STATE_DEFAULT);
	__ASSERT_NO_MSG(ret == 0);
	ARG_UNUSED(ret);

	for (uint8_t ch = 0; ch < PWM_DSP_CH; ch++) {
		nrf_pwm_channel_idle_set(PWM_REG, ch, false); /* low when not running */
	}

	nrf_pwm_configure(PWM_REG, NRF_PWM_CLK_16MHz, NRF_PWM_MODE_UP_AND_DOWN, PWM_DSP_TOP);
	nrf_pwm_decoder_set(PWM_REG, NRF_PWM_LOAD_INDIVIDUAL, NRF_PWM_STEP_AUTO);

	for (uint8_t s = 0; s < 2; s++) {
		nrf_pwm_seq_ptr_set(PWM_REG, s, seq_vals[s]);
		nrf_pwm_seq_cnt_set(PWM_REG, s, PWM_DSP_SEQ_LEN * PWM_DSP_CH);
		nrf_pwm_seq_refresh_set(PWM_REG, s, 0);
		nrf_pwm_seq_end_delay_set(PWM_REG, s, 0);
	}

	/* seq 0, seq 1, seq 0, ... 65535 times, then LOOPSDONE starts seq 0 again: endless */
	nrf_pwm_loop_set(PWM_REG, UINT16_MAX);
	nrf_pwm_shorts_set(PWM_REG, NRF_PWM_SHORT_LOOPSDONE_SEQSTART0_MASK);

	nrf_pwm_event_clear(PWM_REG, NRF_PWM_EVENT_SEQSTARTED0);
	nrf_pwm_event_clear(PWM_REG, NRF_PWM_EVENT_SEQSTARTED1);
	nrf_pwm_int_set(PWM_REG, NRF_PWM_INT_SEQSTARTED0_MASK | NRF_PWM_INT_SEQSTARTED1_MASK);

	IRQ_CONNECT(DT_IRQN(PWM_NL), DT_IRQ(PWM_NL, priority), pwm_isr, NULL, 0);
	irq_enable(DT_IRQN(PWM_NL));

	nrf_pwm_enable(PWM_REG);
	nrf_pwm_task_trigger(PWM_REG, NRF_PWM_TASK_SEQSTART0);

	state = AUDIO_PWM_STATE_IDLE;

	LOG_INF("PWM out: %u Hz, %u levels per channel, mute ramp %u ms",
		PWM_DSP_CLK_HZ / PWM_DSP_PERIOD_TICKS, PWM_DSP_TOP + 1, PWM_DSP_RAMP_MS);
}
