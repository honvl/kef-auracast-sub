/*
 *  Copyright (c) 2021, PACKETCRAFT, INC.
 *
 *  SPDX-License-Identifier: LicenseRef-PCFT
 */

#include "audio_datapath.h"

#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <zephyr/zbus/zbus.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <contin_array.h>
#include <tone.h>
#include <pcm_mix.h>

#include "zbus_common.h"
#include "macros_common.h"
#include "led_assignments.h"
#include "led.h"
#include "audio_i2s.h"
#include "sw_codec_select.h"
#include "audio_system.h"
#include "streamctrl.h"
#include "sd_card_playback.h"
#include "audio_clock.h"
#include "audio_sync_timer.h"
#include "sub_out.h"

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(audio_datapath, CONFIG_AUDIO_DATAPATH_LOG_LEVEL);

/*
 * Terminology
 *   - sample: signed integer of audio waveform amplitude
 *   - sample FIFO: circular array of raw audio samples
 *   - block: set of raw audio samples exchanged with I2S
 *   - frame: encoded audio packet exchanged with connectivity
 */

#define BLK_PERIOD_US 500

/* Total sample FIFO period in microseconds */
#define FIFO_CHANNELS_MAX   MAX(CONFIG_AUDIO_INPUT_CHANNELS, CONFIG_AUDIO_OUTPUT_CHANNELS)
#define FIFO_SMPL_PERIOD_US (CONFIG_AUDIO_MAX_PRES_DLY_US * FIFO_CHANNELS_MAX)
#define FIFO_NUM_BLKS	    NUM_BLKS(FIFO_SMPL_PERIOD_US)
#define MAX_FIFO_SIZE                                                                              \
	(FIFO_NUM_BLKS * BLK_SIZE_SAMPLES(CONFIG_AUDIO_SAMPLE_RATE_HZ) * FIFO_CHANNELS_MAX)

/* Number of audio blocks given a duration */
#define NUM_BLKS(d) ((d) / BLK_PERIOD_US)
/* Single audio block size in number of samples */
/* clang-format off */
#define BLK_SIZE_SAMPLES(r) (((r)*BLK_PERIOD_US) / USEC_PER_SEC)
/* clang-format on */
/* Increment sample FIFO index by one block */
#define NEXT_IDX(i) (((i) < (FIFO_NUM_BLKS - 1)) ? ((i) + 1) : 0)
/* Decrement sample FIFO index by one block */
#define PREV_IDX(i) (((i) > 0) ? ((i) - 1) : (FIFO_NUM_BLKS - 1))

#define NUM_BLKS_IN_FRAME	   NUM_BLKS(CONFIG_AUDIO_FRAME_DURATION_US)
#define BLK_MONO_NUM_SAMPS	   BLK_SIZE_SAMPLES(CONFIG_AUDIO_SAMPLE_RATE_HZ)
#define BLK_MULTI_CHAN_NUM_SAMPS   (BLK_MONO_NUM_SAMPS * CONFIG_AUDIO_OUTPUT_CHANNELS)

/* Number of octets in a single audio block */
#define BLK_MONO_SIZE_OCTETS	   (BLK_MONO_NUM_SAMPS * CONFIG_AUDIO_BIT_DEPTH_OCTETS)
#define BLK_MULTI_CHAN_SIZE_OCTETS (BLK_MULTI_CHAN_NUM_SAMPS * CONFIG_AUDIO_BIT_DEPTH_OCTETS)

/* Number of decoder buffers. */
#define FIFO_NUM_BUFS 2

/* How many function calls before moving on with drift compensation */
#define DRIFT_COMP_WAITING_CNT (DRIFT_MEAS_PERIOD_US / BLK_PERIOD_US)
/* How much data to be collected before moving on with presentation compensation */
#define PRES_COMP_NUM_DATA_PTS (DRIFT_MEAS_PERIOD_US / CONFIG_AUDIO_FRAME_DURATION_US)
/* How many microseconds two timestamps can be apart before they are considered
 * non-consecutive
 */
#define CONSECUTIVE_TS_LIMIT_US                                                                    \
	(CONFIG_AUDIO_FRAME_DURATION_US + (CONFIG_AUDIO_FRAME_DURATION_US / 2))

/* Use nanoseconds to reduce rounding errors */
/* clang-format off */
/* AuracastSub port: the gain now comes from audio_clock.h (nRF5340 audio PLL or nRF54L I2S divider) */
#define APLL_FREQ_ADJ(t) AUDIO_CLOCK_FREQ_ADJ(t)
/* clang-format on */

#define DRIFT_MEAS_PERIOD_US	   150000
#define DRIFT_ERR_THRESH_LOCK	   16
#define DRIFT_ERR_THRESH_UNLOCK	   32
/* To get smaller corrections */
#define DRIFT_REGULATOR_DIV_FACTOR 2

/* How often to print under-run warning */
#define LOG_INTERVAL_BLKS 5000

/* AuracastSub port: the I2S RX pool is only filled while the encoder runs. A receive-only headset
 * (no microphone path) never starts it, so one frame keeps the pool defined without its 23 KB;
 * this is what lets the app fit the nRF54L10's 192 KB of RAM.
 */
#if (CONFIG_AUDIO_DEV == HEADSET) && !defined(CONFIG_STREAM_BIDIRECTIONAL)
#define POOL_I2S_RX_FRAMES 1
#else
#define POOL_I2S_RX_FRAMES (FIFO_NUM_BLKS / CONFIG_FIFO_FRAME_SPLIT_NUM)
#endif

NET_BUF_POOL_FIXED_DEFINE(pool_i2s_rx, POOL_I2S_RX_FRAMES,
			  (BLK_MULTI_CHAN_SIZE_OCTETS * CONFIG_FIFO_FRAME_SPLIT_NUM),
			  sizeof(struct audio_metadata), NULL);
NET_BUF_POOL_FIXED_DEFINE(audio_pcm_pool, FIFO_NUM_BUFS, PCM_NUM_BYTES_MULTI_CHAN,
			  sizeof(struct audio_metadata), NULL);

static atomic_t drop_next_block;

/* AuracastSub: minimum delay (2026-12-18): as close to 0 as the firmware can play, like KEF's own
 * KW1 receiver, decoding as soon as one of the two channel packets is heard.
 * The broadcast's presentation delay (40 ms on the LG TV) is not used for the timing: every frame
 * is played sub_dly_min_us + sub_pres_trim_us after its timestamp. Both are kept outside ctrl_blk,
 * which audio_datapath_init() clears.
 *
 * sub_dly_min_us may be negative: a frame's timestamp is the end of the BIG event that carries it,
 * after the last repeat of every frame of the ISO interval, and the first copy is on the air about
 * 10 ms before that. So the delay is a choice of how many of the repeats to wait for:
 *   - the reorder stage (le_audio_rx.c) passes a frame on sub_decode_margin_us before it is
 *     played, with the channels that have come by then;
 *   - one channel is enough: the sub gets mono, and sub_out_mono_sum() takes the channel that
 *     came when the other is missing.
 * sub_dly_diag (below) and sub_arr_diag (le_audio_rx.c) show what a setting costs. To change it on
 * a running board through the debugger: write sub_dly_min_us or sub_decode_margin_us, then 1 to
 * sub_pres_trim_changed.
 *
 * The trim (sub_cfg.c: a setting in flash, written over Bluetooth) adds delay on top, for a
 * setup where the minimum is too early.
 *
 * The automatic part (2026-12-18: the board works it out for each source) is
 * added too: the reorder stage raises it when a source's last repeats keep coming too late for
 * the minimum (le_audio_rx.c, "dly_auto").
 */
#define SUB_DLY_FLOOR_US (-10000)
/* volatile and not static: nothing in the firmware writes it, and the debugger must be able to */
volatile int32_t sub_dly_min_us = CONFIG_AURACASTSUB_DELAY_MIN_US;
static int32_t sub_pres_trim_us = CONFIG_AURACASTSUB_DELAY_TRIM_MS * 1000;
static int32_t sub_pres_auto_us;
/* Set when either changes: the datapath thread then measures and moves the FIFO again */
static atomic_t sub_pres_trim_changed;

/* How much of the delay is used, kept in RAM for a debugger (the release build has no log).
 * Cleared whenever the delay changes.
 */
