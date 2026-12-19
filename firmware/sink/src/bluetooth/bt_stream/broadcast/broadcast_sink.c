/*
 * Copyright (c) 2022 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "broadcast_sink.h"

#include <stdlib.h>
#include <zephyr/zbus/zbus.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/audio/audio.h>
#include <zephyr/bluetooth/audio/pacs.h>
#include <zephyr/bluetooth/audio/csip.h>
#include <zephyr/bluetooth/audio/cap.h>
#include <zephyr/sys/byteorder.h>

/* TODO: Remove when a get_info function is implemented in host */
#include <../subsys/bluetooth/audio/bap_endpoint.h>

#include "bt_mgmt.h"
#include "macros_common.h"
#include "zbus_common.h"
#include "device_location.h"
#include "audio_defines.h"

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(broadcast_sink, CONFIG_BROADCAST_SINK_LOG_LEVEL);

BUILD_ASSERT(CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT <= 2,
	     "A maximum of two broadcast streams are currently supported");

ZBUS_CHAN_DEFINE(le_audio_chan, struct le_audio_msg, NULL, NULL, ZBUS_OBSERVERS_EMPTY,
		 ZBUS_MSG_INIT(0));

static uint8_t bis_encryption_key[BT_ISO_BROADCAST_CODE_SIZE] = {0};
static bool broadcast_code_received;
/* AuracastSub (2026-12-18): the password written through the dongle's own service and kept in
 * flash (sub_cfg.c). Used for an encrypted BIG when no assistant has sent a code for it.
 */
static uint8_t sub_code[BT_ISO_BROADCAST_CODE_SIZE];
static bool sub_code_valid;
struct audio_codec_info {
	uint8_t id;
	uint16_t cid;
	uint16_t vid;
	int frequency;
	int frame_duration_us;
	enum bt_audio_location chan_allocation;
	int octets_per_sdu;
	int bitrate;
	int blocks_per_sdu;
	uint32_t pd;
};

struct stream_info {
	struct bt_bap_base_codec_id codec_id;
	uint8_t subgroup_index;
	uint8_t bis_index;
};

static struct bt_bap_broadcast_sink *broadcast_sink;
static struct bt_bap_stream audio_streams[CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT];
static struct bt_bap_stream *audio_streams_p[ARRAY_SIZE(audio_streams)];
static struct audio_codec_info audio_codec_info[CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT];
static uint32_t bis_index_bitfield;
static struct bt_le_per_adv_sync *pa_sync_stored;

/* The values of sync_stream_cnt and active_stream_index must never become larger
 * than the sizes of the arrays above (audio_streams etc.)
 */
static uint8_t sync_stream_cnt;

static struct bt_audio_codec_cap codec_cap = BT_AUDIO_CODEC_CAP_LC3(
	BT_AUDIO_CODEC_CAPABILIY_FREQ,
	(BT_AUDIO_CODEC_CAP_DURATION_10 | BT_AUDIO_CODEC_CAP_DURATION_PREFER_10),
	BT_AUDIO_CODEC_CAP_CHAN_COUNT_SUPPORT(1),
	LE_AUDIO_SDU_SIZE_OCTETS(CONFIG_LC3_BITRATE_MIN, 10000),
	LE_AUDIO_SDU_SIZE_OCTETS(CONFIG_LC3_BITRATE_MAX, 10000), 1u, BT_AUDIO_CONTEXT_TYPE_ANY);

static struct bt_pacs_cap capabilities = {
	.codec_cap = &codec_cap,
};

#define AVAILABLE_SINK_CONTEXT (BT_AUDIO_CONTEXT_TYPE_ANY)
#define PROGRAM_INFO_MAX_LEN   256

static le_audio_receive_cb receive_cb;

static bool init_routine_completed;
static bool paused;

static struct bt_csip_set_member_svc_inst *csip;

static uint8_t flags_adv_data;
static uint8_t bass_service_uuid[BT_UUID_SIZE_16];
static uint8_t gap_appear_adv_data[BT_UUID_SIZE_16];
static uint8_t csip_rsi_adv_data[BT_CSIP_RSI_SIZE];

#define CSIP_SET_SIZE 2
enum csip_set_rank {
	CSIP_HL_RANK = 1,
	CSIP_HR_RANK = 2
};

static int stream_index_get(const struct bt_bap_stream *stream)
{
	for (int i = 0; i < ARRAY_SIZE(audio_streams); i++) {
		if (stream == &audio_streams[i]) {
			return i;
		}
	}

	return -ENODEV;
}

/* Callback for locking state change from server side */
static void csip_lock_changed_cb(struct bt_conn *conn, struct bt_csip_set_member_svc_inst *csip,
				 bool locked)
{
	LOG_DBG("Client %p %s the lock", (void *)conn, locked ? "locked" : "released");
}

/* Callback for SIRK read request from peer side */
static uint8_t sirk_read_req_cb(struct bt_conn *conn, struct bt_csip_set_member_svc_inst *csip)
{
	/* Accept the request to read the SIRK, but return encrypted SIRK instead of plaintext */
	return BT_CSIP_READ_SIRK_REQ_RSP_ACCEPT_ENC;
}

static struct bt_csip_set_member_cb csip_callbacks = {
	.lock_changed = csip_lock_changed_cb,
	.sirk_read_req = sirk_read_req_cb,
};

struct bt_csip_set_member_register_param csip_param = {
	.set_size = CSIP_SET_SIZE,
	.lockable = true,
	.cb = &csip_callbacks,
};

static int broadcast_sink_cleanup(void)
{
	int ret;

	init_routine_completed = false;

	if (broadcast_sink != NULL) {
		ret = bt_bap_broadcast_sink_delete(broadcast_sink);
		if (ret && ret != -EALREADY) {
			return ret;
		}

		broadcast_sink = NULL;
	}

	return 0;
}

