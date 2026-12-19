/*
 * Copyright (c) 2023 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "le_audio_rx.h"

#include <stdlib.h>
#include <zephyr/kernel.h>
#include <nrfx_clock.h>

#include "streamctrl.h"
#include "audio_datapath.h"
#include "macros_common.h"
#include "audio_system.h"
#include "audio_sync_timer.h"
#include "audio_defines.h"
#include "le_audio.h"
#include "sub_cfg.h"

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(le_audio_rx, CONFIG_LE_AUDIO_RX_LOG_LEVEL);

struct rx_stats {
	uint64_t good_frame_cnt;
	uint64_t bad_or_empty_frame_cnt;
};

static bool initialized;
static struct k_thread audio_datapath_thread_data;
static k_tid_t audio_datapath_thread_id;
K_THREAD_STACK_DEFINE(audio_datapath_thread_stack, CONFIG_AUDIO_DATAPATH_STACK_SIZE);

/* AuracastSub: reorder stage (2026-12-17, first rev C board on the LG TV's broadcast).
 *
 * Nordic's handler assumed that the streams' frames for one timestamp arrive one after the other,
 * in time order, as they do with one SDU per ISO interval. The LG TV sends 3 SDUs per 30 ms
 * interval on each of its 2 BIS. Measured on the board:
 *   - a stream's 3 frames arrive together, 10 to 28 ms before their timestamps, and the two
 *     streams' frames in any order;
 *   - the controller delivers a stream's SDUs strictly in sequence, so after a lost one it holds
 *     the next ones back until it gives the lost one up: usually 12 to 21 ms after its
 *     timestamp, but 42 ms when a whole interval is missed, which is after the frame should
 *     have been played (presentation delay 40 ms). (2026-12-18, TV at 24 kHz, sub_arr_diag:
 *     72 of 78 lost SDUs were reported at the end of their BIG event, before their timestamps;
 *     the first frame of an interval arrives 9 to 10 ms before its timestamp, its second copy
 *     5 to 7 ms, its third 2 to 3 ms before.)
 * The old code passed every frame on as half a frame, out of order: "sdu_ref_us not from
 * consecutive frames" every interval, output overruns, 99 % CPU. (The timestamps themselves are
 * also wrong with 3 SDUs per interval; broadcast_sink.c corrects them before they get here.)
 *
 * So frames now wait here in slots, one per timestamp, sorted by time, and are passed on strictly
 * one per frame period, in order:
 *   - at once when the next frame in line has every stream's data (the normal case);
 *   - otherwise when the frame is sub_decode_margin_us short of being played: with what has
 *     come (a missing stream is marked bad; the sub then gets the other channel alone), or as an
 *     empty bad frame when nothing has come. A work item wakes up for this, so it does not
 *     depend on the next frame arriving.
 * Data that arrives after its frame has been passed on is dropped. The datapath so gets every
 * frame once, in time order and in time, whatever is lost: its output never runs dry and its
 * presentation delay stays locked. Time differences are taken as signed 32-bit values: the
 * microsecond timestamps wrap every 71 minutes.
 */
/* Slots: frames come up to 28 ms early and wait up to 28 ms past their timestamp */
#define REORDER_SLOTS 8
/* A frame is passed on at the latest this long before it is played: decoding, and the 2 to 3 ms
 * the output takes a block ahead. volatile and not static, for the debugger (audio_datapath.c).
 */
volatile int32_t sub_decode_margin_us = CONFIG_AURACASTSUB_DECODE_MARGIN_US;

/* AuracastSub: when SDUs come, against their timestamps, kept in RAM for a debugger: the data for
 * choosing the delay. One bin per ms: bin i counts SDUs that came (SUB_ARR_BINS - 9 - i) ms
 * before their timestamp, so bin (SUB_ARR_BINS - 9) is "at the timestamp" and the last 8 bins are
 * after it. The ends take everything beyond them. The three SDUs of an ISO interval come
 * together and make three groups 10 ms apart; the group nearest the timestamp sets the delay.
 */
#define SUB_ARR_BINS 40
volatile struct {
	uint32_t good[CONFIG_BT_AUDIO_CONCURRENT_RX_STREAMS_MAX][SUB_ARR_BINS];
	uint32_t lost[SUB_ARR_BINS]; /* SDUs the controller reported lost, all streams */
} sub_arr_diag;
/* Empty frames in a row before the stage gives up and starts again with what comes next */
#define REORDER_CONCEAL_MAX 50
/* Frames whose timestamps differ by more than this belong to another stream sync: start again */
#define REORDER_RESYNC_US 1000000
/* How often the reorder counters are logged (frames passed on: 6000 = one minute) */
#define REORDER_LOG_FRAMES 6000