volatile struct {
	int32_t delay_us;	 /* The delay in use; negative: before the timestamp */
	uint32_t frames;	 /* Frames written to the output FIFO while locked */
	uint32_t decode_max_us;	 /* Longest decode of one frame (all channels, resampling) */
	int32_t slack_min_us;	 /* Least time between a frame reaching the FIFO and being played */
	int32_t slack_last_us;	 /* The same for the newest frame */
	uint32_t slack_under_4ms; /* Frames that reached the FIFO under 4 ms before being played */
	uint32_t decode_sum_us;	 /* Decode time of all the frames counted, for the average */
} sub_dly_diag;

/* AuracastSub (2026-12-18): the play time is kept, not only set.
 * Nordic's presentation compensation measures the delay once and then stays "locked" whatever
 * happens. Every block the output runs dry (the CPU was busy, a frame came late) plays the rest
 * 0.5 ms later, for good: seen on rev C at 56 to 65 ms where 6.5 ms was set, still "locked",
 * until the board was restarted. So while locked the delay is compared with the wanted one every
 * frame. Off by SUB_RELOCK_ERR_US or more for hold_frames frames in a row: measure and move the
 * FIFO again (the output mutes about half a second, as for a trim change). hold_frames starts
 * at 1 s and doubles with every relock, up to 5 minutes, so a board that cannot hold the delay
 * (a decode margin too short for the source) is not muted all the time; SUB_RELOCK_CALM_FRAMES
 * in a row within the limit put it back to 1 s. Kept outside ctrl_blk, which
 * audio_datapath_init() clears; not static, for the debugger.
 */
#define SUB_RELOCK_ERR_US	   750
#define SUB_RELOCK_HOLD_MIN_FRAMES 100
#define SUB_RELOCK_HOLD_MAX_FRAMES 30000
#define SUB_RELOCK_CALM_FRAMES	   60000
volatile struct {
	uint32_t relocks;     /* Times the delay was off and was set again */
	uint32_t off_frames;  /* Frames in a row with the delay off */
	uint32_t calm_frames; /* Frames in a row with the delay within the limit */
	uint32_t hold_frames; /* Frames the delay must be off before the next relock */
	int32_t last_err_us;  /* Wanted minus measured delay, newest frame */
} sub_relock_diag = {.hold_frames = SUB_RELOCK_HOLD_MIN_FRAMES};

enum drift_comp_state {
	DRIFT_STATE_INIT,   /* Waiting for data to be received */
	DRIFT_STATE_CALIB,  /* Calibrate and zero out local delay */
	DRIFT_STATE_OFFSET, /* Adjust I2S offset relative to SDU Reference */
	DRIFT_STATE_LOCKED  /* Drift compensation locked - Minor corrections */
};

static const char *const drift_comp_state_names[] = {
	"INIT",
	"CALIB",
	"OFFSET",
	"LOCKED",
};

enum pres_comp_state {
	PRES_STATE_INIT,  /* Initialize presentation compensation */
	PRES_STATE_MEAS,  /* Measure presentation delay */
	PRES_STATE_WAIT,  /* Wait for some time */
	PRES_STATE_LOCKED /* Presentation compensation locked */
};

static const char *const pres_comp_state_names[] = {
	"INIT",
	"MEAS",
	"WAIT",
	"LOCKED",
};

static struct {
	bool datapath_initialized;
	bool stream_started;
	void *decoded_data;

	struct {
		struct k_msgq *audio_q;
	} in;

	struct {
#if CONFIG_AUDIO_BIT_DEPTH_16
		int16_t __aligned(sizeof(uint32_t)) fifo[MAX_FIFO_SIZE];
#elif CONFIG_AUDIO_BIT_DEPTH_32
		int32_t __aligned(sizeof(uint32_t)) fifo[MAX_FIFO_SIZE];
#endif
		uint16_t prod_blk_idx; /* Output producer audio block index */
		uint16_t cons_blk_idx; /* Output consumer audio block index */
		uint32_t prod_blk_ts[FIFO_NUM_BLKS];
		/* Statistics */
		uint32_t total_blk_underruns;
	} out;

	uint32_t prev_drift_sdu_ref_us;
	uint32_t prev_pres_sdu_ref_us;
	uint32_t current_pres_dly_us;

	struct {
		enum drift_comp_state state: 8;
		uint16_t ctr; /* Count func calls. Used for waiting */
		uint32_t meas_start_time_us;
		uint32_t center_freq;
		bool enabled;
	} drift_comp;

	struct {
		enum pres_comp_state state: 8;
		uint16_t ctr; /* Count func calls. Used for collecting data points and waiting */
		int32_t sum_err_dly_us;
		uint32_t pres_delay_us;
		bool enabled;
	} pres_comp;
} ctrl_blk;

/**
 * @brief	Get the current number of blocks in the output buffer.
 */
static int filled_blocks_get(void)
{
	if (ctrl_blk.out.cons_blk_idx < ctrl_blk.out.prod_blk_idx) {
		return ctrl_blk.out.prod_blk_idx - ctrl_blk.out.cons_blk_idx;
	} else if (ctrl_blk.out.cons_blk_idx > ctrl_blk.out.prod_blk_idx) {
		return (FIFO_NUM_BLKS - ctrl_blk.out.cons_blk_idx) + ctrl_blk.out.prod_blk_idx;
	} else {
		return 0;
	}
}

static struct audio_metadata i2s_meta = {.data_coding = PCM,
					 .data_len_us = BLK_PERIOD_US,
					 .sample_rate_hz = CONFIG_AUDIO_SAMPLE_RATE_HZ,
					 .bits_per_sample = CONFIG_AUDIO_BIT_DEPTH_BITS,
					 .carried_bits_per_sample = CONFIG_AUDIO_BIT_DEPTH_BITS,
					 .bytes_per_location = BLK_MONO_SIZE_OCTETS,
					 .interleaved = true,
					 .locations = BT_AUDIO_LOCATION_FRONT_LEFT |
						      BT_AUDIO_LOCATION_FRONT_RIGHT,
					 .bad_data = 0};

static bool tone_active;
/* Buffer which can hold max 1 period test tone at 100 Hz */
static uint16_t test_tone_buf[CONFIG_AUDIO_SAMPLE_RATE_HZ / 100];
static size_t test_tone_size;

/* Upon first received audio frame, the delta will be invalid (as there is no
 * previous value to compare it to). Hence, this function only prints LOG_ERR
 * if there are repeated consecutive errors.
 */
static uint32_t consec_invalid_ts_deltas;

/**
 * @brief	Calculate error between sdu_ref and frame_start_ts_us.
 *
 * @note	Used to adjust audio clock to account for drift.
 *
 * @param	sdu_ref_us	Timestamp for SDU.
 * @param	frame_start_ts_us	Timestamp for I2S.
 *
 * @return	Error in microseconds (err_us).
 */
static int32_t err_us_calculate(uint32_t sdu_ref_us, uint32_t frame_start_ts_us)
{
	bool err_neg = false;

	/* AuracastSub: the difference of the two 32-bit microsecond times, so that it stays right
	 * when the clock wraps (every 71.6 minutes). Nordic's code widened each time to 64 bits
	 * first, which is off by 2^32 (296 us after the modulo) while the two are on different
	 * sides of the wrap.
	 */
	int64_t total_err = (int32_t)(sdu_ref_us - frame_start_ts_us);

	/* Store sign for later use, since remainder operation is undefined for
	 * negatives
	 */
	if (total_err < 0) {
		err_neg = true;
		total_err *= -1;
	}

	/* Check diff below 1000 us, diff above 1000 us is fixed later on */
	int32_t err_us = total_err % BLK_PERIOD_US;

	if (err_us > (BLK_PERIOD_US / 2)) {
		err_us = err_us - BLK_PERIOD_US;
	}

	/* Restore the sign */
	if (err_neg) {
		err_us *= -1;
	}

	return err_us;
}

/* AuracastSub: a reading over the unlock limit no longer drops the lock at once (Nordic's code
 * did, and the output is muted until the lock is back: a dropout of a second or more for one
 * reading). The clock is steered with the error held at the limit, and the lock is given up only
 * when the readings stay over the limit for this many checks in a row (3 s). Half a block, the
 * most the error can be, is steered back in six checks.
 */
#define DRIFT_OUT_OF_RANGE_CNT_MAX 20

/* What the readings over the limit looked like, kept in RAM for a debugger (the release build has
 * no log): the last 8 episodes, newest at (outs - 1) % 8.
 */
extern volatile uint32_t sub_ts_base_us; /* broadcast_sink.c: the SDU timestamps' base */