static void bis_cleanup_worker(struct k_work *work)
{
	int ret;

	ret = broadcast_sink_cleanup();
	if (ret) {
		LOG_WRN("Failed to clean up BISes: %d", ret);
	}
}

K_WORK_DEFINE(bis_cleanup_work, bis_cleanup_worker);

static void le_audio_event_publish(enum le_audio_evt_type event)
{
	int ret;
	struct le_audio_msg msg;

	if (event == LE_AUDIO_EVT_SYNC_LOST) {
		msg.pa_sync = pa_sync_stored;
		pa_sync_stored = NULL;
	}

	msg.event = event;

	ret = zbus_chan_pub(&le_audio_chan, &msg, LE_AUDIO_ZBUS_EVENT_WAIT_TIME);
	ERR_CHK(ret);
}

static void get_codec_info(const struct bt_audio_codec_cfg *codec,
			   struct audio_codec_info *codec_info)
{
	int ret;

	ret = le_audio_freq_hz_get(codec, &codec_info->frequency);
	if (ret) {
		LOG_DBG("Failed retrieving sampling frequency: %d", ret);
	}

	ret = le_audio_duration_us_get(codec, &codec_info->frame_duration_us);
	if (ret) {
		LOG_DBG("Failed retrieving frame duration: %d", ret);
	}

	ret = bt_audio_codec_cfg_get_chan_allocation(codec, &codec_info->chan_allocation, false);
	if (ret == -ENODATA) {
		/* Codec channel allocation not set, defaulting to 0 */
		codec_info->chan_allocation = 0;
	} else if (ret) {
		LOG_DBG("Failed retrieving channel allocation: %d", ret);
	}

	ret = le_audio_octets_per_frame_get(codec, &codec_info->octets_per_sdu);
	if (ret) {
		LOG_DBG("Failed retrieving octets per frame: %d", ret);
	}

	ret = le_audio_bitrate_get(codec, &codec_info->bitrate);
	if (ret) {
		LOG_DBG("Failed calculating bitrate: %d", ret);
	}

	ret = le_audio_frame_blocks_per_sdu_get(codec, &codec_info->blocks_per_sdu);
	if (codec_info->octets_per_sdu < 0) {
		LOG_DBG("Failed retrieving frame blocks per SDU: %d", codec_info->octets_per_sdu);
	}
}

static void stream_started_cb(struct bt_bap_stream *stream)
{
	le_audio_event_publish(LE_AUDIO_EVT_STREAMING);
	sync_stream_cnt++;

	/* NOTE: The string below is used by the Nordic CI system */
	LOG_INF("Stream index %d started", stream_index_get(stream));
	le_audio_print_codec(stream->codec_cfg, BT_AUDIO_DIR_SINK);
}

static void stream_stopped_cb(struct bt_bap_stream *stream, uint8_t reason)
{
	if (sync_stream_cnt == 0) {
		LOG_WRN("Stream stopped, but no streams are currently synced");
		return;
	}
	sync_stream_cnt--;

	switch (reason) {
	case BT_HCI_ERR_LOCALHOST_TERM_CONN:
		LOG_INF("Stream stopped by user");
		le_audio_event_publish(LE_AUDIO_EVT_NOT_STREAMING);

		break;

	case BT_HCI_ERR_CONN_FAIL_TO_ESTAB:
		/* Fall-through */
	case BT_HCI_ERR_CONN_TIMEOUT:
		LOG_INF("Stream sync lost");
		k_work_submit(&bis_cleanup_work);

		le_audio_event_publish(LE_AUDIO_EVT_SYNC_LOST);

		break;

	case BT_HCI_ERR_REMOTE_USER_TERM_CONN:
		LOG_INF("Broadcast source stopped streaming");
		le_audio_event_publish(LE_AUDIO_EVT_NOT_STREAMING);

		break;

	case BT_HCI_ERR_TERM_DUE_TO_MIC_FAIL:
		LOG_INF("MIC fail. The encryption key may be wrong");
		break;

	default:
		LOG_WRN("Unhandled reason: %d", reason);

		break;
	}

	/* NOTE: The string below is used by the Nordic CI system */
	LOG_INF("Stream index %d stopped. Reason: %d", stream_index_get(stream), reason);
}

/* AuracastSub: SDU timestamp correction (2026-12-17, first rev C board on the LG TV's broadcast).
 *
 * With more than one SDU per ISO interval (the LG TV: 3 SDUs of 10 ms per 30 ms interval), the
 * SoftDevice Controller's SDU timestamps are wrong. Measured on the board, with the controller's
 * own packet sequence numbers (which count up by one per SDU, lost ones included):
 *   - an interval's 3 SDUs carry its 3 timestamps (X, X + 10 ms, X + 20 ms) rotated: the offset
 *     follows (sequence number mod 3), not the SDU's place in the interval. At one time the SDUs
 *     were stamped X+20, X, X+10; after the 16-bit sequence number had wrapped (65536 is not a
 *     multiple of 3), X+10, X+20, X;
 *   - a lost SDU is stamped (the SDU before + 10 ms), right or wrong.
 * X itself fits the radio timing (the interval's first SDU arrives 10 ms before X: BIG sync delay).
 *
 * The timestamps that mean anything are therefore (a base + sequence number x SDU interval), and
 * every SDU, lost ones too, gets its timestamp that way. All BIS of the BIG share the base: they
 * carry the same sequence numbers and timestamps. The base comes from the stamps of valid SDUs:
 *   - to within a multiple of the SDU interval from any single one: the rotation moves a stamp
 *     by whole SDU intervals only. Each valid SDU so corrects the base for the drift between the
 *     broadcaster's clock and ours (some us per second; the audio clock is locked to these
 *     timestamps to within tens of us, so a base that is not kept up unlocks it);
 *   - the multiple from a run of valid SDUs in sequence on one BIS that is one interval long: the
 *     rotation's shifts add up to zero over an interval, so the mean of (stamp - sequence number
 *     x SDU interval) over the run is the base, whatever the rotation. This sets the base at the
 *     start. Later runs only check it: one that disagrees is left out (the sequence number just
 *     wrapped, so the run mixes two rotations); only if that goes on is the new base taken.
 * With one SDU per interval nothing is changed.
 */