/* The queue to the datapath thread takes a whole ISO interval at once */
#define BLE_Q_RX_NUM (CONFIG_BUF_BLE_RX_PACKET_NUM + 3)

K_MSGQ_DEFINE(ble_q_rx, sizeof(struct net_buf *), BLE_Q_RX_NUM, sizeof(void *));
/* One buffer per queue entry and per slot, and the one the datapath thread is decoding */
NET_BUF_POOL_FIXED_DEFINE(ble_rx_pool, (BLE_Q_RX_NUM + REORDER_SLOTS + 1),
			  (CONFIG_BT_ISO_RX_MTU * CONFIG_BT_AUDIO_CONCURRENT_RX_STREAMS_MAX),
			  sizeof(struct audio_metadata), NULL);

static struct {
	struct net_buf *slot[REORDER_SLOTS]; /* Sorted, oldest timestamp first */
	uint8_t num;
	bool next_valid;
	uint32_t next_ts_us;	    /* Timestamp of the next frame to pass on */
	struct audio_metadata tmpl; /* A received frame's metadata, for empty frames */
	bool tmpl_valid;
	uint8_t concealed_run;	   /* Empty frames passed on in a row */
	uint32_t frames_sent;
	uint32_t frames_incomplete; /* Passed on with a stream's data missing */
	uint32_t frames_concealed;  /* Passed on empty: nothing had come */
	uint32_t frames_late;	    /* Data that came after its frame had been passed on */
	uint32_t queue_overruns;
	uint32_t sdus;	   /* SDUs from the controller, all streams */
	uint32_t sdus_lost; /* Of these, reported lost or bad */
} reorder;

/* AuracastSub: the delay adjusts itself to the source (2026-12-18), so nothing
 * has to be set per source.
 *
 * Every source's last repeat of a frame ends just before the frame's timestamp, so from what a
 * source announces every source would need the same 5 to 6 ms on top of the minimum delay.
 * What differs is how often that last repeat is needed: with a good signal never. Measured on
 * rev C at -73 to -78 dBm with a Qualcomm transmitter ("Auracast_006c"): 4.3 % of the second
 * stream's packets came 1 to 3 ms before their timestamps, after their frames had been passed
 * on 5.5 ms before, so 4 to 5 % of the frames played one channel only; with 6 ms more, none.
 *
 * One channel is enough for the sub (play after the first packet), so a
 * frame that plays one channel alone is no reason to wait longer. The first version counted
 * every late packet and added 4 ms on that transmitter; this one counts only the frames that
 * were passed on with no audio at all.
 *
 * So the stage remembers the frames it passed on without audio, and counts those for which a
 * good packet then came that more delay, within CONFIG_AURACASTSUB_DELAY_AUTO_MAX_MS, would have
 * caught. When there are DLY_AUTO_RAISE_LATE or more of them in DLY_AUTO_WINDOW_FRAMES frames
 * (0.33 % in 30 s), the delay goes up by what the latest of them needed, once (sub_cfg.c keeps
 * the value in flash; the output mutes for about half a second, as for a trim change).
 *
 * It comes down by itself (everything recovers by itself in steady state, so nobody has
 * to power cycle the dongle or use the phone settings): when over
 * hold_frames frames (DLY_AUTO_LONG_FRAMES, 10 min, at first) fewer than 0.1 % of the frames
 * had audio only through the added time, the automatic part goes back to 0, with the same
 * short mute. Every rise after such a fall doubles hold_frames, up to DLY_AUTO_HOLD_MAX_FRAMES
 * (160 min), so a source that keeps needing it is not muted every ten minutes. A change of
 * the saved broadcast clears the automatic part too (bt_mgmt_scan_for_broadcast.c).
 *
 * sub_auto_diag is the state, readable by a debugger.
 */
#if CONFIG_AURACASTSUB_DELAY_AUTO_MAX_MS > 0
#define DLY_AUTO_WINDOW_FRAMES 3000
#define DLY_AUTO_RAISE_LATE    10
/* Frames passed on without audio that are remembered, newest first to go */
#define DLY_AUTO_SILENT_NUM    4
#define DLY_AUTO_LONG_FRAMES   60000
#define DLY_AUTO_HOLD_MAX_FRAMES (DLY_AUTO_LONG_FRAMES * 16)
/* Of hold_frames frames, this share must have needed the added time for it to stay */
#define DLY_AUTO_KEEP_DIV      1000
/* A packet must come this long before its frame is passed on */
#define DLY_AUTO_GUARD_US      500