volatile struct {
	uint32_t outs;		  /* Episodes: a reading over the limit after one within it */
	int32_t err_us[8];	  /* Error that was over the limit (already halved) */
	uint32_t sdu_ref_us[8];	  /* The frame timestamp it was measured against */
	uint32_t frame_start_us[8]; /* The output block's time */
	int32_t prev_err_us[8];	  /* The same at the check before, 150 ms earlier */
	uint32_t prev_frame_start_us[8];
	uint32_t base_us[8];	  /* The timestamps' base now and at the check before */
	uint32_t prev_base_us[8];
	uint32_t freq[8];	  /* The audio clock setting before this check */
	/* The check before */
	int32_t last_err_us;
	uint32_t last_frame_start_us;
	uint32_t last_base_us;
	uint32_t last_freq;
	uint32_t held;		  /* Readings over the limit that kept the lock */
	uint32_t unlocks;	  /* Times the lock was given up */
	int32_t after_us[8][6];	  /* The six readings after each episode's first */
	uint32_t after_cnt;	  /* How many of the newest episode's are in */
	uint32_t run;		  /* Readings over the limit in a row now */
} sub_drift_diag;

static void drift_comp_state_set(enum drift_comp_state new_state)
{
	if (new_state == ctrl_blk.drift_comp.state) {
		LOG_WRN("Trying to change to the same drift compensation state");
		return;
	}

	ctrl_blk.drift_comp.state = new_state;
	LOG_INF("Drft comp state: %s", drift_comp_state_names[new_state]);
}

/**
 * @brief	Adjust frequency of HFCLKAUDIO to get audio in sync.
 *
 * @note	The audio sync is based on sdu_ref_us.
 *
 * @param	frame_start_ts_us	I2S frame start timestamp.
 */
static inline void audio_datapath_drift_compensation(uint32_t frame_start_ts_us)
{
	int ret;

	if (CONFIG_AUDIO_DEV == HEADSET) {
		/** For headsets we do not use the timestamp gotten from hci_tx_sync_get to
		 * adjust for drift
		 */
		ctrl_blk.prev_drift_sdu_ref_us = ctrl_blk.prev_pres_sdu_ref_us;
	}
	switch (ctrl_blk.drift_comp.state) {
	case DRIFT_STATE_INIT: {
		/* Check if audio data has been received */
		if (ctrl_blk.prev_drift_sdu_ref_us) {
			ctrl_blk.drift_comp.meas_start_time_us = ctrl_blk.prev_drift_sdu_ref_us;

			drift_comp_state_set(DRIFT_STATE_CALIB);
		}

		break;
	}
	case DRIFT_STATE_CALIB: {
		if (++ctrl_blk.drift_comp.ctr < DRIFT_COMP_WAITING_CNT) {
			/* Waiting */
			return;
		}

		ctrl_blk.drift_comp.ctr = 0;

		int32_t err_us = DRIFT_MEAS_PERIOD_US - (ctrl_blk.prev_drift_sdu_ref_us -
							 ctrl_blk.drift_comp.meas_start_time_us);

		int32_t freq_adj = APLL_FREQ_ADJ(err_us);

		ctrl_blk.drift_comp.center_freq = APLL_FREQ_CENTER + freq_adj;

		if ((ctrl_blk.drift_comp.center_freq > (APLL_FREQ_MAX)) ||
		    (ctrl_blk.drift_comp.center_freq < (APLL_FREQ_MIN))) {
			LOG_DBG("Invalid center frequency, re-calculating");
			drift_comp_state_set(DRIFT_STATE_INIT);
			return;
		}

		ret = audio_clock_set(ctrl_blk.drift_comp.center_freq);
		if (ret) {
			LOG_ERR("Failed to set audio clock frequency");
			return;
		}

		drift_comp_state_set(DRIFT_STATE_OFFSET);

		break;
	}
	case DRIFT_STATE_OFFSET: {
		if (++ctrl_blk.drift_comp.ctr < DRIFT_COMP_WAITING_CNT) {
			/* Waiting */
			return;
		}

		ctrl_blk.drift_comp.ctr = 0;

		int32_t err_us =
			err_us_calculate(ctrl_blk.prev_drift_sdu_ref_us, frame_start_ts_us);

		err_us /= DRIFT_REGULATOR_DIV_FACTOR;
		int32_t freq_adj = APLL_FREQ_ADJ(err_us);

		ret = audio_clock_set(ctrl_blk.drift_comp.center_freq + freq_adj);
		if (ret) {
			LOG_ERR("Failed to set audio clock frequency");
			return;
		}

		if ((err_us < DRIFT_ERR_THRESH_LOCK) && (err_us > -DRIFT_ERR_THRESH_LOCK)) {
			drift_comp_state_set(DRIFT_STATE_LOCKED);
		}

		break;
	}
	case DRIFT_STATE_LOCKED: {
		if (++ctrl_blk.drift_comp.ctr < DRIFT_COMP_WAITING_CNT) {
			/* Waiting */
			return;
		}

		ctrl_blk.drift_comp.ctr = 0;

		int32_t err_us =
			err_us_calculate(ctrl_blk.prev_drift_sdu_ref_us, frame_start_ts_us);

		err_us /= DRIFT_REGULATOR_DIV_FACTOR;

		bool out_of_range =
			(err_us > DRIFT_ERR_THRESH_UNLOCK) || (err_us < -DRIFT_ERR_THRESH_UNLOCK);

		if (out_of_range) {
			if (sub_drift_diag.run == 0) {
				uint32_t i = sub_drift_diag.outs % 8;

				sub_drift_diag.err_us[i] = err_us;
				sub_drift_diag.sdu_ref_us[i] = ctrl_blk.prev_drift_sdu_ref_us;
				sub_drift_diag.frame_start_us[i] = frame_start_ts_us;
				sub_drift_diag.prev_err_us[i] = sub_drift_diag.last_err_us;
				sub_drift_diag.prev_frame_start_us[i] =
					sub_drift_diag.last_frame_start_us;
				sub_drift_diag.base_us[i] = sub_ts_base_us;
				sub_drift_diag.prev_base_us[i] = sub_drift_diag.last_base_us;
				sub_drift_diag.freq[i] = sub_drift_diag.last_freq;
				sub_drift_diag.outs++;
				sub_drift_diag.after_cnt = 0;
			}
			sub_drift_diag.run++;
		} else {
			sub_drift_diag.run = 0;
		}
		if (!(out_of_range && sub_drift_diag.run == 1) && sub_drift_diag.outs > 0 &&
		    sub_drift_diag.after_cnt < 6) {
			sub_drift_diag.after_us[(sub_drift_diag.outs - 1) % 8]
					       [sub_drift_diag.after_cnt++] = err_us;
		}

		/* Steer with the error held at the limit */
		int32_t steer_us =
			CLAMP(err_us, -DRIFT_ERR_THRESH_UNLOCK, DRIFT_ERR_THRESH_UNLOCK);
		int32_t freq_adj = APLL_FREQ_ADJ(steer_us);

		ret = audio_clock_set(ctrl_blk.drift_comp.center_freq + freq_adj);
		if (ret) {
			LOG_ERR("Failed to set audio clock frequency");
			return;
		}

		if (out_of_range) {
			if (sub_drift_diag.run > DRIFT_OUT_OF_RANGE_CNT_MAX) {
				LOG_INF("Drift error over the limit for %u checks: unlocking",
					sub_drift_diag.run);
				sub_drift_diag.run = 0;
				sub_drift_diag.unlocks++;
				drift_comp_state_set(DRIFT_STATE_INIT);
			} else {
				sub_drift_diag.held++;
				LOG_INF("Drift error %d us over the limit, lock held (%u)",
					err_us, sub_drift_diag.run);
			}
		}

		sub_drift_diag.last_err_us = err_us;
		sub_drift_diag.last_frame_start_us = frame_start_ts_us;
		sub_drift_diag.last_base_us = sub_ts_base_us;
		sub_drift_diag.last_freq = ctrl_blk.drift_comp.center_freq + freq_adj;

		break;
	}
	default: {
		break;
	}
	}
}

static void pres_comp_state_set(enum pres_comp_state new_state)
{
	int ret;

	if (new_state == ctrl_blk.pres_comp.state) {
		return;
	}

	ctrl_blk.pres_comp.state = new_state;
	/* NOTE: The string below is used by the Nordic CI system */
	LOG_INF("Pres comp state: %s", pres_comp_state_names[new_state]);

	/* AuracastSub: the output plays only while the timing is locked */
	sub_out_mute(new_state != PRES_STATE_LOCKED);
	if (new_state == PRES_STATE_LOCKED) {
		ret = led_on(LED_AUDIO_SYNC_STATUS);
	} else {
		ret = led_off(LED_AUDIO_SYNC_STATUS);
	}
	ERR_CHK(ret);
}