#define TS_FIX_SDUS_PER_INTERVAL_MAX 8
/* A stamp further than this from the base (whole SDU intervals apart) is not a drift */
#define TS_FIX_STEP_MAX_US 1000
/* Runs in a row with another base before it is taken */
#define TS_FIX_RELOCK_CNT 30

struct ts_fix_stream {
	bool seq_valid;
	uint16_t prev_seq;
	uint32_t count; /* SDUs counted: the sequence number without its 16-bit wrap */
	uint32_t win[TS_FIX_SDUS_PER_INTERVAL_MAX]; /* stamp - count * SDU interval, newest last */
	uint8_t run;				    /* Valid SDUs in sequence in win */
};

static struct {
	bool locked;
	uint32_t base_us; /* An SDU's timestamp is base_us + count * SDU interval (mod 2^32) */
	uint8_t rejects;
	bool count_valid;
	uint32_t last_count; /* Of the newest SDU on any BIS */
	uint32_t sdu_interval_us;
	uint8_t sdus_per_interval;
	struct ts_fix_stream stream[CONFIG_BT_BAP_BROADCAST_SNK_STREAM_COUNT];
} ts_fix;

/* What the controller's stamps did against the base, kept in RAM for a debugger (the release
 * build has no log): the last 8 corrections over 10 us, newest at (steps - 1) % 8.
 */
volatile struct {
	uint32_t steps;	       /* Corrections over 10 us that were applied */
	int32_t step_us[8];
	uint32_t step_count[8]; /* SDU count at the correction */
	uint32_t refused;      /* Stamps too far from the base to be used */
	int32_t refused_us;    /* The last one's distance */
	uint32_t run_rejects;  /* Runs that gave another base */
	uint32_t relocks;      /* Times the base was taken anew */
} sub_ts_diag;
volatile uint32_t sub_ts_base_us; /* Copy of the base, for audio_datapath.c's diagnostics */

/* Remember the BIG's timing; called before the streams are synced */
static void sdu_ts_fix_setup(const struct bt_iso_biginfo *biginfo)
{
	uint32_t sdus = 1;

	if (biginfo->framing == 0 && biginfo->sdu_interval != 0) {
		sdus = DIV_ROUND_CLOSEST(biginfo->iso_interval * 1250U, biginfo->sdu_interval);
	}

	if (sdus > TS_FIX_SDUS_PER_INTERVAL_MAX) {
		LOG_WRN("%u SDUs per ISO interval: timestamps are used as they come", sdus);
		sdus = 1;
	}

	memset(&ts_fix, 0, sizeof(ts_fix));
	ts_fix.sdu_interval_us = biginfo->sdu_interval;
	ts_fix.sdus_per_interval = MAX(sdus, 1);
}

/* Returns false while the base is not known yet (the BIG's first SDUs) */
static bool sdu_ts_fix(struct ts_fix_stream *fix, const struct bt_iso_recv_info *info,
		       uint32_t *ts_us)
{
	uint8_t win = ts_fix.sdus_per_interval;
	int32_t sdu_us = ts_fix.sdu_interval_us;

	if (win <= 1) {
		*ts_us = info->ts;
		return true;
	}

	if (fix->seq_valid) {
		int16_t step = (int16_t)(info->seq_num - fix->prev_seq);

		if (step != 1) {
			/* Not the next SDU: the run of SDUs in sequence ends */
			fix->run = 0;
		}

		fix->count += step;
	} else {
		/* This BIS's first SDU: count on from the other BIS, which may have seen the
		 * sequence number wrap
		 */
		if (ts_fix.count_valid) {
			fix->count = ts_fix.last_count +
				     (int16_t)(info->seq_num - (uint16_t)ts_fix.last_count);
		} else {
			fix->count = info->seq_num;
		}

		fix->seq_valid = true;
	}

	fix->prev_seq = info->seq_num;
	ts_fix.last_count = fix->count;
	ts_fix.count_valid = true;

	uint32_t nominal_us = fix->count * (uint32_t)sdu_us;

	if ((info->flags & BT_ISO_FLAGS_VALID) && (info->flags & BT_ISO_FLAGS_TS)) {
		if (ts_fix.locked) {
			/* Follow the drift: the stamp's distance from the nearest whole number of
			 * SDU intervals
			 */
			int32_t err_us = (int32_t)(info->ts - (ts_fix.base_us + nominal_us));
			int32_t steps = (err_us + ((err_us >= 0) ? (sdu_us / 2) : -(sdu_us / 2))) /
					sdu_us;
			int32_t drift_us = err_us - (steps * sdu_us);

			if (abs(steps) < win && abs(drift_us) <= TS_FIX_STEP_MAX_US) {
				ts_fix.base_us += drift_us;

				if (abs(drift_us) > 10) {
					uint32_t i = sub_ts_diag.steps % 8;

					sub_ts_diag.step_us[i] = drift_us;
					sub_ts_diag.step_count[i] = fix->count;
					sub_ts_diag.steps++;
				}
			} else {
				sub_ts_diag.refused++;
				sub_ts_diag.refused_us = err_us;
			}
		}

		if (fix->run == win) {
			memmove(&fix->win[0], &fix->win[1], (win - 1) * sizeof(fix->win[0]));
			fix->run--;
		}

		fix->win[fix->run++] = info->ts - nominal_us;

		if (fix->run == win) {
			/* Mean, taken around the newest value: the values wrap at 2^32 */
			int32_t sum_us = 0;

			for (uint8_t i = 0; i < win; i++) {
				sum_us += (int32_t)(fix->win[i] - fix->win[win - 1]);
			}

			uint32_t base_us = fix->win[win - 1] + (uint32_t)(sum_us / (int32_t)win);

			if (!ts_fix.locked) {
				ts_fix.base_us = base_us;
				ts_fix.locked = true;
				ts_fix.rejects = 0;
			} else if (abs((int32_t)(base_us - ts_fix.base_us)) <= TS_FIX_STEP_MAX_US) {
				ts_fix.rejects = 0;
			} else if (sub_ts_diag.run_rejects++, ++ts_fix.rejects >= TS_FIX_RELOCK_CNT) {
				sub_ts_diag.relocks++;
				LOG_WRN("SDU timing moved by %d us",
					(int32_t)(base_us - ts_fix.base_us));
				ts_fix.base_us = base_us;
				ts_fix.rejects = 0;
			}
		}
	} else {
		fix->run = 0;
	}

	if (!ts_fix.locked) {
		return false;
	}

	sub_ts_base_us = ts_fix.base_us;
	*ts_us = ts_fix.base_us + nominal_us;

	return true;
}