volatile struct {
	uint32_t win_frames;  /* Frames passed on in this window */
	uint32_t late;	      /* Frames without audio in this window that more delay would save */
	int32_t need_us;      /* The most added delay any of them needed */
	uint32_t long_frames; /* Frames passed on in this long window */
	uint32_t used;	      /* Frames in it that had audio only through the automatic part */
	uint32_t raises;      /* Times the delay went up since the start */
	uint32_t silent_ts_us[DLY_AUTO_SILENT_NUM]; /* Frames passed on without audio */
	uint8_t silent_valid;			    /* One bit per entry */
	uint8_t silent_next;
	uint32_t hold_frames; /* Length of the long window */
	uint32_t falls;	      /* Times the delay went back to 0 since the start */
} sub_auto_diag = {.hold_frames = DLY_AUTO_LONG_FRAMES};

static void dly_auto_restart(void)
{
	sub_auto_diag.win_frames = 0;
	sub_auto_diag.late = 0;
	sub_auto_diag.need_us = 0;
	sub_auto_diag.long_frames = 0;
	sub_auto_diag.used = 0;
	sub_auto_diag.silent_valid = 0;
}

/* The frame with this timestamp has been passed on without audio from any stream */
static void dly_auto_silent(uint32_t ts_us)
{
	uint8_t i = sub_auto_diag.silent_next;

	sub_auto_diag.silent_ts_us[i] = ts_us;
	sub_auto_diag.silent_valid |= BIT(i);
	sub_auto_diag.silent_next = (i + 1) % DLY_AUTO_SILENT_NUM;
}

/* A good packet for the frame at ts_us came early_us before that timestamp, after the frame
 * had been passed on
 */
static void dly_auto_late(uint32_t ts_us, int32_t early_us)
{
	uint8_t i;

	/* Only a frame that went without audio counts, and only once */
	for (i = 0; i < DLY_AUTO_SILENT_NUM; i++) {
		if ((sub_auto_diag.silent_valid & BIT(i)) &&
		    abs((int32_t)(ts_us - sub_auto_diag.silent_ts_us[i])) < 1000) {
			break;
		}
	}

	if (i == DLY_AUTO_SILENT_NUM) {
		return;
	}

	sub_auto_diag.silent_valid &= ~BIT(i);

	int32_t need_us = sub_decode_margin_us - early_us + DLY_AUTO_GUARD_US -
			  audio_datapath_sub_delay_us_get();
	int32_t room_us =
		(CONFIG_AURACASTSUB_DELAY_AUTO_MAX_MS - sub_cfg_delay_auto_ms_get()) * 1000;

	if (need_us <= 0 || need_us > room_us) {
		/* Not for want of delay, or beyond what may be added (a packet the
		 * controller held back behind a lost one comes 12 ms and more late)
		 */
		return;
	}

	sub_auto_diag.late++;
	sub_auto_diag.need_us = MAX(sub_auto_diag.need_us, need_us);
}

/* A frame's first good packet came early_us before its timestamp, in time for the frame */
static void dly_auto_in_time(int32_t early_us)
{
	int32_t auto_us = sub_cfg_delay_auto_ms_get() * 1000;

	if (auto_us > 0 &&
	    early_us < sub_decode_margin_us - (audio_datapath_sub_delay_us_get() - auto_us)) {
		sub_auto_diag.used++;
	}
}