/* AuracastSub: the delay frames are played at, against their timestamps: the minimum plus the
 * trim. Negative is before the timestamp. The broadcast's presentation delay
 * (ctrl_blk.pres_comp.pres_delay_us) is kept but not used.
 */
static int32_t pres_dly_eff_us(void)
{
	/* The output FIFO is sized for CONFIG_AUDIO_MAX_PRES_DLY_US */
	return CLAMP(sub_dly_min_us + sub_pres_trim_us + sub_pres_auto_us, SUB_DLY_FLOOR_US,
		     CONFIG_AUDIO_MAX_PRES_DLY_US);
}

/* AuracastSub: which of the decoded channels (bit 0 = the first) had no data for this frame */
static uint8_t bad_chans_get(const struct audio_metadata *meta)
{
	uint32_t loc = meta->locations;
	uint32_t bad = meta->bad_data;
	uint8_t chans = 0;
	uint8_t ch = 0;

	while (loc) {
		if (loc & 0x01) {
			if (bad & 0x01) {
				chans |= BIT(ch);
			}
			ch++;
		}

		loc >>= 1;
		bad >>= 1;
	}

	return chans;
}

/**
 * @brief	Move audio blocks back and forth in FIFO to get audio in sync.
 *
 * @note	The audio sync is based on sdu_ref_us.
 *
 * @param	recv_frame_ts_us	Timestamp of when frame was received.
 * @param	sdu_ref_us		ISO timestamp reference from Bluetooth LE controller.
 * @param	sdu_ref_not_consecutive	True if sdu_ref_us and the previous sdu_ref_us originate
 *		from non-consecutive frames.
 */
static void audio_datapath_presentation_compensation(uint32_t recv_frame_ts_us, uint32_t sdu_ref_us,
						     bool sdu_ref_not_consecutive)
{
	/* AuracastSub: the delay (minimum or trim) changed. Start again: the delay is measured
	 * against the new value and the FIFO moved by the difference, with the output muted until
	 * it is locked.
	 */
	if (atomic_cas(&sub_pres_trim_changed, 1, 0)) {
		sub_dly_diag.frames = 0;
		sub_dly_diag.decode_max_us = 0;
		sub_dly_diag.slack_under_4ms = 0;
		sub_dly_diag.decode_sum_us = 0;
		pres_comp_state_set(PRES_STATE_INIT);
		return;
	}

	if (ctrl_blk.drift_comp.state != DRIFT_STATE_LOCKED) {
		/* Unconditionally reset state machine if drift compensation looses lock */
		pres_comp_state_set(PRES_STATE_INIT);
		return;
	}

	/* Move presentation compensation into PRES_STATE_WAIT if sdu_ref_us and
	 * the previous sdu_ref_us originate from non-consecutive frames.
	 */
	if (sdu_ref_not_consecutive) {
		ctrl_blk.pres_comp.ctr = 0;
		pres_comp_state_set(PRES_STATE_WAIT);
	}

	int32_t wanted_pres_dly_us = pres_dly_eff_us() - (recv_frame_ts_us - sdu_ref_us);
	int32_t pres_adj_us = 0;

	switch (ctrl_blk.pres_comp.state) {
	case PRES_STATE_INIT: {
		ctrl_blk.pres_comp.ctr = 0;
		ctrl_blk.pres_comp.sum_err_dly_us = 0;
		pres_comp_state_set(PRES_STATE_MEAS);

		break;
	}
	case PRES_STATE_MEAS: {
		if (ctrl_blk.pres_comp.ctr++ < PRES_COMP_NUM_DATA_PTS) {
			ctrl_blk.pres_comp.sum_err_dly_us +=
				wanted_pres_dly_us - ctrl_blk.current_pres_dly_us;

			/* Same state - Collect more data */
			break;
		}

		ctrl_blk.pres_comp.ctr = 0;

		pres_adj_us = ctrl_blk.pres_comp.sum_err_dly_us / PRES_COMP_NUM_DATA_PTS;
		if ((pres_adj_us >= (BLK_PERIOD_US / 2)) || (pres_adj_us <= -(BLK_PERIOD_US / 2))) {
			pres_comp_state_set(PRES_STATE_WAIT);
		} else {
			/* Drift compensation will always be in DRIFT_STATE_LOCKED here */
			pres_comp_state_set(PRES_STATE_LOCKED);
		}

		break;
	}
	case PRES_STATE_WAIT: {
		if (ctrl_blk.pres_comp.ctr++ >
		    (FIFO_SMPL_PERIOD_US / CONFIG_AUDIO_FRAME_DURATION_US)) {
			pres_comp_state_set(PRES_STATE_INIT);
		}

		break;
	}
	case PRES_STATE_LOCKED: {
		/*
		 * Presentation delay compensation moves into PRES_STATE_WAIT if sdu_ref_us
		 * and the previous sdu_ref_us originate from non-consecutive frames, or
		 * into PRES_STATE_INIT if drift compensation unlocks.
		 */

		/* AuracastSub: ... and into PRES_STATE_INIT when the delay is off for long
		 * enough (sub_relock_diag)
		 */
		int32_t err_us = wanted_pres_dly_us - (int32_t)ctrl_blk.current_pres_dly_us;

		sub_relock_diag.last_err_us = err_us;
		if (abs(err_us) < SUB_RELOCK_ERR_US) {
			sub_relock_diag.off_frames = 0;
			if (++sub_relock_diag.calm_frames >= SUB_RELOCK_CALM_FRAMES) {
				sub_relock_diag.calm_frames = 0;
				sub_relock_diag.hold_frames = SUB_RELOCK_HOLD_MIN_FRAMES;
			}
		} else {
			sub_relock_diag.calm_frames = 0;
			if (++sub_relock_diag.off_frames >= sub_relock_diag.hold_frames) {
				sub_relock_diag.off_frames = 0;
				sub_relock_diag.relocks++;
				sub_relock_diag.hold_frames = MIN(sub_relock_diag.hold_frames * 2,
								  SUB_RELOCK_HOLD_MAX_FRAMES);
				LOG_WRN("Delay off by %d us: locking again", err_us);
				pres_comp_state_set(PRES_STATE_INIT);
			}
		}

		break;
	}
	default: {
		break;
	}
	}

	if (pres_adj_us == 0) {
		return;
	}

	/* Operation to obtain nearest whole number in subsequent operations */
	if (pres_adj_us >= 0) {
		pres_adj_us += (BLK_PERIOD_US / 2);
	} else {
		pres_adj_us += -(BLK_PERIOD_US / 2);
	}

	/* Number of adjustment blocks is 0 as long as |pres_adj_us| < BLK_PERIOD_US */
	int32_t pres_adj_blks = pres_adj_us / BLK_PERIOD_US;

	if (pres_adj_blks > (FIFO_NUM_BLKS / 2)) {
		/* Limit adjustment */
		pres_adj_blks = FIFO_NUM_BLKS / 2;

		LOG_WRN("Requested presentation delay out of range: pres_adj_us=%d", pres_adj_us);
	} else if (pres_adj_blks < -(FIFO_NUM_BLKS / 2)) {
		/* Limit adjustment */
		pres_adj_blks = -(FIFO_NUM_BLKS / 2);

		LOG_WRN("Requested presentation delay out of range: pres_adj_us=%d", pres_adj_us);
	}

	if (pres_adj_blks > 0) {
		LOG_DBG("Presentation delay inserted: pres_adj_blks=%d", pres_adj_blks);

		/* Increase presentation delay */
		for (int i = 0; i < pres_adj_blks; i++) {
			/* Mute audio block */
			memset(&ctrl_blk.out
					.fifo[ctrl_blk.out.prod_blk_idx * BLK_MULTI_CHAN_NUM_SAMPS],
			       0, BLK_MULTI_CHAN_SIZE_OCTETS);

			/* Record producer block start reference */
			ctrl_blk.out.prod_blk_ts[ctrl_blk.out.prod_blk_idx] =
				recv_frame_ts_us - ((pres_adj_blks - i) * BLK_PERIOD_US);

			ctrl_blk.out.prod_blk_idx = NEXT_IDX(ctrl_blk.out.prod_blk_idx);
		}
	} else if (pres_adj_blks < 0) {
		LOG_DBG("Presentation delay removed: pres_adj_blks=%d", pres_adj_blks);

		/* Reduce presentation delay */
		for (int i = 0; i > pres_adj_blks; i--) {
			ctrl_blk.out.prod_blk_idx = PREV_IDX(ctrl_blk.out.prod_blk_idx);
		}
	}
}