static void stream_recv_cb(struct bt_bap_stream *stream, const struct bt_iso_recv_info *info,
			   struct net_buf *audio_frame)
{
	int ret;
	struct audio_metadata meta;
	uint32_t ts_us = 0;
	int index = stream_index_get(stream);

	if (receive_cb == NULL) {
		LOG_ERR("The RX callback has not been set");
		return;
	}

	if (index < 0) {
		return;
	}

	if (!sdu_ts_fix(&ts_fix.stream[index], info, &ts_us)) {
		/* The stream's first SDUs, until its timing is known */
		return;
	}

	ret = le_audio_metadata_populate(&meta, stream, info, audio_frame);
	if (ret) {
		LOG_ERR("Failed to populate meta data: %d", ret);
		return;
	}

	meta.ref_ts_us = ts_us;

	receive_cb(audio_frame, &meta, index);
}

static struct bt_bap_stream_ops stream_ops = {
	.started = stream_started_cb,
	.stopped = stream_stopped_cb,
	.recv = stream_recv_cb,
};

/**
 * @brief	Parse a BIS in the context of a base subgroup.
 *
 * @param bis       Pointer to the BIS to parse.
 * @param user_data Pointer to user data (not used).
 *
 * @return true if parsing should continue, false otherwise.
 */
static bool bis_per_subgroup_parse(const struct bt_bap_base_subgroup_bis *bis, void *user_data)
{
	int ret;
	struct bt_audio_codec_cfg codec_cfg = {0};

	LOG_DBG("BIS found, index %d", bis->index);

	ret = bt_bap_base_subgroup_bis_codec_to_codec_cfg(bis, &codec_cfg);
	if (ret != 0) {
		LOG_WRN("Could not find codec configuration for BIS index %d, ret "
			"= %d",
			bis->index, ret);
		return true;
	}

	get_codec_info(&codec_cfg, &audio_codec_info[bis->index - 1]);

	LOG_DBG("Channel allocation: 0x%x for BIS index %d",
		audio_codec_info[bis->index - 1].chan_allocation, bis->index);
	enum bt_audio_location device_location_temp;

	device_location_get(&device_location_temp);

	if (!(audio_codec_info[bis->index - 1].chan_allocation & device_location_temp)) {
		LOG_DBG("BIS idx %d channel alloc. 0x%x does not match this device' location 0x%x",
			bis->index, audio_codec_info[bis->index - 1].chan_allocation,
			device_location_temp);
		return true;
	}

	if (POPCOUNT(bis_index_bitfield) >= CONFIG_BT_AUDIO_CONCURRENT_RX_STREAMS_MAX) {
		LOG_DBG("Maximum number of BISes reached, ignoring BIS index %d", bis->index);
		return true;
	}

	bis_index_bitfield |= BIT(bis->index - 1);
	LOG_DBG("BIS index %d added to bitfield 0x%08x", bis->index, bis_index_bitfield);

	return true;
}

static bool base_subgroup_cb(const struct bt_bap_base_subgroup *subgroup, void *user_data)
{
	int ret;
	int bis_num;
	struct bt_audio_codec_cfg codec_cfg = {0};
	struct bt_bap_base_codec_id codec_id;
	bool *suitable_stream_found = user_data;

	ret = bt_bap_base_subgroup_codec_to_codec_cfg(subgroup, &codec_cfg);
	if (ret) {
		LOG_WRN("Failed to convert codec to codec_cfg: %d", ret);
		return true;
	}

	ret = bt_bap_base_get_subgroup_codec_id(subgroup, &codec_id);
	if (ret && codec_id.cid != BT_HCI_CODING_FORMAT_LC3) {
		LOG_WRN("Failed to get codec ID or codec ID is not supported: %d", ret);
		return true;
	}

	ret = le_audio_bitrate_check(&codec_cfg);
	if (!ret) {
		LOG_WRN("Bitrate check failed");
		return true;
	}

	ret = le_audio_freq_check(&codec_cfg);
	if (!ret) {
		LOG_WRN("Sample rate not supported");
		return true;
	}

	bis_num = bt_bap_base_get_subgroup_bis_count(subgroup);
	LOG_DBG("Subgroup %p has %d BISes", (void *)subgroup, bis_num);
	if (bis_num > 0) {
		*suitable_stream_found = true;

		for (int i = 0; i < bis_num; i++) {
			get_codec_info(&codec_cfg, &audio_codec_info[i]);
			audio_codec_info[i].id = codec_id.id;
			audio_codec_info[i].cid = codec_id.cid;
			audio_codec_info[i].vid = codec_id.vid;
		}

		ret = bt_bap_base_subgroup_foreach_bis(subgroup, bis_per_subgroup_parse, NULL);
		if (ret < 0) {
			LOG_WRN("Could not get BIS for subgroup %p: %d", (void *)subgroup, ret);
		}

		return false;
	}

	return true;
}