/* A frame has been passed on */
static void dly_auto_frame(void)
{
	if (++sub_auto_diag.win_frames >= DLY_AUTO_WINDOW_FRAMES) {
		if (sub_auto_diag.late >= DLY_AUTO_RAISE_LATE) {
			sub_cfg_delay_auto_set(sub_cfg_delay_auto_ms_get() +
					       (sub_auto_diag.need_us + 999) / 1000);
			sub_auto_diag.raises++;
			sub_auto_diag.long_frames = 0;
			sub_auto_diag.used = 0;
			if (sub_auto_diag.falls > 0) {
				/* Needed again after it was taken away: keep it longer */
				sub_auto_diag.hold_frames = MIN(sub_auto_diag.hold_frames * 2,
								DLY_AUTO_HOLD_MAX_FRAMES);
			}
		}

		sub_auto_diag.win_frames = 0;
		sub_auto_diag.late = 0;
		sub_auto_diag.need_us = 0;
	}

	if (++sub_auto_diag.long_frames >= sub_auto_diag.hold_frames) {
		if (sub_cfg_delay_auto_ms_get() > 0 &&
		    sub_auto_diag.used < sub_auto_diag.hold_frames / DLY_AUTO_KEEP_DIV) {
			sub_cfg_delay_auto_set(0);
			sub_auto_diag.falls++;
		}

		sub_auto_diag.long_frames = 0;
		sub_auto_diag.used = 0;
	}
}
#else
static inline void dly_auto_restart(void)
{
}
static inline void dly_auto_silent(uint32_t ts_us)
{
	ARG_UNUSED(ts_us);
}
static inline void dly_auto_late(uint32_t ts_us, int32_t early_us)
{
	ARG_UNUSED(ts_us);
	ARG_UNUSED(early_us);
}
static inline void dly_auto_in_time(int32_t early_us)
{
	ARG_UNUSED(early_us);
}
static inline void dly_auto_frame(void)
{
}
#endif /* CONFIG_AURACASTSUB_DELAY_AUTO_MAX_MS > 0 */

/* The ISO receive callback and the deadline work item both use the slots */
static K_MUTEX_DEFINE(reorder_mutex);
static void reorder_deadline_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(reorder_deadline_work, reorder_deadline_work_handler);

static int location_to_net_buf_index(enum bt_audio_location total_loc,
				     enum bt_audio_location srch_loc, uint8_t *index)
{
	uint8_t idx = 0;

	while (total_loc) {
		if (srch_loc & 0x01) {
			*index = idx;
			return 0;
		}

		/* Count the number of active locations */
		if (total_loc & 0x01) {
			idx++;
		}

		total_loc >>= 1;
		srch_loc >>= 1;
	}

	return -EINVAL;
}

static int audio_frame_add(struct net_buf *audio_frame, struct net_buf const *const audio_frame_rx,
			   struct audio_metadata *meta, enum bt_audio_location stream_locations)
{
	int ret;
	uint32_t offset = 0;

	if (audio_frame == NULL || audio_frame_rx == NULL || meta == NULL) {
		LOG_ERR("Invalid input parameters");
		return -EINVAL;
	}

	if (meta->locations != stream_locations) {
		/* Get net_buf_index for given location */
		uint8_t net_buf_index = 0;

		ret = location_to_net_buf_index(stream_locations, meta->locations, &net_buf_index);
		if (ret) {
			LOG_ERR("Invalid location index, ret: %d", ret);
			return ret;
		}

		/* Calculate offset in net_buf */
		offset = net_buf_index * meta->bytes_per_location;

		if (offset > audio_frame->size - audio_frame_rx->len) {
			LOG_ERR("Calculated offset too large: %d", offset);
			return -EINVAL;
		}
	}

	if (audio_frame_rx->len && !meta->bad_data) {
		/* Copy audio data to the correct offset */
		memcpy(&audio_frame->data[offset], audio_frame_rx->data, audio_frame_rx->len);
	}

	return 0;
}

/* Drop everything that is waiting, e.g. when the stream stops or a new sync starts */
static void reorder_reset(void)
{
	for (uint8_t i = 0; i < reorder.num; i++) {
		net_buf_unref(reorder.slot[i]);
		reorder.slot[i] = NULL;
	}

	reorder.num = 0;
	reorder.next_valid = false;
	reorder.concealed_run = 0;
	dly_auto_restart();
}

/* How long after its timestamp a frame may wait for its data. Negative: it is passed on before
 * its timestamp, with the channels that have come (AuracastSub minimum delay, audio_datapath.c).
 */
static int32_t reorder_late_limit_us(void)
{
	return audio_datapath_sub_delay_us_get() - sub_decode_margin_us;
}