static void tone_stop_worker(struct k_work *work)
{
	tone_active = false;
	memset(test_tone_buf, 0, sizeof(test_tone_buf));
	LOG_DBG("Tone stopped");
}

K_WORK_DEFINE(tone_stop_work, tone_stop_worker);

static void tone_stop_timer_handler(struct k_timer *dummy)
{
	k_work_submit(&tone_stop_work);
};

K_TIMER_DEFINE(tone_stop_timer, tone_stop_timer_handler, NULL);

int audio_datapath_tone_play(uint16_t freq, uint16_t dur_ms, float amplitude)
{
	int ret;

	if (tone_active) {
		return -EBUSY;
	}

	if (IS_ENABLED(CONFIG_AUDIO_TEST_TONE)) {
		ret = tone_gen(test_tone_buf, &test_tone_size, freq, CONFIG_AUDIO_SAMPLE_RATE_HZ,
			       amplitude);
		if (ret) {
			return ret;
		}
	} else {
		LOG_ERR("Test tone is not enabled");
		return -ENXIO;
	}

	/* If duration is 0, play forever */
	if (dur_ms != 0) {
		k_timer_start(&tone_stop_timer, K_MSEC(dur_ms), K_NO_WAIT);
	}

	tone_active = true;
	LOG_DBG("Tone started");
	return 0;
}

void audio_datapath_tone_stop(void)
{
	k_timer_stop(&tone_stop_timer);
	k_work_submit(&tone_stop_work);
}

static void tone_mix(uint8_t *tx_buf)
{
	int ret;
	int8_t tone_buf_continuous[BLK_MONO_SIZE_OCTETS];
	static uint32_t finite_pos;

	ret = contin_array_create(tone_buf_continuous, BLK_MONO_SIZE_OCTETS, test_tone_buf,
				  test_tone_size, &finite_pos);
	ERR_CHK(ret);

	ret = pcm_mix(tx_buf, BLK_MULTI_CHAN_SIZE_OCTETS, tone_buf_continuous, BLK_MONO_SIZE_OCTETS,
		      B_MONO_INTO_A_STEREO_L);
	ERR_CHK(ret);
}

/* Alternate-buffers used when there is no active audio stream.
 * Used interchangeably by I2S.
 */
static struct {
	uint8_t __aligned(WB_UP(1)) buf_0[BLK_MULTI_CHAN_SIZE_OCTETS];
	uint8_t __aligned(WB_UP(1)) buf_1[BLK_MULTI_CHAN_SIZE_OCTETS];
	bool buf_0_in_use;
	bool buf_1_in_use;
} alt;

/**
 * @brief	Get first available alternative-buffer.
 *
 * @param	p_buffer	Double pointer to populate with buffer.
 *
 * @retval	0 if success.
 * @retval	-ENOMEM No available buffers.
 */
static inline int alt_buffer_get(void **p_buffer)
{
	if (!alt.buf_0_in_use) {
		alt.buf_0_in_use = true;
		*p_buffer = alt.buf_0;
	} else if (!alt.buf_1_in_use) {
		alt.buf_1_in_use = true;
		*p_buffer = alt.buf_1;
	} else {
		return -ENOMEM;
	}

	return 0;
}

/**
 * @brief	Checks if pointer matches that of a buffer
 *		and frees it in one operation.
 *
 * @param	p_buffer	Buffer to free.
 */
static inline void alt_buffer_free(void const *const p_buffer)
{
	if (p_buffer == alt.buf_0) {
		alt.buf_0_in_use = false;
	} else if (p_buffer == alt.buf_1) {
		alt.buf_1_in_use = false;
	}
}

/**
 * @brief	Frees both alternative buffers.
 */
static void alt_buffer_free_both(void)
{
	alt.buf_0_in_use = false;
	alt.buf_1_in_use = false;
}

/*
 * This handler function is called every time I2S needs new buffers for
 * TX and RX data.
 *
 * The new TX data buffer is the next consumer block in out.fifo.
 *
 * The new RX data buffer is the first empty slot of in.fifo.
 * New I2S RX data is located in rx_buf_released, and is locked into
 * the in.fifo message queue.
 */
static void audio_datapath_i2s_blk_complete(uint32_t frame_start_ts_us, uint32_t *rx_buf_released,
					    uint32_t const *tx_buf_released)
{
	int ret = 0;
	static uint32_t num_calls;

	/* Frame accumulation for 10ms frames */
	static struct net_buf *i2s_current_frame;
	static uint32_t i2s_blocks_in_current_frame;

	num_calls++;

	alt_buffer_free(tx_buf_released);

	/*** Presentation delay measurement ***/
	ctrl_blk.current_pres_dly_us =
		frame_start_ts_us - ctrl_blk.out.prod_blk_ts[ctrl_blk.out.cons_blk_idx];

	/********** I2S TX **********/
	static uint8_t *tx_buf;

	if (IS_ENABLED(CONFIG_STREAM_BIDIRECTIONAL) || (CONFIG_AUDIO_DEV == HEADSET)) {
		static bool underrun_condition;

		if (tx_buf_released == NULL) {
			ERR_CHK_MSG(-ENOMEM, "No TX data available");
		}

		/* Double buffered index */
		uint32_t next_out_blk_idx = NEXT_IDX(ctrl_blk.out.cons_blk_idx);

		if (next_out_blk_idx != ctrl_blk.out.prod_blk_idx) {
			/* Only increment if not in under-run condition */
			ctrl_blk.out.cons_blk_idx = next_out_blk_idx;
			if (underrun_condition) {
				underrun_condition = false;
				LOG_WRN("Data received, total under-runs: %d",
					ctrl_blk.out.total_blk_underruns);
			}

			tx_buf = (uint8_t *)&ctrl_blk.out
					 .fifo[next_out_blk_idx * BLK_MULTI_CHAN_NUM_SAMPS];

		} else {
			if (stream_state_get() == STATE_STREAMING) {
				underrun_condition = true;
				ctrl_blk.out.total_blk_underruns++;

				if ((ctrl_blk.out.total_blk_underruns % LOG_INTERVAL_BLKS) == 0) {
					LOG_WRN("In I2S TX under-run condition, total: %d",
						ctrl_blk.out.total_blk_underruns);
				}
			}

#if defined(CONFIG_AURACASTSUB_PWM_OUT)
			/* AuracastSub rev A: no block at all. The PWM output plays its last few
			 * ms backwards while it fades them out (pwm_dsp.c), instead of stepping to
			 * the zeros of a spare buffer, and fades the data back in afterwards.
			 */
			tx_buf = NULL;
#else
			/*
			 * No data available in out.fifo
			 * use alternative buffers
			 */
			ret = alt_buffer_get((void **)&tx_buf);
			ERR_CHK(ret);

			memset(tx_buf, 0, BLK_MULTI_CHAN_SIZE_OCTETS);
#endif
		}

		if (tone_active && (tx_buf != NULL)) {
			tone_mix(tx_buf);
		}
	}

	/********** I2S RX **********/
	static uint32_t num_overruns;
	static uint32_t num_overruns_last_printed;

	if (audio_system_encoder_is_started()) {
		if (unlikely(rx_buf_released == NULL)) {
			ERR_CHK_MSG(-ENOMEM, "No RX data available");
		}

		if (atomic_get(&drop_next_block)) {
			/* Drop this block to align with just-in-time */
			atomic_set(&drop_next_block, false);
			goto i2s_rx_done;
		}

		/* Allocate new frame if we don't have one */
		if (i2s_current_frame == NULL) {
			/* Check space availability */
			i2s_current_frame = net_buf_alloc(&pool_i2s_rx, K_NO_WAIT);
			if (unlikely(i2s_current_frame == NULL)) {
				LOG_DBG("Out of I2S RX buffers for frame");
				if (unlikely((++num_overruns % 100) == 1)) {
					LOG_WRN("I2S RX overrun count: %d", num_overruns);
				}

				goto i2s_rx_done;
			}

			/* Initialize metadata for the first block */
			struct audio_metadata *meta = net_buf_user_data(i2s_current_frame);
			*meta = i2s_meta;
			meta->data_len_us = 0;
			meta->bytes_per_location = 0;
			i2s_blocks_in_current_frame = 0;
		}

		/* Add block data directly to current frame */
		net_buf_add_mem(i2s_current_frame, rx_buf_released, BLK_MULTI_CHAN_SIZE_OCTETS);

		/* Update metadata */
		struct audio_metadata *meta = net_buf_user_data(i2s_current_frame);

		meta->data_len_us += i2s_meta.data_len_us;
		meta->bytes_per_location += i2s_meta.bytes_per_location;
		i2s_blocks_in_current_frame++;

		/* Check if we have a complete 10ms frame */
		if (i2s_blocks_in_current_frame >= CONFIG_FIFO_FRAME_SPLIT_NUM) {
			if (unlikely(k_msgq_num_free_get(ctrl_blk.in.audio_q) == 0)) {
				LOG_DBG("RX queue full, dropping I2S RX frame");
				if (unlikely((++num_overruns % 100) == 1)) {
					LOG_WRN("I2S RX overrun count: %d", num_overruns);
				}

				/* Remove latest block to delay frame completion until message
				 * queue is ready
				 */
				net_buf_remove_mem(i2s_current_frame, BLK_MULTI_CHAN_SIZE_OCTETS);
				meta->data_len_us -= i2s_meta.data_len_us;
				meta->bytes_per_location -= i2s_meta.bytes_per_location;
				i2s_blocks_in_current_frame--;

				goto i2s_rx_done;
			}

			/* Put complete frame into RX queue */
			ret = k_msgq_put(ctrl_blk.in.audio_q, (void *)&i2s_current_frame,
					 K_NO_WAIT);
			if (ret) {
				LOG_ERR("Unable to put I2S complete frame into queue");
				net_buf_unref(i2s_current_frame);
			}

			/* Reset for next frame */
			i2s_current_frame = NULL;
			i2s_blocks_in_current_frame = 0;
		}

i2s_rx_done:
		/* Print overrun stats periodically */
		if ((num_calls % LOG_INTERVAL_BLKS == 0) &&
		    (num_overruns != num_overruns_last_printed)) {
			num_overruns_last_printed = num_overruns;
		}
	}

	/*** Data exchange ***/
	audio_i2s_set_next_buf(tx_buf, rx_buf_released);

	/*** Drift compensation ***/
	if (ctrl_blk.drift_comp.enabled) {
		audio_datapath_drift_compensation(frame_start_ts_us);
	}
}