static bool base_print_subgroup_per_bis_cb(const struct bt_bap_base_subgroup_bis *bis,
					   void *user_data)
{
	int ret;
	struct stream_info *info = user_data;
	enum bt_audio_location chan_allocation;

	struct bt_audio_codec_cfg codec_cfg = {
		.id = info->codec_id.id,
		.cid = info->codec_id.cid,
		.vid = info->codec_id.vid,
	};

	ret = bt_bap_base_subgroup_bis_codec_to_codec_cfg(bis, &codec_cfg);
	if (ret < 0) {
		LOG_WRN("Failed to convert codec to codec_cfg: %d", ret);
		return false;
	}

	ret = bt_audio_codec_cfg_get_chan_allocation(&codec_cfg, &chan_allocation, false);
	if (ret < 0) {
		LOG_WRN("Failed to get channel allocation: %d", ret);
		return false;
	}

	if (chan_allocation == BT_AUDIO_LOCATION_MONO_AUDIO) {
		LOG_INF("\t\t\tBIS %d: Mono", info->bis_index);
	} else {
		for (size_t i = 0; i < 32; i++) {
			uint32_t bit_val = BIT(i);

			if (chan_allocation & bit_val) {
				LOG_INF("\t\t\tBIS %d: %s", info->bis_index,
					bt_audio_location_bit_to_str(bit_val));
			}
		}
	}

	info->bis_index += 1;

	return true;
}

static bool base_print_per_subgroup_cb(const struct bt_bap_base_subgroup *subgroup, void *user_data)
{
	int ret;
	struct bt_bap_base_codec_id codec_id;
	struct bt_audio_codec_cfg codec_cfg;
	uint8_t *subgroup_index = user_data;

	LOG_INF("Subgroup: %d", *subgroup_index);

	ret = bt_bap_base_get_subgroup_codec_id(subgroup, &codec_id);
	if (ret < 0) {
		return false;
	}

	struct stream_info info = {
		.codec_id = codec_id,
		.subgroup_index = *subgroup_index,
		.bis_index = 0,
	};

	ret = bt_bap_base_subgroup_codec_to_codec_cfg(subgroup, &codec_cfg);
	if (ret != 0) {
		LOG_WRN("Failed to convert codec to codec_cfg: %d", ret);
		return false;
	}

	LOG_INF("\tCodec specific configuration:");

	if (codec_cfg.data_len == 0U) {
		LOG_INF("\t\tNone");
	} else if (codec_cfg.id == BT_HCI_CODING_FORMAT_LC3) {
		int ret;

		ret = bt_audio_codec_cfg_get_freq(&codec_cfg);
		if (ret >= 0) {
			LOG_INF("\t\tSampling rate: %u Hz",
				bt_audio_codec_cfg_freq_to_freq_hz(ret));
		} else {
			LOG_WRN("Failed to get frequency: %d", ret);
		}

		ret = bt_audio_codec_cfg_get_frame_dur(&codec_cfg);
		if (ret >= 0) {
			LOG_INF("\t\tFrame duration: %u us",
				bt_audio_codec_cfg_frame_dur_to_frame_dur_us(ret));
		} else {
			LOG_WRN("Failed to get frame duration: %d", ret);
		}

		ret = bt_audio_codec_cfg_get_octets_per_frame(&codec_cfg);
		if (ret >= 0) {
			LOG_INF("\t\tOctets per frame: %u", (uint16_t)ret);
		} else {
			LOG_WRN("Failed to get octets per frame: %d", ret);
		}

		ret = bt_bap_base_get_subgroup_bis_count(subgroup);
		if (ret >= 0) {
			LOG_INF("\t\tNumber of BISes: %u", (uint8_t)ret);
		} else {
			LOG_WRN("Failed to get number of BISes: %d", ret);
		}

		LOG_INF("\t\tLocation:");
		ret = bt_bap_base_subgroup_foreach_bis(subgroup, base_print_subgroup_per_bis_cb,
						       &info);
		if (ret < 0) {
			return false;
		}

	} else {
		LOG_INF("\t\tUnsupported codec");
	}

	LOG_INF("\tCodec specific metadata:");

	if (codec_cfg.meta_len == 0U) {
		LOG_INF("\tNone");
	} else {
		const uint8_t *data;

		ret = bt_audio_codec_cfg_meta_get_stream_context(&codec_cfg);
		if (ret >= 0) {
			/* Iterate through the context bits */
			for (size_t i = 0U; i < 16; i++) {
				uint16_t bit_val = BIT(i);

				if (ret & bit_val) {
					LOG_INF("\t\tContext: %s",
						bt_audio_context_bit_to_str(bit_val));
				}
			}
		}

		ret = bt_audio_codec_cfg_meta_get_program_info(&codec_cfg, &data);
		if (ret >= 0) {
			char program_info[PROGRAM_INFO_MAX_LEN] = {'\0'};
			int meta_len = ret;

			if (meta_len > PROGRAM_INFO_MAX_LEN) {
				meta_len = PROGRAM_INFO_MAX_LEN - 1;
				LOG_WRN("Program info length %d exceeds max, truncating. Note that "
					"this is non-spec compliant behavior: %d. Program info can "
					"be up to 255 bytes long according to the spec, but only "
					"%d bytes will be printed",
					ret, meta_len, PROGRAM_INFO_MAX_LEN - 1);
			}

			memcpy(program_info, data, meta_len);
			LOG_INF("\t\tProgram info: %s", program_info);
		}

		const uint8_t *lang;

		ret = bt_audio_codec_cfg_meta_get_lang(&codec_cfg, &lang);
		if (ret == 0) {
			LOG_INF("\t\tLanguage: %c%c%c", (char)lang[0], (char)lang[1],
				(char)lang[2]);
		}

		ret = bt_audio_codec_cfg_meta_get_parental_rating(&codec_cfg);
		if (ret >= 0) {
			LOG_INF("\t\tParental rating: %s", bt_audio_parental_rating_to_str(ret));
		}

		ret = bt_audio_codec_cfg_meta_get_audio_active_state(&codec_cfg);
		if (ret >= 0) {
			LOG_INF("\t\tAudio active state: %s",
				ret == BT_AUDIO_ACTIVE_STATE_ENABLED ? "enabled" : "disabled");
		}

		ret = bt_audio_codec_cfg_meta_get_bcast_audio_immediate_rend_flag(&codec_cfg);
		if (ret >= 0) {
			LOG_INF("\t\tImmediate rendering flag: %s",
				ret == 0 ? "enabled" : "disabled");
		}
	}

	*subgroup_index += 1;

	return true;
}