/* Hand a frame to the datapath thread */
static void reorder_queue_put(struct net_buf *audio_frame)
{
	int ret;

	if (k_msgq_num_free_get(&ble_q_rx) == 0) {
		struct net_buf *stale_buf = NULL;
		/* FIFO buffer is full, swap out oldest frame for a new one */
		ret = k_msgq_get(&ble_q_rx, (void *)&stale_buf, K_NO_WAIT);
		/* Checking return value of k_msgq_get() is not necessary here,
		 * as we are already checking for free space above.
		 */
		if (stale_buf != NULL) {
			reorder.queue_overruns++;

			if ((reorder.queue_overruns % 100) == 1) {
				LOG_WRN("BLE ISO RX overrun: Num: %d", reorder.queue_overruns);
			}

			net_buf_unref(stale_buf);
		}
	}

	ret = k_msgq_put(&ble_q_rx, (void *)&audio_frame, K_NO_WAIT);
	ERR_CHK_MSG(ret, "Failed to put audio frame into queue");

	reorder.frames_sent++;
	dly_auto_frame();
	if ((reorder.frames_sent % REORDER_LOG_FRAMES) == 0) {
		LOG_INF("RX: %u SDUs, %u lost on air; %u frames passed on, %u with a stream "
			"missing, %u empty, %u pieces too late, %u queue overruns",
			reorder.sdus, reorder.sdus_lost, reorder.frames_sent,
			reorder.frames_incomplete, reorder.frames_concealed, reorder.frames_late,
			reorder.queue_overruns);
	}
}

/* Take the oldest slot out */
static struct net_buf *reorder_slot_pop(void)
{
	struct net_buf *audio_frame = reorder.slot[0];

	reorder.num--;
	memmove(&reorder.slot[0], &reorder.slot[1], reorder.num * sizeof(reorder.slot[0]));
	reorder.slot[reorder.num] = NULL;

	return audio_frame;
}

/* Pass the oldest slot on: it is the next frame in line */
static void reorder_send_oldest(uint8_t num_active_streams, enum bt_audio_location stream_locations)
{
	struct net_buf *audio_frame = reorder_slot_pop();
	struct audio_metadata *meta = net_buf_user_data(audio_frame);

	if (audio_metadata_num_loc_get(meta) < num_active_streams) {
		/* A stream's frame did not come in time: its part of the buffer is zero. Mark
		 * it bad, so the decoder conceals it, as it does for a frame the controller
		 * reported lost.
		 */
		uint32_t missing = stream_locations & ~meta->locations;

		meta->locations |= missing;
		meta->bad_data |= missing;
		reorder.frames_incomplete++;
	}

	if ((meta->locations & ~meta->bad_data) == 0) {
		dly_auto_silent(meta->ref_ts_us);
	}

	reorder.next_ts_us = meta->ref_ts_us + meta->data_len_us;
	reorder.concealed_run = 0;

	reorder_queue_put(audio_frame);
}

/* Nothing has come for the next frame in line: pass an empty bad frame on in its place */
static void reorder_send_empty(uint8_t num_active_streams, enum bt_audio_location stream_locations)
{
	struct net_buf *audio_frame = net_buf_alloc(&ble_rx_pool, K_NO_WAIT);
	uint32_t ts_us = reorder.next_ts_us;

	reorder.next_ts_us += reorder.tmpl.data_len_us;
	reorder.concealed_run++;
	reorder.frames_concealed++;
	dly_auto_silent(ts_us);

	if (audio_frame == NULL) {
		LOG_WRN_RATELIMIT_RATE(1000, "Out of RX buffers");
		return;
	}

	struct audio_metadata *meta = net_buf_user_data(audio_frame);

	*meta = reorder.tmpl;
	meta->ref_ts_us = ts_us;
	meta->data_rx_ts_us = ts_us;
	meta->locations = stream_locations;
	meta->bad_data = stream_locations;

	memset(net_buf_add(audio_frame, meta->bytes_per_location * num_active_streams), 0,
	       meta->bytes_per_location * num_active_streams);

	reorder_queue_put(audio_frame);
}

/* Pass on every frame that is ready or due, in order, then set the alarm for the next one */
static void reorder_release(uint32_t now_us, uint8_t num_active_streams,
			    enum bt_audio_location stream_locations)
{
	int32_t late_limit_us = reorder_late_limit_us();