static void audio_datapath_i2s_start(void)
{
	/* Double buffer I2S */
	uint8_t *tx_buf_0 = NULL;
	uint8_t *tx_buf_1 = NULL;

	/* Buffers used for I2S RX. Used interchangeably by I2S. */
	static uint32_t rx_buf_0[BLK_MULTI_CHAN_SIZE_OCTETS];
	static uint32_t rx_buf_1[BLK_MULTI_CHAN_SIZE_OCTETS];

	/* TX */
	if (IS_ENABLED(CONFIG_STREAM_BIDIRECTIONAL) || (CONFIG_AUDIO_DEV == HEADSET)) {
		ctrl_blk.out.cons_blk_idx = PREV_IDX(ctrl_blk.out.cons_blk_idx);
		tx_buf_0 = (uint8_t *)&ctrl_blk.out
				   .fifo[ctrl_blk.out.cons_blk_idx * BLK_MULTI_CHAN_NUM_SAMPS];

		ctrl_blk.out.cons_blk_idx = PREV_IDX(ctrl_blk.out.cons_blk_idx);
		tx_buf_1 = (uint8_t *)&ctrl_blk.out
				   .fifo[ctrl_blk.out.cons_blk_idx * BLK_MULTI_CHAN_NUM_SAMPS];
	}

	/* Start I2S */
	audio_i2s_start(tx_buf_0, rx_buf_0);
	audio_i2s_set_next_buf(tx_buf_1, rx_buf_1);
}

static void audio_datapath_i2s_stop(void)
{
	audio_i2s_stop();
	alt_buffer_free_both();
}

/**
 * @brief	Adjust timing to make sure audio data is sent just in time for Bluetooth LE event.
 *
 * @note	The time from last anchor point is checked and then blocks of 1 ms can be dropped to
 *		allow the sending of encoded data to be sent just before the connection interval
 *		opens up. This is done to reduce overall latency.
 *
 * @param[in]	tx_sync_ts_us	The timestamp from get_tx_sync.
 * @param[in]	curr_ts_us	The current time. This must be in the controller frame of reference.
 */
static void audio_datapath_just_in_time_check_and_adjust(uint32_t tx_sync_ts_us,
							 uint32_t curr_ts_us)
{
	static int32_t print_count;
	int64_t diff;

	diff = (int64_t)tx_sync_ts_us - curr_ts_us;

	/*
	 * The diff should always be positive. If diff is a large negative number, it
	 * is likely that wrapping has occurred. A small negative value however, may
	 * point to the application sending data too late, and we need to drop data to
	 * get back in sync with the controller.
	 */
	if (diff < -((int64_t)UINT32_MAX / 2)) {
		LOG_DBG("Timestamp wrap. diff: %lld", diff);
		diff += UINT32_MAX;

	} else if (diff < 0) {
		LOG_DBG("tx_sync_ts_us: %u is earlier than curr_ts_us %u", tx_sync_ts_us,
			curr_ts_us);
	}

	if (print_count % 100 == 0) {
		LOG_DBG("JIT diff: %lld us. Target: %d", diff,
			CONFIG_NRF_AUDIO_TX_LEAD_TIME_TGT_US);
	}

	print_count++;

	/* If the data is sent too late/too slow, we don't copy in data. Instead,
	 * blocks are dropped, which in turn will cause the controller to starve and
	 * send a NULL PDU on air "gaining" an ISO interval of time. This means
	 * we are again too fast, and drop blocks to come back to sync.
	 * A factor is chosen * BLK_PERIOD_US to keep latency low,
	 * whilst allowing for some jitter in the system.
	 */

	if (!IN_RANGE(diff, CONFIG_NRF_AUDIO_TX_LEAD_TIME_MIN_US,
		      CONFIG_NRF_AUDIO_TX_LEAD_TIME_MIN_US + (BLK_PERIOD_US * 6))) {
		/* Drop next block to help with just-in-time */
		atomic_set(&drop_next_block, true);
		LOG_DBG("Dropped block to align with connection interval");
		print_count = 0;
	}
}

/**
 * @brief	Update sdu_ref_us so that drift compensation can work correctly.
 *
 * @note	This function is only valid for gateway using I2S as audio
 *		source and unidirectional audio stream (gateway to one or more headsets).
 *
 * @param	sdu_ref_us	ISO timestamp reference from Bluetooth LE controller.
 * @param	adjust		Indicate if the sdu_ref should be used to adjust timing.
 */
static void audio_datapath_sdu_ref_update(const struct zbus_channel *chan)
{
	if (IS_ENABLED(CONFIG_AUDIO_SOURCE_I2S)) {
		uint32_t tx_sync_ts_us;
		uint32_t curr_ts_us;
		bool adjust;
		const struct sdu_ref_msg *msg;

		msg = zbus_chan_const_msg(chan);
		tx_sync_ts_us = msg->tx_sync_ts_us;
		curr_ts_us = msg->curr_ts_us;
		adjust = msg->adjust;

		if (ctrl_blk.stream_started) {
			ctrl_blk.prev_drift_sdu_ref_us = tx_sync_ts_us;

			if (adjust) {
				audio_datapath_just_in_time_check_and_adjust(tx_sync_ts_us,
									     curr_ts_us);
			}
		} else {
			LOG_WRN("Stream not started - Can not update tx_sync_ts_us");
		}
	}
}

ZBUS_LISTENER_DEFINE(sdu_ref_msg_listen, audio_datapath_sdu_ref_update);

int audio_datapath_pres_delay_us_set(uint32_t delay_us)
{
	if (!IN_RANGE(delay_us, CONFIG_AUDIO_MIN_PRES_DLY_US, CONFIG_AUDIO_MAX_PRES_DLY_US)) {
		LOG_WRN("Presentation delay not supported: %d us", delay_us);
		LOG_WRN("Keeping current value: %d us", ctrl_blk.pres_comp.pres_delay_us);
		return -EINVAL;
	}

	ctrl_blk.pres_comp.pres_delay_us = delay_us;

	LOG_DBG("Presentation delay set to %d us", delay_us);

	return 0;
}