static void base_print(struct bt_bap_broadcast_sink *sink, const struct bt_bap_base *base)
{
	int ret;

	uint8_t subgroup_index = 0;

	ret = bt_bap_base_foreach_subgroup(base, base_print_per_subgroup_cb, &subgroup_index);
	if (ret < 0) {
		LOG_DBG("Invalid BASE: %d", ret);
	}
}

static void base_recv_cb(struct bt_bap_broadcast_sink *sink, const struct bt_bap_base *base,
			 size_t base_size)
{
	int ret;
	bool suitable_stream_found = false;

	if (init_routine_completed) {
		return;
	}

	sync_stream_cnt = 0;

	uint32_t subgroup_count = bt_bap_base_get_subgroup_count(base);

	LOG_DBG("Received BASE with %d subgroup(s) from broadcast sink", subgroup_count);

	ret = bt_bap_base_foreach_subgroup(base, base_subgroup_cb, &suitable_stream_found);
	if (ret != 0 && ret != -ECANCELED) {
		LOG_WRN("Failed to parse subgroups: %d", ret);
		return;
	}

	if (suitable_stream_found) {
		ret = bt_bap_base_get_pres_delay(base);
		if (ret == -EINVAL) {
			LOG_WRN("Failed to get pres_delay: %d", ret);
			/* Since all BISes in a subgroup share the same codec info,
			 * we can use index 0.
			 */
			audio_codec_info[0].pd = 0;
		} else {
			audio_codec_info[0].pd = ret;
		}
		le_audio_event_publish(LE_AUDIO_EVT_CONFIG_RECEIVED);

		if (IS_ENABLED(CONFIG_BT_AUDIO_BROADCAST_BASE_PRINT)) {
			base_print(sink, base);
		}

		LOG_DBG("Waiting for syncable");
	} else {
		LOG_DBG("Found no suitable stream");
		le_audio_event_publish(LE_AUDIO_EVT_NO_VALID_CFG);
	}
}

static void syncable_cb(struct bt_bap_broadcast_sink *sink, const struct bt_iso_biginfo *biginfo)
{
	int ret;
	static uint32_t prev_broadcast_id;

	LOG_DBG("Broadcast sink is syncable");

	if (paused) {
		LOG_DBG("Syncable received, but in paused state");
		return;
	}

	if (bis_index_bitfield == 0) {
		LOG_ERR("No bits set in bitfield");
		return;
	}

	if (biginfo->encryption == true) {
		LOG_INF("BIG is encrypted");
	} else {
		LOG_INF("BIG is not encrypted");
	}

	sdu_ts_fix_setup(biginfo);

	/* AuracastSub: the BIG's timing, which decides how frames arrive (le_audio_rx.c) */
	LOG_INF("BIG: %u BIS, ISO interval %u us, %u SDU(s) per interval every %u us, %u "
		"subevents, IRC %u, PTO %u",
		biginfo->num_bis, biginfo->iso_interval * 1250U, biginfo->burst_number,
		biginfo->sdu_interval, biginfo->sub_evt_count, biginfo->rep_count, biginfo->offset);

	/* NOTE: The string below is used by the Nordic CI system */
	LOG_INF("Syncing to broadcast stream index 0x%04x (bitfield)", bis_index_bitfield);

	if (IS_ENABLED(CONFIG_BT_AUDIO_BROADCAST_ENCRYPTED)) {
		memcpy(bis_encryption_key, CONFIG_BT_AUDIO_BROADCAST_ENCRYPTION_KEY,
		       MIN(strlen(CONFIG_BT_AUDIO_BROADCAST_ENCRYPTION_KEY),
			   ARRAY_SIZE(bis_encryption_key)));
	} else {
		/* If the biginfo shows the stream is encrypted, then wait until broadcast code is
		 * received then start to sync. If headset is out of sync but still looking for same
		 * broadcaster, then the same broadcast code can be used.
		 */
		if (!broadcast_code_received && biginfo->encryption == true) {
			if (sub_code_valid) {
				/* AuracastSub: the stored password. A wrong one ends in a MIC
				 * failure; this callback comes again with the next BIGInfo, so a
				 * corrected password is taken up by itself.
				 */
				memcpy(bis_encryption_key, sub_code, sizeof(bis_encryption_key));
			} else if (sink->broadcast_id != prev_broadcast_id) {
				LOG_WRN("Stream is encrypted, but have not received broadcast "
					"code");
				return;
			}
		}

		broadcast_code_received = false;
	}

	ret = bt_bap_broadcast_sink_sync(broadcast_sink, bis_index_bitfield, audio_streams_p,
					 bis_encryption_key);

	if (ret) {
		LOG_WRN("Unable to sync to broadcast source, ret: %d", ret);
		return;
	}

	prev_broadcast_id = sink->broadcast_id;

	init_routine_completed = true;
}