	while (true) {
		struct audio_metadata *meta = NULL;
		bool complete = false;

		if (reorder.num > 0) {
			meta = net_buf_user_data(reorder.slot[0]);
			complete = audio_metadata_num_loc_get(meta) >= num_active_streams;
		}

		if (!reorder.next_valid) {
			/* (Re)start: the oldest frame that waits is the first in line, once it
			 * is whole or due
			 */
			if (meta == NULL) {
				break;
			}

			if (!complete && ((int32_t)(now_us - meta->ref_ts_us) <= late_limit_us)) {
				break;
			}

			reorder.next_ts_us = meta->ref_ts_us;
			reorder.next_valid = true;
		}

		if (meta != NULL) {
			int32_t diff_us = (int32_t)(meta->ref_ts_us - reorder.next_ts_us);
			int32_t tol_us = meta->data_len_us / 2;

			if (diff_us < -tol_us) {
				/* Older than the frame in line: should not get in here */
				net_buf_unref(reorder_slot_pop());
				reorder.frames_late++;
				continue;
			}

			if (diff_us <= tol_us) {
				/* The frame in line */
				if (!complete &&
				    ((int32_t)(now_us - meta->ref_ts_us) <= late_limit_us)) {
					break;
				}

				reorder_send_oldest(num_active_streams, stream_locations);
				continue;
			}
		}

		/* Nothing has come yet for the frame in line */
		if ((int32_t)(now_us - reorder.next_ts_us) <= late_limit_us) {
			break;
		}

		if (!reorder.tmpl_valid || reorder.concealed_run >= REORDER_CONCEAL_MAX) {
			LOG_WRN("No audio frames for %d ms: waiting for the next ones",
				(reorder.concealed_run * reorder.tmpl.data_len_us) / 1000);
			reorder.next_valid = false;
			reorder.concealed_run = 0;
			continue;
		}

		reorder_send_empty(num_active_streams, stream_locations);
	}

	/* Wake up when the frame in line (or, before the start, the oldest one) is due */
	uint32_t due_ts_us;

	if (reorder.next_valid) {
		due_ts_us = reorder.next_ts_us;
	} else if (reorder.num > 0) {
		due_ts_us = ((struct audio_metadata *)net_buf_user_data(reorder.slot[0]))->ref_ts_us;
	} else {
		(void)k_work_cancel_delayable(&reorder_deadline_work);
		return;
	}

	int32_t delay_us = (int32_t)(due_ts_us + late_limit_us - now_us) + 100;

	(void)k_work_reschedule(&reorder_deadline_work, K_USEC(MAX(delay_us, 100)));
}

/* A frame is due and its data has not all come */
static void reorder_deadline_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	uint8_t num_active_streams = 0;
	enum bt_audio_location stream_locations = 0;

	k_mutex_lock(&reorder_mutex, K_FOREVER);

	if (stream_state_get() != STATE_STREAMING ||
	    le_audio_concurrent_sync_num_get(&num_active_streams, &stream_locations) ||
	    num_active_streams == 0) {
		reorder_reset();
	} else {
		reorder_release(audio_sync_timer_capture(), num_active_streams, stream_locations);
	}

	k_mutex_unlock(&reorder_mutex);
}