void audio_datapath_pres_delay_us_get(uint32_t *delay_us)
{
	/* AuracastSub: the broadcast's value, which no longer sets the timing */
	*delay_us = ctrl_blk.pres_comp.pres_delay_us;
}

uint32_t audio_datapath_sub_underruns_get(void)
{
	return ctrl_blk.out.total_blk_underruns;
}

int32_t audio_datapath_sub_delay_us_get(void)
{
	return pres_dly_eff_us();
}

void audio_datapath_pres_trim_us_set(int32_t trim_us)
{
	if (trim_us == sub_pres_trim_us) {
		return;
	}

	sub_pres_trim_us = trim_us;
	atomic_set(&sub_pres_trim_changed, 1);

	LOG_INF("Delay trim %d us", trim_us);
}

void audio_datapath_pres_auto_us_set(int32_t auto_us)
{
	if (auto_us == sub_pres_auto_us) {
		return;
	}

	sub_pres_auto_us = auto_us;
	atomic_set(&sub_pres_trim_changed, 1);

	LOG_INF("Automatic delay %d us", auto_us);
}

void audio_datapath_stream_out(struct net_buf *audio_frame_in)
{
	bool sdu_ref_not_consecutive = false;

	if (!ctrl_blk.stream_started) {
		LOG_WRN("Stream not started");
		return;
	}

	if (audio_frame_in == NULL) {
		LOG_ERR("Audio frame is NULL");
		return;
	}

	/*** Check incoming data ***/
	struct audio_metadata *meta_in = net_buf_user_data(audio_frame_in);

	if (meta_in->ref_ts_us == ctrl_blk.prev_pres_sdu_ref_us && meta_in->ref_ts_us != 0) {
		LOG_WRN("Duplicate sdu_ref_us (%d) - Dropping audio frame", meta_in->ref_ts_us);
		return;
	}

	uint32_t sdu_ref_delta_us = meta_in->ref_ts_us - ctrl_blk.prev_pres_sdu_ref_us;

	if (meta_in->ref_ts_us == 0 && ctrl_blk.prev_pres_sdu_ref_us == 0) {
		/* Timestamp not received yet */
		ctrl_blk.prev_pres_sdu_ref_us = meta_in->ref_ts_us;
		sdu_ref_not_consecutive = true;

	} else if (sdu_ref_delta_us > CONSECUTIVE_TS_LIMIT_US) {
		/* If the new timestamp is not consecutive wrt. the previous timestamp */
		if (consec_invalid_ts_deltas) {
			LOG_ERR("sdu_ref_us not from consecutive frames (delta: %d us)",
				sdu_ref_delta_us);
		} else {
			LOG_DBG("sdu_ref_us not from consecutive frames (delta: %d us)",
				sdu_ref_delta_us);
		}

		sdu_ref_not_consecutive = true;
		ctrl_blk.prev_pres_sdu_ref_us = meta_in->ref_ts_us;
		consec_invalid_ts_deltas++;

	} else if (!IN_RANGE(sdu_ref_delta_us,
			     CONFIG_AUDIO_FRAME_DURATION_US - SDU_REF_CH_DELTA_MAX_US,
			     CONFIG_AUDIO_FRAME_DURATION_US + SDU_REF_CH_DELTA_MAX_US)) {
		/* If timestamp is consecutive but has invalid delta: Estimate the timestamp
		 */
		if (consec_invalid_ts_deltas) {
			LOG_ERR("Invalid sdu_ref_us delta (%d) meta_in->ref_ts_us %d us. "
				"Estimating.",
				sdu_ref_delta_us, meta_in->ref_ts_us);
		} else {
			LOG_DBG("Invalid sdu_ref_us delta (%d) meta_in->ref_ts_us %d us. "
				"Estimating.",
				sdu_ref_delta_us, meta_in->ref_ts_us);
		}

		/* Estimate ref_ts_us.
		 * If the SDU ref was estimated, we don't update the previous reference with
		 * the estimated value. This is to avoid an infinite loop of estimations.
		 */
		uint32_t ref_ts_temp_us = meta_in->ref_ts_us;

		meta_in->ref_ts_us = ctrl_blk.prev_pres_sdu_ref_us + CONFIG_AUDIO_FRAME_DURATION_US;
		ctrl_blk.prev_pres_sdu_ref_us = ref_ts_temp_us;

		consec_invalid_ts_deltas++;
	} else {
		/* The new timestamp is valid. It is consecutive and
		 * within the expected range compared to the last timestamp.
		 */
		ctrl_blk.prev_pres_sdu_ref_us = meta_in->ref_ts_us;
		consec_invalid_ts_deltas = 0;
	}

	/*** Presentation compensation ***/
	if (ctrl_blk.pres_comp.enabled) {
		audio_datapath_presentation_compensation(meta_in->data_rx_ts_us, meta_in->ref_ts_us,
							 sdu_ref_not_consecutive);
	}

	/*** Decode ***/

	int ret;
	struct net_buf *audio_frame_out = net_buf_alloc(&audio_pcm_pool, K_NO_WAIT);

	if (audio_frame_out == NULL) {
		LOG_ERR("Out of I2S PCM TX buffers.");
		return;
	}

	/* Output I2S related metadata */
	struct audio_metadata *meta_out = net_buf_user_data(audio_frame_out);
	*meta_out = i2s_meta;
	meta_out->data_len_us = meta_in->data_len_us;
	meta_out->ref_ts_us = meta_in->ref_ts_us;
	meta_out->data_rx_ts_us = meta_in->data_rx_ts_us;
	meta_out->bad_data = meta_in->bad_data;

	uint32_t decode_start_us = audio_sync_timer_capture();

	ret = sw_codec_decode(audio_frame_in, audio_frame_out);
	if (ret) {
		net_buf_unref(audio_frame_out);
		LOG_WRN("SW codec decode error: %d", ret);
		return;
	}

	uint32_t decode_us = audio_sync_timer_capture() - decode_start_us;

	/* AuracastSub: the sub gets mono on both DAC channels: (L+R)/2, or the channel that came
	 * when the other one is missing
	 */
	sub_out_mono_sum(audio_frame_out, meta_out->carried_bits_per_sample,
			 MIN(audio_metadata_num_loc_get(meta_in), 2), bad_chans_get(meta_in));

	if (IS_ENABLED(CONFIG_SD_CARD_PLAYBACK)) {
		if (sd_card_playback_is_active()) {
			sd_card_playback_mix_with_stream((void *const)audio_frame_out->data,
							 audio_frame_out->len);
		}
	}

	if (audio_frame_out->len != PCM_NUM_BYTES_MONO * CONFIG_AUDIO_OUTPUT_CHANNELS) {
		LOG_WRN("Decoded audio has wrong size: %d. Expected: %d", audio_frame_out->len,
			PCM_NUM_BYTES_MONO * CONFIG_AUDIO_OUTPUT_CHANNELS);
		/* Discard frame */
		net_buf_unref(audio_frame_out);
		return;
	}

	/*** Add audio data to FIFO buffer ***/
	uint32_t num_blks_in_fifo = filled_blocks_get();

	if ((num_blks_in_fifo + NUM_BLKS_IN_FRAME) > FIFO_NUM_BLKS) {
		LOG_WRN("Output audio stream overrun - Discarding audio frame");

		/* Discard frame to allow consumer to catch up */
		net_buf_unref(audio_frame_out);
		return;
	}

	uint32_t out_blk_idx = ctrl_blk.out.prod_blk_idx;

	for (uint32_t i = 0; i < NUM_BLKS_IN_FRAME; i++) {
		if (IS_ENABLED(CONFIG_AUDIO_BIT_DEPTH_16)) {
			memcpy(&ctrl_blk.out.fifo[out_blk_idx * BLK_MULTI_CHAN_NUM_SAMPS],
			       (int16_t *)audio_frame_out->data, BLK_MULTI_CHAN_SIZE_OCTETS);
		} else if (IS_ENABLED(CONFIG_AUDIO_BIT_DEPTH_32)) {
			memcpy(&ctrl_blk.out.fifo[out_blk_idx * BLK_MULTI_CHAN_NUM_SAMPS],
			       (int32_t *)audio_frame_out->data, BLK_MULTI_CHAN_SIZE_OCTETS);
		}

		/* Remove consumed data from net buffer */
		net_buf_pull(audio_frame_out, BLK_MULTI_CHAN_SIZE_OCTETS);

		/* Record producer block start reference */
		ctrl_blk.out.prod_blk_ts[out_blk_idx] =
			meta_in->data_rx_ts_us + (i * BLK_PERIOD_US);

		out_blk_idx = NEXT_IDX(out_blk_idx);
	}

	ctrl_blk.out.prod_blk_idx = out_blk_idx;

	/* AuracastSub: how early the frame is ready (sub_dly_diag). The frame's first block is
	 * played (delay in use) after its timestamp; the output takes it from the FIFO 2 to 3 ms
	 * before that (two 1 ms PWM buffers, low-pass, analog path), so under 3 ms is an underrun.
	 */
	if (ctrl_blk.pres_comp.state == PRES_STATE_LOCKED) {
		int32_t dly_us = pres_dly_eff_us();
		int32_t slack_us = (int32_t)(meta_in->data_rx_ts_us + (uint32_t)dly_us -
					     audio_sync_timer_capture());

		sub_dly_diag.delay_us = dly_us;
		sub_dly_diag.slack_last_us = slack_us;
		if ((sub_dly_diag.frames == 0) || (slack_us < sub_dly_diag.slack_min_us)) {
			sub_dly_diag.slack_min_us = slack_us;
		}
		if (slack_us < 4000) {
			sub_dly_diag.slack_under_4ms++;
		}
		if (decode_us > sub_dly_diag.decode_max_us) {
			sub_dly_diag.decode_max_us = decode_us;
		}
		sub_dly_diag.decode_sum_us += decode_us;
		sub_dly_diag.frames++;
	}

	net_buf_unref(audio_frame_out);
}