static bool is_any_active_streams(void)
{
	for (int i = 0; i < ARRAY_SIZE(audio_streams); i++) {
		if (audio_streams[i].ep != NULL &&
		    audio_streams[i].ep->state == BT_BAP_EP_STATE_STREAMING) {
			return true;
		}
	}

	return false;
}

static struct bt_bap_broadcast_sink_cb broadcast_sink_cbs = {
	.base_recv = base_recv_cb,
	.syncable = syncable_cb,
};

int broadcast_sink_uuid_populate(struct net_buf_simple *uuid_buf)
{
	if (net_buf_simple_tailroom(uuid_buf) >= (BT_UUID_SIZE_16 * 3)) {
		net_buf_simple_add_le16(uuid_buf, BT_UUID_BASS_VAL);
		net_buf_simple_add_le16(uuid_buf, BT_UUID_PACS_VAL);
	} else {
		LOG_ERR("Not enough space for UUIDS");
		return -ENOMEM;
	}

	return 0;
}

int broadcast_sink_adv_populate(struct bt_data *adv_buf, uint8_t adv_buf_vacant)
{
	int ret;
	uint32_t adv_buf_cnt = 0;

	if (IS_ENABLED(CONFIG_BT_CSIP_SET_MEMBER)) {
		ret = bt_mgmt_adv_buffer_put(adv_buf, &adv_buf_cnt, adv_buf_vacant,
					     sizeof(csip_rsi_adv_data), BT_DATA_CSIS_RSI,
					     (void *)csip_rsi_adv_data);
		if (ret) {
			return ret;
		}
	}

	/*
	 * AD format required for broadcast sink with scan delegator.
	 * Details can be found in Basic Audio Profile Section 3.9.2.
	 */
	sys_put_le16(BT_UUID_BASS_VAL, &bass_service_uuid[0]);

	ret = bt_mgmt_adv_buffer_put(adv_buf, &adv_buf_cnt, adv_buf_vacant,
				     sizeof(bass_service_uuid), BT_DATA_SVC_DATA16,
				     (void *)bass_service_uuid);
	if (ret) {
		return ret;
	}

	sys_put_le16(CONFIG_BT_DEVICE_APPEARANCE, &gap_appear_adv_data[0]);

	ret = bt_mgmt_adv_buffer_put(adv_buf, &adv_buf_cnt, adv_buf_vacant,
				     sizeof(gap_appear_adv_data), BT_DATA_GAP_APPEARANCE,
				     (void *)gap_appear_adv_data);
	if (ret) {
		return ret;
	}

	flags_adv_data = BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR;

	ret = bt_mgmt_adv_buffer_put(adv_buf, &adv_buf_cnt, adv_buf_vacant, sizeof(uint8_t),
				     BT_DATA_FLAGS, (void *)&flags_adv_data);
	if (ret) {
		return ret;
	}

	return adv_buf_cnt;
}

int le_audio_concurrent_sync_num_get(uint8_t *num_streams, enum bt_audio_location *locations)
{
	if (num_streams == NULL || locations == NULL) {
		LOG_ERR("Invalid input parameters");
		return -EINVAL;
	}

	*num_streams = sync_stream_cnt;
	*locations = 0;

	for (int i = 0; i < ARRAY_SIZE(audio_codec_info); i++) {
		if (bis_index_bitfield & BIT(i)) {
			*locations |= audio_codec_info[i].chan_allocation;
		}
	}

	return 0;
}

int broadcast_sink_config_get(uint32_t *bitrate, uint32_t *sampling_rate, uint32_t *pres_delay)
{
	if (bitrate == NULL && sampling_rate == NULL && pres_delay == NULL) {
		LOG_ERR("No valid pointers received");
		return -ENXIO;
	}

	/* Since all BISes in a subgroup share the same codec info, we can use index 0 */
	if (sampling_rate != NULL) {
		*sampling_rate = audio_codec_info[0].frequency;
	}

	if (bitrate != NULL) {
		*bitrate = audio_codec_info[0].bitrate;
	}

	if (pres_delay != NULL) {

		*pres_delay = audio_codec_info[0].pd;
	}

	return 0;
}

int broadcast_sink_pa_sync_set(struct bt_le_per_adv_sync *pa_sync, uint32_t broadcast_id)
{
	int ret;

	if (pa_sync == NULL) {
		LOG_ERR("Invalid PA sync received");
		return -EINVAL;
	}

	LOG_DBG("Trying to set PA sync with ID: %d", broadcast_id);

	if (is_any_active_streams()) {
		LOG_DBG("There are active streams, stopping them before setting new PA sync");

		ret = bt_bap_broadcast_sink_stop(broadcast_sink);
		if (ret) {
			LOG_ERR("Failed to stop broadcast sink: %d", ret);
			return ret;
		}

		broadcast_sink_cleanup();
	}

	/* If broadcast_sink was not in an active stream we still need to clean it up */
	if (broadcast_sink != NULL) {
		broadcast_sink_cleanup();
	}

	ret = bt_bap_broadcast_sink_create(pa_sync, broadcast_id, &broadcast_sink);
	if (ret) {
		LOG_WRN("Failed to create sink: %d", ret);
		return ret;
	}

	pa_sync_stored = pa_sync;

	return 0;
}

bool broadcast_sink_pa_sync_lost(struct bt_le_per_adv_sync *pa_sync)
{
	if (pa_sync != NULL && pa_sync == pa_sync_stored) {
		/* The host has freed it: nothing may delete it again */
		pa_sync_stored = NULL;
	}

	return is_any_active_streams();
}