/* Put a stream's frame into its timestamp's slot and pass on what is ready */
static void reorder_frame_add(struct net_buf *audio_frame_rx, struct audio_metadata *meta,
			      uint8_t num_active_streams, enum bt_audio_location stream_locations)
{
	int ret;
	uint32_t now_us = audio_sync_timer_capture();
	int32_t tol_us = meta->data_len_us / 2;

	/* A timestamp far from the ones waiting or passed on: another sync, start again */
	if (reorder.num > 0 || reorder.next_valid) {
		uint32_t known_ts_us = (reorder.num > 0)
					       ? ((struct audio_metadata *)net_buf_user_data(
							  reorder.slot[reorder.num - 1]))
							 ->ref_ts_us
					       : reorder.next_ts_us;

		if (abs((int32_t)(meta->ref_ts_us - known_ts_us)) > REORDER_RESYNC_US) {
			LOG_WRN("Timestamp jump (%u -> %u us), reorder stage restarted",
				known_ts_us, meta->ref_ts_us);
			reorder_reset();
		}
	}

	reorder.tmpl = *meta;
	reorder.tmpl_valid = true;

	/* Pass on what is due before looking for this frame's slot */
	reorder_release(now_us, num_active_streams, stream_locations);

	/* The frame this one belongs to has been passed on already */
	if (reorder.next_valid && (int32_t)(meta->ref_ts_us - reorder.next_ts_us) < -tol_us) {
		reorder.frames_late++;
		if (!meta->bad_data) {
			dly_auto_late(meta->ref_ts_us, (int32_t)(meta->ref_ts_us - now_us));
		}
		return;
	}

	/* Find this timestamp's slot, or the place for a new one */
	uint8_t pos = 0;
	struct net_buf *audio_frame = NULL;

	for (pos = 0; pos < reorder.num; pos++) {
		struct audio_metadata *slot_meta = net_buf_user_data(reorder.slot[pos]);
		int32_t diff_us = (int32_t)(meta->ref_ts_us - slot_meta->ref_ts_us);

		if (abs(diff_us) < tol_us) {
			audio_frame = reorder.slot[pos];
			break;
		}

		if (diff_us < 0) {
			/* Older than this slot: the new slot goes before it */
			break;
		}
	}

	if (audio_frame != NULL) {
		struct audio_metadata *existing_meta = net_buf_user_data(audio_frame);

		if (existing_meta->locations & meta->locations) {
			LOG_ERR("Received audio frame with same timestamp and same "
				"locations, discarding new data");
			return;
		}

		if (!meta->bad_data && (existing_meta->locations & ~existing_meta->bad_data) == 0) {
			/* The frame's first audio */
			dly_auto_in_time((int32_t)(meta->ref_ts_us - now_us));
		}

		/* Add location and bad_frame status to the joint audio frame */
		existing_meta->locations |= meta->locations;
		existing_meta->bad_data |= meta->bad_data;

		ret = audio_frame_add(audio_frame, audio_frame_rx, meta, stream_locations);
		if (ret) {
			LOG_ERR("Failed to add audio frame data");
			/* The slot stays: it is passed on with this stream marked bad */
			existing_meta->bad_data |= meta->locations;
		}
	} else {
		if (reorder.num == REORDER_SLOTS) {
			/* Timestamps further ahead than frames ever arrive */
			reorder.frames_late++;
			LOG_WRN_RATELIMIT_RATE(1000, "No slot for audio frame (ts %u, in line %u)",
					       meta->ref_ts_us, reorder.next_ts_us);
			return;
		}

		audio_frame = net_buf_alloc(&ble_rx_pool, K_NO_WAIT);
		if (audio_frame == NULL) {
			LOG_WRN_RATELIMIT_RATE(1000, "Out of RX buffers");
			return;
		}

		/* The datapath measures the presentation delay as (time played - time received)
		 * and compares it with (presentation delay - (time received - timestamp)). The
		 * frames of one ISO interval arrive together, 10 to 28 ms early, so the real
		 * time of arrival says nothing about the frame. Every frame counts as received
		 * at its timestamp instead: both terms then only depend on when the frame is
		 * played, and the delay the datapath locks to is the presentation delay itself.
		 */
		meta->data_rx_ts_us = meta->ref_ts_us;

		if (!meta->bad_data) {
			dly_auto_in_time((int32_t)(meta->ref_ts_us - now_us));
		}

		/* Store metadata from the first frame */
		memcpy(net_buf_user_data(audio_frame), meta, sizeof(struct audio_metadata));

		/* Set aside memory in net_buf for all locations; a stream whose frame does not
		 * come leaves zeros
		 */
		memset(net_buf_add(audio_frame, meta->bytes_per_location * num_active_streams), 0,
		       meta->bytes_per_location * num_active_streams);

		ret = audio_frame_add(audio_frame, audio_frame_rx, meta, stream_locations);
		if (ret) {
			LOG_ERR("Failed to add audio frame data");
			net_buf_unref(audio_frame);
			return;
		}

		memmove(&reorder.slot[pos + 1], &reorder.slot[pos],
			(reorder.num - pos) * sizeof(reorder.slot[0]));
		reorder.slot[pos] = audio_frame;
		reorder.num++;
	}

	/* Pass on what this frame completed */
	reorder_release(now_us, num_active_streams, stream_locations);
}