int audio_datapath_start(struct k_msgq *audio_q_rx)
{
	__ASSERT_NO_MSG(audio_q_rx != NULL);

	if (!ctrl_blk.datapath_initialized) {
		LOG_WRN("Audio datapath not initialized");
		return -ECANCELED;
	}

	if (!ctrl_blk.stream_started) {
		ctrl_blk.in.audio_q = audio_q_rx;

		/* Clear counters and mute initial audio */
		memset(&ctrl_blk.out, 0, sizeof(ctrl_blk.out));

		audio_datapath_i2s_start();
		ctrl_blk.stream_started = true;

		return 0;
	} else {
		return -EALREADY;
	}
}

int audio_datapath_stop(void)
{
	if (ctrl_blk.stream_started) {
		ctrl_blk.stream_started = false;
		audio_datapath_i2s_stop();
		ctrl_blk.prev_pres_sdu_ref_us = 0;
		ctrl_blk.prev_drift_sdu_ref_us = 0;

		consec_invalid_ts_deltas = 0;
		pres_comp_state_set(PRES_STATE_INIT);

		return 0;
	} else {
		return -EALREADY;
	}
}

int audio_datapath_init(void)
{
	int ret;

	memset(&ctrl_blk, 0, sizeof(ctrl_blk));

	/* AuracastSub: output muted before I2S (or the PWM) starts */
	ret = sub_out_init();
	if (ret) {
		LOG_ERR("Output mute init failed: %d", ret);
		return ret;
	}

	audio_i2s_blk_comp_cb_register(audio_datapath_i2s_blk_complete);
	audio_i2s_init();
	ctrl_blk.datapath_initialized = true;
	ctrl_blk.drift_comp.enabled = true;
	ctrl_blk.pres_comp.enabled = true;

	if (IS_ENABLED(CONFIG_STREAM_BIDIRECTIONAL) && (CONFIG_AUDIO_DEV == GATEWAY)) {
		/* Disable presentation compensation feature for microphone return on
		 * gateway, since there's only one stream output from gateway for now, so no
		 * need to qhave presentation compensation.
		 */
		ctrl_blk.pres_comp.enabled = false;
	} else {
		ctrl_blk.pres_comp.enabled = true;
	}

	ctrl_blk.pres_comp.pres_delay_us = CONFIG_BT_AUDIO_PRESENTATION_DELAY_US;

	return 0;
}

static int cmd_i2s_tone_play(const struct shell *shell, size_t argc, const char **argv)
{
	int ret;
	uint16_t freq;
	uint16_t dur_ms;
	float amplitude;

	if (argc != 4) {
		shell_error(shell, "3 arguments (freq [Hz], dur [ms], and amplitude "
				   "[0-1.0] must be provided");
		return -EINVAL;
	}

	if (!isdigit((int)argv[1][0])) {
		shell_error(shell, "Argument 1 is not numeric");
		return -EINVAL;
	}

	if (!isdigit((int)argv[2][0])) {
		shell_error(shell, "Argument 2 is not numeric");
		return -EINVAL;
	}

	freq = strtoul(argv[1], NULL, 10);
	dur_ms = strtoul(argv[2], NULL, 10);
	amplitude = strtof(argv[3], NULL);

	if (amplitude <= 0 || amplitude > 1) {
		shell_error(shell, "Make sure amplitude is 0 < [float] >= 1");
		return -EINVAL;
	}

	shell_print(shell, "Setting tone %d Hz for %d ms", freq, dur_ms);
	ret = audio_datapath_tone_play(freq, dur_ms, amplitude);

	if (ret == -EBUSY) {
		/* Abort continuous running tone with new tone */
		audio_datapath_tone_stop();
		ret = audio_datapath_tone_play(freq, dur_ms, amplitude);
	}

	if (ret) {
		shell_print(shell, "Tone failed with code %d", ret);
	}

	shell_print(shell, "Tone play: %d Hz for %d ms with amplitude %.02f", freq, dur_ms,
		    (double)amplitude);

	return ret;
}

static int cmd_i2s_tone_stop(const struct shell *shell, size_t argc, const char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	audio_datapath_tone_stop();

	shell_print(shell, "Tone stop");

	return 0;
}

static int cmd_hfclkaudio_drift_comp_enable(const struct shell *shell, size_t argc,
					    const char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	ctrl_blk.drift_comp.enabled = true;

	shell_print(shell, "Audio PLL drift compensation enabled");

	return 0;
}

static int cmd_hfclkaudio_drift_comp_disable(const struct shell *shell, size_t argc,
					     const char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	if (ctrl_blk.pres_comp.enabled) {
		shell_print(shell, "Pres comp must be disabled to disable drift comp");
	} else {
		ctrl_blk.drift_comp.enabled = false;
		ctrl_blk.drift_comp.ctr = 0;
		drift_comp_state_set(DRIFT_STATE_INIT);

		shell_print(shell, "Audio PLL drift compensation disabled");
	}

	return 0;
}

static int cmd_audio_pres_comp_enable(const struct shell *shell, size_t argc, const char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	if (ctrl_blk.drift_comp.enabled) {
		ctrl_blk.pres_comp.enabled = true;

		shell_print(shell, "Presentation compensation enabled");
	} else {
		shell_print(shell, "Drift comp must be enabled to enable pres comp");
	}

	return 0;
}

static int cmd_audio_pres_comp_disable(const struct shell *shell, size_t argc, const char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	ctrl_blk.pres_comp.enabled = false;
	pres_comp_state_set(PRES_STATE_INIT);

	shell_print(shell, "Presentation compensation disabled");

	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(test_cmd,
			       SHELL_COND_CMD(CONFIG_SHELL, nrf_tone_start, NULL,
					      "Start local tone from nRF5340", cmd_i2s_tone_play),
			       SHELL_COND_CMD(CONFIG_SHELL, nrf_tone_stop, NULL,
					      "Stop local tone from nRF5340", cmd_i2s_tone_stop),
			       SHELL_COND_CMD(CONFIG_SHELL, pll_drift_comp_enable, NULL,
					      "Enable audio PLL auto drift compensation (default)",
					      cmd_hfclkaudio_drift_comp_enable),
			       SHELL_COND_CMD(CONFIG_SHELL, pll_drift_comp_disable, NULL,
					      "Disable audio PLL auto drift compensation",
					      cmd_hfclkaudio_drift_comp_disable),
			       SHELL_COND_CMD(CONFIG_SHELL, pll_pres_comp_enable, NULL,
					      "Enable audio presentation compensation (default)",
					      cmd_audio_pres_comp_enable),
			       SHELL_COND_CMD(CONFIG_SHELL, pll_pres_comp_disable, NULL,
					      "Disable audio presentation compensation",
					      cmd_audio_pres_comp_disable),
			       SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(test, &test_cmd, "Test mode commands", NULL);