int broadcast_sink_broadcast_code_set(uint8_t *broadcast_code)
{
	if (broadcast_code == NULL) {
		LOG_ERR("Invalid broadcast code received");
		return -EINVAL;
	}

	memcpy(bis_encryption_key, broadcast_code, BT_ISO_BROADCAST_CODE_SIZE);
	broadcast_code_received = true;

	return 0;
}

void broadcast_sink_sub_code_set(const uint8_t *code)
{
	if (code == NULL) {
		sub_code_valid = false;
		memset(sub_code, 0, sizeof(sub_code));
		return;
	}

	memcpy(sub_code, code, sizeof(sub_code));
	sub_code_valid = true;
}

int broadcast_sink_start(void)
{
	if (!paused) {
		LOG_WRN("Already playing");
		return -EALREADY;
	}

	paused = false;
	return 0;
}

int broadcast_sink_stop(void)
{
	int ret;

	if (paused) {
		LOG_WRN("Already paused");
		return -EALREADY;
	}

	if (is_any_active_streams() == false) {
		LOG_WRN("No active streams to stop");
		return -EALREADY;
	}

	paused = true;
	ret = bt_bap_broadcast_sink_stop(broadcast_sink);
	if (ret) {
		LOG_ERR("Failed to stop broadcast sink: %d", ret);
		return ret;
	}

	return 0;
}

int broadcast_sink_disable(void)
{
	int ret;

	if (is_any_active_streams()) {
		ret = bt_bap_broadcast_sink_stop(broadcast_sink);
		if (ret) {
			LOG_ERR("Failed to stop sink");
		}
	}

	if (pa_sync_stored != NULL) {
		ret = bt_le_per_adv_sync_delete(pa_sync_stored);
		if (ret) {
			LOG_ERR("Failed to delete pa_sync");
			return ret;
		}
	}

	ret = broadcast_sink_cleanup();
	if (ret) {
		LOG_ERR("Error cleaning up");
		return ret;
	}

	LOG_DBG("Broadcast sink disabled");

	return 0;
}

int broadcast_sink_enable(le_audio_receive_cb recv_cb)
{
	int ret;
	static bool initialized;
	enum bt_audio_location device_location;
	const struct bt_pacs_register_param pacs_param = {
		.snk_pac = true,
		.snk_loc = true,
	};

	if (initialized) {
		LOG_WRN("Already initialized");
		return -EALREADY;
	}

	if (recv_cb == NULL) {
		LOG_ERR("Receive callback is NULL");
		return -EINVAL;
	}

	receive_cb = recv_cb;

	device_location_get(&device_location);

	ret = bt_pacs_register(&pacs_param);
	if (ret) {
		LOG_ERR("Could not register PACS (err %d)\n", ret);
		return ret;
	}

	ret = bt_pacs_set_location(BT_AUDIO_DIR_SINK, device_location);
	if (ret) {
		LOG_ERR("Location set failed");
		return ret;
	}

	/*
	 * Set RANK. Use 1 for left, 2 for right, 1 otherwise,
	 * as rank will have to be considered depending on the application.
	 */
	if (device_location == BT_AUDIO_LOCATION_FRONT_LEFT) {
		csip_param.rank = CSIP_HL_RANK;
	} else if (device_location == BT_AUDIO_LOCATION_FRONT_RIGHT) {
		csip_param.rank = CSIP_HR_RANK;
	} else {
		csip_param.rank = CSIP_HL_RANK;
	}

	ret = bt_pacs_set_supported_contexts(BT_AUDIO_DIR_SINK, AVAILABLE_SINK_CONTEXT);
	if (ret) {
		LOG_ERR("Supported context set failed. Err: %d", ret);
		return ret;
	}

	ret = bt_pacs_set_available_contexts(BT_AUDIO_DIR_SINK, AVAILABLE_SINK_CONTEXT);
	if (ret) {
		LOG_ERR("Available context set failed. Err: %d", ret);
		return ret;
	}

	ret = bt_pacs_cap_register(BT_AUDIO_DIR_SINK, &capabilities);
	if (ret) {
		LOG_ERR("Capability register failed (ret %d)", ret);
		return ret;
	}

	if (IS_ENABLED(CONFIG_BT_AUDIO_SCAN_DELEGATOR)) {
		if (IS_ENABLED(CONFIG_BT_CSIP_SET_MEMBER_TEST_SAMPLE_DATA)) {
			LOG_WRN("CSIP test sample data is used, must be changed "
				"before production");
		} else {
			if (strcmp(CONFIG_BT_SET_IDENTITY_RESOLVING_KEY_DEFAULT,
				   CONFIG_BT_SET_IDENTITY_RESOLVING_KEY) == 0) {
				LOG_WRN("CSIP using the default SIRK, must be changed "
					"before production");
			}
			memcpy(csip_param.sirk, CONFIG_BT_SET_IDENTITY_RESOLVING_KEY,
			       BT_CSIP_SIRK_SIZE);
		}

		ret = bt_cap_acceptor_register(&csip_param, &csip);
		if (ret) {
			LOG_ERR("Failed to register CAP acceptor. Err: %d", ret);
			return ret;
		}

		ret = bt_csip_set_member_generate_rsi(csip, csip_rsi_adv_data);
		if (ret) {
			LOG_ERR("Failed to generate RSI. Err: %d", ret);
			return ret;
		}
	}

	bt_bap_broadcast_sink_register_cb(&broadcast_sink_cbs);

	for (int i = 0; i < ARRAY_SIZE(audio_streams); i++) {
		audio_streams[i].ops = &stream_ops;
		audio_streams_p[i] = &audio_streams[i];
	}

	initialized = true;

	LOG_DBG("Broadcast sink enabled");

	return 0;
}