/* Callback for handling ISO RX */
void le_audio_rx_data_handler(struct net_buf *audio_frame_rx, struct audio_metadata *meta,
			      uint8_t location_index)
{
	int ret;
	static struct rx_stats rx_stats[CONFIG_BT_AUDIO_CONCURRENT_RX_STREAMS_MAX];
	static uint32_t num_thrown;

	__ASSERT_NO_MSG(audio_frame_rx != NULL);
	__ASSERT_NO_MSG(meta != NULL);

	if (!initialized) {
		ERR_CHK_MSG(-EPERM, "Data received but le_audio_rx is not initialized");
	}

	if (meta->bad_data) {
		rx_stats[location_index].bad_or_empty_frame_cnt++;
	} else {
		rx_stats[location_index].good_frame_cnt++;
	}

	uint64_t total_frames = rx_stats[location_index].good_frame_cnt +
				rx_stats[location_index].bad_or_empty_frame_cnt;
	double bad_frame_percentage =
		(total_frames > 0) ? (((double)rx_stats[location_index].bad_or_empty_frame_cnt /
				       total_frames) *
				      100)
				   : 0.0;

	if ((total_frames % 100) == 0 && (total_frames != 0)) {
		/* NOTE: The string below is used by the Nordic CI system */
		LOG_DBG("ISO RX SDUs: Loc: %u Total: %llu Bad: %llu", location_index, total_frames,
			rx_stats[location_index].bad_or_empty_frame_cnt);
	}

	LOG_DBG_RATELIMIT_RATE(
		10000, "Bad or 0 SDU: Loc: %u Total: %llu Empty/bad: %llu (%2.3f %%)",
		location_index, total_frames, rx_stats[location_index].bad_or_empty_frame_cnt,
		bad_frame_percentage);

	if (stream_state_get() != STATE_STREAMING) {
		/* Throw away data */
		k_mutex_lock(&reorder_mutex, K_FOREVER);
		reorder_reset();
		k_mutex_unlock(&reorder_mutex);

		num_thrown++;
		if ((num_thrown % 100) == 1) {
			LOG_WRN("Not in streaming state (%d), thrown %d packet(s)",
				stream_state_get(), num_thrown);
		}
		return;
	}

	if (location_index != 0 && (CONFIG_AUDIO_DEV == GATEWAY)) {
		/* Only the first device will be used as mic input on gateway */
		return;
	}

	uint8_t num_active_streams = 0;
	enum bt_audio_location stream_locations = 0;

	ret = le_audio_concurrent_sync_num_get(&num_active_streams, &stream_locations);
	if (ret) {
		LOG_ERR("Failed to get number of active streams: %d", ret);
		return;
	}

	/* AuracastSub: when this SDU came, against its timestamp (sub_arr_diag) */
	int32_t early_us = (int32_t)(meta->ref_ts_us - audio_sync_timer_capture());
	int32_t bin = (SUB_ARR_BINS - 9) - ((early_us + 1000000) / 1000 - 1000);

	bin = CLAMP(bin, 0, SUB_ARR_BINS - 1);
	if (meta->bad_data) {
		sub_arr_diag.lost[bin]++;
	} else if (location_index < CONFIG_BT_AUDIO_CONCURRENT_RX_STREAMS_MAX) {
		sub_arr_diag.good[location_index][bin]++;
	}

	k_mutex_lock(&reorder_mutex, K_FOREVER);
	reorder.sdus++;
	if (meta->bad_data) {
		reorder.sdus_lost++;
	}

	reorder_frame_add(audio_frame_rx, meta, num_active_streams, stream_locations);
	k_mutex_unlock(&reorder_mutex);
}

/**
 * @brief	Receive data from BLE through a k_fifo and send to USB or audio datapath.
 */
static void audio_datapath_thread(void *dummy1, void *dummy2, void *dummy3)
{
	ARG_UNUSED(dummy1);
	ARG_UNUSED(dummy2);
	ARG_UNUSED(dummy3);

	int ret;
	struct net_buf *audio_frame = NULL;

	while (1) {
		ret = k_msgq_get(&ble_q_rx, (void *)&audio_frame, K_FOREVER);
		ERR_CHK(ret);

		if (IS_ENABLED(CONFIG_AUDIO_SOURCE_USB) && (CONFIG_AUDIO_DEV == GATEWAY)) {
			ret = audio_system_decode(audio_frame);
			ERR_CHK(ret);
		} else {
			audio_datapath_stream_out(audio_frame);
		}

		net_buf_unref(audio_frame);

		STACK_USAGE_PRINT("audio_datapath_thread", &audio_datapath_thread_data);
	}
}

static int audio_datapath_thread_create(void)
{
	int ret;

	audio_datapath_thread_id = k_thread_create(
		&audio_datapath_thread_data, audio_datapath_thread_stack,
		CONFIG_AUDIO_DATAPATH_STACK_SIZE, (k_thread_entry_t)audio_datapath_thread, NULL,
		NULL, NULL, K_PRIO_PREEMPT(CONFIG_AUDIO_DATAPATH_THREAD_PRIO), 0, K_NO_WAIT);
	ret = k_thread_name_set(audio_datapath_thread_id, "Audio_datapath");
	if (ret) {
		LOG_ERR("Failed to create audio_datapath thread");
		return ret;
	}

	return 0;
}

void le_audio_rx_sub_stats_get(uint32_t *frames, uint32_t *sdus, uint32_t *sdus_lost)
{
	*frames = reorder.frames_sent;
	*sdus = reorder.sdus;
	*sdus_lost = reorder.sdus_lost;
}

int le_audio_rx_init(void)
{
	int ret;

	if (initialized) {
		return -EALREADY;
	}

	ret = audio_datapath_thread_create();
	if (ret) {
		return ret;
	}

	initialized = true;

	return 0;
}
