/*
 * Copyright (c) 2023 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "bt_mgmt_scan_for_broadcast_internal.h"

#include <zephyr/zbus/zbus.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/gap.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/audio/audio.h>
#include <zephyr/bluetooth/audio/bap.h>
#include <zephyr/sys/byteorder.h>
#include <string.h>
#include <zephyr/settings/settings.h>
#include <hci_core.h>

#include "bt_mgmt.h"
#include "macros_common.h"
#include "zbus_common.h"
#include "sub_cfg.h"
#include "streamctrl.h"

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(bt_mgmt_scan);

/* Any value above 0xFFFFFF is invalid, so one can use 0xFFFFFFFF to denote
 * an invalid broadcast ID.
 */
#define INVALID_BROADCAST_ID		  0xFFFFFFFF
#define PA_SYNC_SKIP			  2
/* Similar to retries for connections */
#define PA_SYNC_INTERVAL_TO_TIMEOUT_RATIO 20
#define BIS_SYNC_STATE_NOT_SYNCED	  0

ZBUS_CHAN_DECLARE(bt_mgmt_chan);

struct bt_le_scan_cb scan_callback;
static bool scan_cb_registered;
static bool scan_dlg_cb_registered;
static bool sync_cb_registered;
static char const *srch_name;
static uint32_t srch_brdcast_id = BRDCAST_ID_NOT_USED;
static struct bt_le_per_adv_sync *pa_sync;
static const struct bt_bap_scan_delegator_recv_state *req_recv_state;
static uint8_t bt_mgmt_broadcast_code[BT_ISO_BROADCAST_CODE_SIZE];

struct broadcast_source {
	char name[BLE_SEARCH_NAME_MAX_LEN];
	uint32_t id;
	/* AuracastSub: the Auracast announcement says the streams are encrypted */
	bool encrypted;
};

static struct broadcast_source brcast_src_info;

/* AuracastSub (2026-11-26): rejoin by name.
 * The LG TV draws a new Broadcast ID every time it restarts, while its name and address stay the
 * same (AuracastSub/logs/scan_2026-11-26_tv_restart.log). So the name of the broadcast that was
 * joined is kept, and every later scan matches on that name, never on the old ID.
 * An empty search name means "auto": take the first named broadcast heard.
 */
static char locked_name[BLE_SEARCH_NAME_MAX_LEN];
/* A scan is running (Nordic's restart check returned -EALREADY even after the scan had stopped) */
static bool scanning;
/* A PA sync is being created or is established: do not start another one */
static bool pa_sync_busy;
/* ... and established (pa_synced_cb), as opposed to still being created */
static bool pa_sync_established;

/* AuracastSub (2026-12-18): when the saved broadcast is not on the air, take one played before.
 * Otherwise a dongle whose saved broadcast is gone would need a reset. Not any other: a TV is off most
 * of the day, and a neighbour's open broadcast would then play on the sub. So the names of the
 * last KNOWN_MAX broadcasts that really played are kept (flash, "sub/known", newest first), and
 * a scan that has not heard the saved name for CONFIG_AURACASTSUB_FALLBACK_WAIT_S seconds joins
 * the first of those it hears. The saved name stays the saved one: every new search starts
 * with it alone again. A scan cannot run while a stream plays, so the dongle stays on what it
 * plays until that stops. A fallback that brings no audio in the same time (its password is not
 * the stored one) is left and not taken again for FALLBACK_SKIP_MS, or until something plays
 * or a phone picks. A phone's 00 and the three-power-ups reset clear the list.
 */
#define KNOWN_MAX	 4
#define FALLBACK_WAIT_MS (CONFIG_AURACASTSUB_FALLBACK_WAIT_S * MSEC_PER_SEC)
#define FALLBACK_SKIP_MS (5 * 60 * MSEC_PER_SEC)

static char known[KNOWN_MAX][BLE_SEARCH_NAME_MAX_LEN];
/* When the search that is running began (uptime, ms). 0: not searching */
static int64_t search_since;
/* The sync being created, or held, is to a known broadcast other than the saved one */
static bool fallback_join;
static char fallback_skip[BLE_SEARCH_NAME_MAX_LEN];
static int64_t fallback_skip_until;

static bool broadcast_name_matches(const struct broadcast_source *source)
{
	const char *want = locked_name;

	if (want[0] == '\0' && srch_name != NULL) {
		want = srch_name;
	}

	if (want[0] == '\0') {
		/* Auto: any broadcast with a name, so that it can be found again by that name */
		return source->name[0] != '\0';
	}

	return strncmp(source->name, want, BLE_SEARCH_NAME_MAX_LEN) == 0;
}

/* AuracastSub (2026-11-26): the joined name is kept in flash (settings key "sub/name", in the same
 * NVS store as the Bluetooth bonds), so after a power cycle the dongle goes straight back to the
 * same broadcast. settings_load() in bt_mgmt_init() reads it before the first scan; it takes
 * precedence over CONFIG_BT_AUDIO_BROADCAST_NAME. Written only when the name changes.
 */
#define SUB_SETTINGS_ROOT "sub"
#define SUB_SETTINGS_NAME SUB_SETTINGS_ROOT "/name"

/* The name in flash now, and the one to write next (copied in the Bluetooth callback) */
static char saved_name[BLE_SEARCH_NAME_MAX_LEN];
static char name_to_save[BLE_SEARCH_NAME_MAX_LEN];

#if defined(CONFIG_SETTINGS)
static int sub_settings_set(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	const char *next;
	ssize_t n;

	if (settings_name_steq(key, "known", &next) && next == NULL) {
		if (len != sizeof(known) || read_cb(cb_arg, known, sizeof(known)) != sizeof(known)) {
			memset(known, 0, sizeof(known));
		}

		for (uint8_t i = 0; i < KNOWN_MAX; i++) {
			known[i][sizeof(known[i]) - 1] = '\0';
		}

		return 0;
	}

	if (!settings_name_steq(key, "name", &next) || next != NULL) {
		return -ENOENT;
	}

	if (len >= sizeof(locked_name)) {
		return -EINVAL;
	}

	n = read_cb(cb_arg, locked_name, len);
	if (n < 0) {
		locked_name[0] = '\0';
		return (int)n;
	}

	locked_name[n] = '\0';
	memcpy(saved_name, locked_name, n + 1);
	LOG_INF("Saved broadcast \"%s\": will look for it", locked_name);

	return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(auracastsub, SUB_SETTINGS_ROOT, NULL, sub_settings_set, NULL, NULL);

static void name_save_worker(struct k_work *work)
{
	int ret;
	char name[BLE_SEARCH_NAME_MAX_LEN];

	ARG_UNUSED(work);

	memcpy(name, name_to_save, sizeof(name));
	name[sizeof(name) - 1] = '\0';

	if (strcmp(name, saved_name) == 0) {
		return;
	}

	/* Another broadcast, or none: the delay the dongle added for the old one goes */
	sub_cfg_delay_auto_clear();

	if (name[0] == '\0') {
		ret = settings_delete(SUB_SETTINGS_NAME);
	} else {
		ret = settings_save_one(SUB_SETTINGS_NAME, name, strlen(name));
	}

	if (ret) {
		LOG_WRN("Could not store the broadcast name: %d", ret);
		return;
	}

	memcpy(saved_name, name, sizeof(saved_name));
	LOG_INF("Stored broadcast name: \"%s\"", name);
}

K_WORK_DEFINE(name_save_work, name_save_worker);
#endif /* CONFIG_SETTINGS */

/* Flash writes run in the system work queue, not in the Bluetooth callback */
static void broadcast_name_store(const char *name)
{
#if defined(CONFIG_SETTINGS)
	strncpy(name_to_save, name, sizeof(name_to_save) - 1);
	name_to_save[sizeof(name_to_save) - 1] = '\0';
	k_work_submit(&name_save_work);
#else
	ARG_UNUSED(name);
#endif
}

#if defined(CONFIG_SETTINGS)
static char known_to_save[KNOWN_MAX][BLE_SEARCH_NAME_MAX_LEN];

static void known_save_worker(struct k_work *work)
{
	int ret;

	ARG_UNUSED(work);

	ret = settings_save_one(SUB_SETTINGS_ROOT "/known", known_to_save, sizeof(known_to_save));
	if (ret) {
		LOG_WRN("Could not store the known broadcasts: %d", ret);
	}
}

K_WORK_DEFINE(known_save_work, known_save_worker);
#endif /* CONFIG_SETTINGS */

static void known_store(void)
{
#if defined(CONFIG_SETTINGS)
	memcpy(known_to_save, known, sizeof(known_to_save));
	k_work_submit(&known_save_work);
#endif
}

static bool fallback_ok(const struct broadcast_source *source)
{
	int64_t now = k_uptime_get();
	bool is_known = false;

	if (FALLBACK_WAIT_MS == 0 || locked_name[0] == '\0' || search_since == 0 ||
	    now - search_since < FALLBACK_WAIT_MS) {
		return false;
	}

	for (uint8_t i = 0; i < KNOWN_MAX; i++) {
		if (known[i][0] != '\0' &&
		    strncmp(known[i], source->name, sizeof(known[i])) == 0) {
			is_known = true;
			break;
		}
	}

	return is_known && (now >= fallback_skip_until ||
			    strncmp(fallback_skip, source->name, sizeof(fallback_skip)) != 0);
}

static void fallback_check_worker(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!fallback_join || !pa_sync_established || stream_state_get() == STATE_STREAMING) {
		return;
	}

	LOG_WRN("\"%s\" brought no audio: leaving it", brcast_src_info.name);
	memcpy(fallback_skip, brcast_src_info.name, sizeof(fallback_skip));
	fallback_skip_until = k_uptime_get() + FALLBACK_SKIP_MS;
	bt_mgmt_scan_broadcast_rejoin();
}

static K_WORK_DELAYABLE_DEFINE(fallback_check_work, fallback_check_worker);

void bt_mgmt_scan_broadcast_playing(void)
{
	const char *name = brcast_src_info.name;
	uint8_t at = KNOWN_MAX - 1;

	(void)k_work_cancel_delayable(&fallback_check_work);
	search_since = 0;
	fallback_skip_until = 0;

	if (name[0] == '\0' || strncmp(known[0], name, sizeof(known[0])) == 0) {
		return;
	}

	/* Not the broadcast that played last: the delay the dongle added for that one goes */
	if (known[0][0] != '\0') {
		sub_cfg_delay_auto_clear();
	}

	for (uint8_t i = 1; i < KNOWN_MAX; i++) {
		if (strncmp(known[i], name, sizeof(known[i])) == 0) {
			at = i;
			break;
		}
	}

	memmove(known[1], known[0], at * sizeof(known[0]));
	strncpy(known[0], name, sizeof(known[0]) - 1);
	known[0][sizeof(known[0]) - 1] = '\0';
	known_store();
}

void bt_mgmt_scan_broadcast_forget(void)
{
	locked_name[0] = '\0';
	srch_brdcast_id = BRDCAST_ID_NOT_USED;
	broadcast_name_store("");
	memset(known, 0, sizeof(known));
	known_store();
	fallback_skip_until = 0;

	LOG_INF("Forgot the joined broadcast");
}

static void scan_restart_worker(struct k_work *work)
{
	int ret;

	ret = bt_le_scan_stop();
	if (ret && ret != -EALREADY) {
		LOG_WRN("Stop scan failed: %d", ret);
	}

	scanning = false;

	/* Delete pending PA sync before restarting scan */
	ret = bt_mgmt_pa_sync_delete(pa_sync);
	if (ret) {
		LOG_WRN("Failed to delete pending PA sync: %d", ret);
	}

	pa_sync_busy = false;

	ret = bt_mgmt_scan_start(0, 0, BT_MGMT_SCAN_TYPE_BROADCAST, NULL, BRDCAST_ID_NOT_USED);
	if (ret) {
		LOG_WRN("Failed to restart scanning for broadcast: %d", ret);
	}
}

K_WORK_DEFINE(scan_restart_work, scan_restart_worker);

static void pa_sync_timeout(struct k_timer *timer)
{
	LOG_WRN("PA sync create timed out, restarting scanning");

	k_work_submit(&scan_restart_work);
}

K_TIMER_DEFINE(pa_sync_timer, pa_sync_timeout, NULL);

static uint16_t interval_to_sync_timeout(uint16_t interval)
{
	uint32_t interval_ms;
	uint32_t timeout;

	/* Add retries and convert to unit in 10's of ms */
	interval_ms = BT_GAP_PER_ADV_INTERVAL_TO_MS(interval);
	timeout = (interval_ms * PA_SYNC_INTERVAL_TO_TIMEOUT_RATIO) / 10;

	/* Enforce restraints */
	timeout = CLAMP(timeout, BT_GAP_PER_ADV_MIN_TIMEOUT, BT_GAP_PER_ADV_MAX_TIMEOUT);

	return (uint16_t)timeout;
}

/* AuracastSub: split out of periodic_adv_sync() so the auto pick can sync to a broadcast it noted */
static void pa_sync_start(const bt_addr_le_t *addr, uint8_t sid, uint16_t interval,
			  struct broadcast_source source)
{
	int ret;
	struct bt_le_per_adv_sync_param param;

	bt_le_scan_cb_unregister(&scan_callback);
	scan_cb_registered = false;

	bt_addr_le_copy(&param.addr, addr);
	param.options = 0;
	param.sid = sid;
	param.skip = PA_SYNC_SKIP;
	param.timeout = interval_to_sync_timeout(interval);

	/* Set timeout to same value as PA sync timeout in ms */
	k_timer_start(&pa_sync_timer, K_MSEC(param.timeout * 10), K_NO_WAIT);

	ret = bt_le_per_adv_sync_create(&param, &pa_sync);
	if (ret) {
		LOG_ERR("Could not sync to PA: %d", ret);
		ret = bt_mgmt_pa_sync_delete(pa_sync);
		if (ret) {
			LOG_ERR("Could not delete PA sync: %d", ret);
		}
		return;
	}
	pa_sync_busy = true;
	brcast_src_info = source;
}

static void periodic_adv_sync(const struct bt_le_scan_recv_info *info,
			      struct broadcast_source source)
{
	pa_sync_start(info->addr, info->sid, info->interval, source);
}

/**
 * @brief	Check and parse advertising data for broadcast name and ID.
 *
 * @param[in]	data		Advertising data to check and parse.
 * @param[out]	user_data	Will contain pointer to broadcast_source struct to be populated.
 *
 * @retval	true	Continue to parse LTVs.
 * @retval	false	Stop parsing LTVs.
 */
static bool scan_check_broadcast_source(struct bt_data *data, void *user_data)
{
	struct broadcast_source *source = (struct broadcast_source *)user_data;
	struct bt_uuid_16 adv_uuid;

	if (data->type == BT_DATA_BROADCAST_NAME && data->data_len) {
		/* Ensure that broadcast name is at least one character shorter than the value of
		 * BLE_SEARCH_NAME_MAX_LEN
		 */
		if (data->data_len < BLE_SEARCH_NAME_MAX_LEN) {
			memcpy(source->name, data->data, data->data_len);
			source->name[data->data_len] = '\0';
		}

		return true;
	}

	if (data->type != BT_DATA_SVC_DATA16) {
		return true;
	}

	/* AuracastSub: Auracast (Public Broadcast) announcement, UUID 0x1856, then a features byte
	 * whose bit 0 says the streams are encrypted. Checked before the length test below, since
	 * this service data can be shorter than a Broadcast ID.
	 */
	if (data->data_len >= BT_UUID_SIZE_16 + 1 && sys_get_le16(data->data) == BT_UUID_PBA_VAL) {
		source->encrypted = (data->data[BT_UUID_SIZE_16] & BIT(0)) != 0;
		return true;
	}

	if (data->data_len < BT_UUID_SIZE_16 + BT_AUDIO_BROADCAST_ID_SIZE) {
		return true;
	}

	if (!bt_uuid_create(&adv_uuid.uuid, data->data, BT_UUID_SIZE_16)) {
		return false;
	}

	if (bt_uuid_cmp(&adv_uuid.uuid, BT_UUID_BROADCAST_AUDIO)) {
		return true;
	}

	source->id = sys_get_le24(data->data + BT_UUID_SIZE_16);

	return true;
}

/* AuracastSub (2026-11-26): auto mode joins the strongest open broadcast, not the first one heard.
 * With no saved name, no configured name and no phone request, every named, unencrypted broadcast
 * heard during AUTO_PICK_WINDOW is noted with its best RSSI. Then the strongest is joined, and its
 * name kept and saved as for any join (pa_synced_cb).
 */
#define AUTO_PICK_WINDOW_S  3
#define AUTO_PICK_WINDOW    K_SECONDS(AUTO_PICK_WINDOW_S)
#define AUTO_CANDIDATES_MAX 4

struct auto_candidate {
	bt_addr_le_t addr;
	uint8_t sid;
	uint16_t interval;
	int8_t rssi;
	struct broadcast_source source;
};

static struct auto_candidate auto_candidates[AUTO_CANDIDATES_MAX];
static uint8_t auto_num;
static bool auto_window_open;
static struct k_spinlock auto_lock;

/* AuracastSub (2026-12-18): the broadcasts heard, for a phone to pick from.
 * Android lets no ordinary app use the standard assistant service (BASS), and many phones have no
 * assistant of their own, so the dongle's own service (sub_cfg.c) offers this list and takes a
 * number. Every named broadcast a scan hears is noted, encrypted ones too, in the order heard, so
 * a number read from the list still means the same broadcast when it is written back. At the
 * first power-up (no saved name) the scan listens for AUTO_PICK_WINDOW before it joins, so the
 * list is complete then; a later scan stops as soon as it hears the saved name. A full list takes
 * no more. Number 0 clears it and scans afresh.
 */
#define HEARD_MAX 6

struct heard_broadcast {
	char name[BLE_SEARCH_NAME_MAX_LEN];
	int8_t rssi;
	bool encrypted;
};

static struct heard_broadcast heard[HEARD_MAX];
static uint8_t heard_num;

static void heard_note(int8_t rssi, const struct broadcast_source *source)
{
	struct heard_broadcast *h = NULL;
	k_spinlock_key_t key = k_spin_lock(&auto_lock);

	for (uint8_t i = 0; i < heard_num; i++) {
		if (strncmp(heard[i].name, source->name, sizeof(heard[i].name)) == 0) {
			h = &heard[i];
			break;
		}
	}

	if (h == NULL && heard_num < HEARD_MAX) {
		h = &heard[heard_num++];
		memcpy(h->name, source->name, sizeof(h->name));
	}

	if (h != NULL) {
		h->rssi = rssi;
		h->encrypted = source->encrypted;
	}

	k_spin_unlock(&auto_lock, key);
}

size_t bt_mgmt_scan_broadcast_list(char *buf, size_t size)
{
	/* Only the Bluetooth receive thread reads the list (a GATT read) */
	static struct heard_broadcast snap[HEARD_MAX];
	uint8_t num;
	size_t len = 0;
	k_spinlock_key_t key = k_spin_lock(&auto_lock);

	num = heard_num;
	memcpy(snap, heard, sizeof(snap));
	k_spin_unlock(&auto_lock, key);

	if (num == 0) {
		static const char none[] = "none heard yet";

		len = MIN(size, sizeof(none) - 1);
		memcpy(buf, none, len);
		return len;
	}

	for (uint8_t i = 0; i < num; i++) {
		int n = snprintk(buf + len, size - len, "%s%u %d %s%s%s", i ? " | " : "", i + 1,
				 snap[i].rssi, snap[i].name,
				 snap[i].encrypted ? " (password)" : "",
				 strncmp(snap[i].name, locked_name, sizeof(locked_name)) == 0
					 ? " (chosen)"
					 : "");

		if (n < 0 || (size_t)n >= size - len) {
			break;
		}

		len += n;
	}

	/* nRF Connect shows a value as text only if every byte is printable ASCII (seen with a
	 * line feed between the entries: hex only). A name is UTF-8; it is joined by its stored
	 * bytes, so only the text shown changes here.
	 */
	for (size_t i = 0; i < len; i++) {
		if (buf[i] < ' ' || buf[i] > '~') {
			buf[i] = '?';
		}
	}

	return len;
}

static bool auto_mode(void)
{
	return locked_name[0] == '\0' && (srch_name == NULL || srch_name[0] == '\0') &&
	       srch_brdcast_id == BRDCAST_ID_NOT_USED;
}

static void auto_pick_worker(struct k_work *work)
{
	struct auto_candidate best = {0};
	bool found = false;
	uint8_t heard;
	k_spinlock_key_t key = k_spin_lock(&auto_lock);

	ARG_UNUSED(work);

	heard = auto_num;
	for (uint8_t i = 0; i < auto_num; i++) {
		if (!found || auto_candidates[i].rssi > best.rssi) {
			best = auto_candidates[i];
			found = true;
		}
	}

	auto_num = 0;
	auto_window_open = false;
	k_spin_unlock(&auto_lock, key);

	if (!found) {
		return;
	}

	/* Something else may have happened in the meantime: a phone's request, a forget, a stop */
	if (pa_sync_busy || !scanning || !auto_mode()) {
		LOG_DBG("Auto pick dropped");
		return;
	}

	LOG_INF("Auto: %d broadcast(s) heard, joining the strongest: \"%s\" (%d dBm)", heard,
		best.source.name, best.rssi);
	fallback_join = false;
	pa_sync_start(&best.addr, best.sid, best.interval, best.source);
}

static K_WORK_DELAYABLE_DEFINE(auto_pick_work, auto_pick_worker);

static void auto_candidate_note(const struct bt_le_scan_recv_info *info,
				const struct broadcast_source *source)
{
	struct auto_candidate *c = NULL;
	bool start_window;
	k_spinlock_key_t key = k_spin_lock(&auto_lock);

	for (uint8_t i = 0; i < auto_num; i++) {
		if (auto_candidates[i].sid == info->sid &&
		    bt_addr_le_eq(&auto_candidates[i].addr, info->addr)) {
			c = &auto_candidates[i];
			break;
		}
	}

	if (c != NULL) {
		/* Seen before: keep its best RSSI */
		if (info->rssi > c->rssi) {
			c->rssi = info->rssi;
			c->interval = info->interval;
			c->source = *source;
		}
	} else {
		if (auto_num < AUTO_CANDIDATES_MAX) {
			c = &auto_candidates[auto_num++];
		} else {
			/* List full: replace the weakest if this one is stronger */
			struct auto_candidate *weakest = &auto_candidates[0];

			for (uint8_t i = 1; i < auto_num; i++) {
				if (auto_candidates[i].rssi < weakest->rssi) {
					weakest = &auto_candidates[i];
				}
			}

			if (info->rssi > weakest->rssi) {
				c = weakest;
			}
		}

		if (c != NULL) {
			bt_addr_le_copy(&c->addr, info->addr);
			c->sid = info->sid;
			c->interval = info->interval;
			c->rssi = info->rssi;
			c->source = *source;
		}
	}

	start_window = !auto_window_open;
	auto_window_open = true;
	k_spin_unlock(&auto_lock, key);

	if (start_window) {
		LOG_INF("Auto: listening %d s for the strongest open broadcast", AUTO_PICK_WINDOW_S);
		(void)k_work_schedule(&auto_pick_work, AUTO_PICK_WINDOW);
	}
}

/**
 * @brief	Callback handler for scan receive when scanning for broadcasters.
 *
 * @param[in]	info	Advertiser packet and scan response information.
 * @param[in]	ad	Received advertising data.
 */
static void scan_recv_cb(const struct bt_le_scan_recv_info *info, struct net_buf_simple *ad)
{
	struct broadcast_source source = {.id = INVALID_BROADCAST_ID};
	static bool id_change_printed;
	bool fallback = false;

	/* We are only interested in non-connectable periodic advertisers */
	if ((info->adv_props & BT_GAP_ADV_PROP_CONNECTABLE) || info->interval == 0) {
		return;
	}

	/* AuracastSub: one PA sync at a time */
	if (pa_sync_busy) {
		return;
	}

	bt_data_parse(ad, scan_check_broadcast_source, (void *)&source);

	if (source.id == INVALID_BROADCAST_ID) {
		return;
	}

	/* AuracastSub: the list a phone picks from */
	if (source.name[0] != '\0') {
		heard_note(info->rssi, &source);
	}

	if (srch_brdcast_id < BRDCAST_ID_NOT_USED) {
		/* Valid srch_brdcast_id supplied */
		if (source.id != srch_brdcast_id) {
			/* Broadcaster does not match src_brdcast_id */
			if (!id_change_printed &&
			    strncmp(source.name, srch_name, BLE_SEARCH_NAME_MAX_LEN) == 0) {
				LOG_INF("%s found with ID: 0x%06x\r\n"
					"Looking for ID: 0x%06x. Broadcaster may have changed ID",
					source.name, source.id, srch_brdcast_id);
				id_change_printed = true;
			}
			return;
		}

	} else if (auto_mode()) {
		/* AuracastSub: note it; auto_pick_worker joins the strongest after the window. An
		 * encrypted broadcast needs a code the dongle doesn't have, so auto mode skips it.
		 */
		if (source.name[0] != '\0' && !source.encrypted) {
			auto_candidate_note(info, &source);
		}

		return;
	} else if (!broadcast_name_matches(&source)) {
		/* AuracastSub: broadcaster does not match the joined or searched name. Taken all
		 * the same if it played before and the saved one is not on the air ("known").
		 */
		if (!fallback_ok(&source)) {
			return;
		}

		LOG_INF("\"%s\" not heard: taking \"%s\"", locked_name, source.name);
		fallback = true;
	}

	LOG_DBG("Broadcast source %s found, id: 0x%06x", source.name, source.id);
	id_change_printed = false;
	fallback_join = fallback;
	periodic_adv_sync(info, source);
}

static void pa_synced_cb(struct bt_le_per_adv_sync *sync,
			 struct bt_le_per_adv_sync_synced_info *info)
{
	int ret;
	struct bt_mgmt_msg msg;

	char addr_str[BT_ADDR_LE_STR_LEN];
	(void)bt_addr_le_to_str(&sync->addr, addr_str, BT_ADDR_LE_STR_LEN);
	LOG_INF("PA synced to name: %s, id: 0x%06x, addr: %s", brcast_src_info.name,
		brcast_src_info.id, addr_str);

	k_timer_stop(&pa_sync_timer);

	ret = bt_le_scan_stop();
	if (ret && ret != -EALREADY) {
		LOG_WRN("Stop scan failed: %d", ret);
	}

	scanning = false;
	pa_sync_busy = true;
	pa_sync_established = true;
	/* Also a sync a phone handed over (PAST), which this module did not create */
	pa_sync = sync;

	/* AuracastSub: from now on, find this broadcast again by its name. Not one taken in
	 * the saved one's absence: that one must play soon, or it is left again.
	 */
	if (fallback_join) {
		(void)k_work_schedule(&fallback_check_work, K_MSEC(FALLBACK_WAIT_MS));
	} else if (brcast_src_info.name[0] != '\0' &&
		   strncmp(locked_name, brcast_src_info.name, BLE_SEARCH_NAME_MAX_LEN) != 0) {
		strncpy(locked_name, brcast_src_info.name, sizeof(locked_name) - 1);
		locked_name[sizeof(locked_name) - 1] = '\0';
		LOG_INF("Joined \"%s\": rejoins will look for this name", locked_name);
		broadcast_name_store(locked_name);
	}

	/* An assistant's request for one Broadcast ID is used once; rejoins go by name */
	srch_brdcast_id = BRDCAST_ID_NOT_USED;

	msg.event = BT_MGMT_PA_SYNCED;
	msg.pa_sync = sync;
	msg.broadcast_id = brcast_src_info.id;

	ret = zbus_chan_pub(&bt_mgmt_chan, &msg, K_NO_WAIT);
	ERR_CHK(ret);
}

static void pa_sync_terminated_cb(struct bt_le_per_adv_sync *sync,
				  const struct bt_le_per_adv_sync_term_info *info)
{
	int ret;
	struct bt_mgmt_msg msg;

	LOG_DBG("Periodic advertising sync lost");

	/* AuracastSub: only the current sync clears the flags. After a phone's handover, the
	 * old sync's termination can arrive when the new one is already up.
	 */
	if (sync == pa_sync) {
		pa_sync_busy = false;
		pa_sync_established = false;
	}

	msg.event = BT_MGMT_PA_SYNC_LOST;
	msg.pa_sync = sync;
	msg.pa_sync_term_reason = info->reason;

	ret = zbus_chan_pub(&bt_mgmt_chan, &msg, K_NO_WAIT);
	ERR_CHK(ret);
}

bool bt_mgmt_scan_broadcast_busy(void)
{
	return scanning || pa_sync_busy;
}

void bt_mgmt_scan_broadcast_rejoin(void)
{
	int ret;
	struct bt_mgmt_msg msg = {.event = BT_MGMT_SUB_REJOIN};

	/* A new search: the saved broadcast alone first */
	search_since = 0;

	/* A sync still being created is not main.c's to delete (as in pa_sync_req_cb) */
	if (pa_sync_busy && !pa_sync_established) {
		k_timer_stop(&pa_sync_timer);

		ret = bt_mgmt_pa_sync_delete(pa_sync);
		if (ret) {
			LOG_WRN("Failed to delete pending PA sync: %d", ret);
		}

		pa_sync_busy = false;
	}

	/* main.c leaves the current broadcast and scans for the name (or, with none, auto) */
	ret = zbus_chan_pub(&bt_mgmt_chan, &msg, K_NO_WAIT);
	ERR_CHK(ret);
}

int bt_mgmt_scan_broadcast_pick(uint8_t num)
{
	k_spinlock_key_t key;

	fallback_skip_until = 0;

	if (num == 0) {
		bt_mgmt_scan_broadcast_forget();

		key = k_spin_lock(&auto_lock);
		heard_num = 0;
		k_spin_unlock(&auto_lock, key);
	} else {
		char name[BLE_SEARCH_NAME_MAX_LEN];

		key = k_spin_lock(&auto_lock);
		if (num > heard_num) {
			k_spin_unlock(&auto_lock, key);
			return -ENOENT;
		}

		memcpy(name, heard[num - 1].name, sizeof(name));
		k_spin_unlock(&auto_lock, key);

		if (pa_sync_established &&
		    strncmp(name, locked_name, sizeof(locked_name)) == 0) {
			/* Already on it */
			return 0;
		}

		memcpy(locked_name, name, sizeof(locked_name));
		srch_brdcast_id = BRDCAST_ID_NOT_USED;
		broadcast_name_store(locked_name);
		LOG_INF("Picked \"%s\"", locked_name);
	}

	bt_mgmt_scan_broadcast_rejoin();

	return 0;
}

static struct bt_le_per_adv_sync_cb sync_callbacks = {
	.synced = pa_synced_cb,
	.term = pa_sync_terminated_cb,
};

static void pa_timer_handler(struct k_work *work)
{
	int ret;

	if (req_recv_state != NULL) {
		enum bt_bap_pa_state pa_state;

		if (req_recv_state->pa_sync_state == BT_BAP_PA_STATE_INFO_REQ) {
			pa_state = BT_BAP_PA_STATE_NO_PAST;
		} else {
			pa_state = BT_BAP_PA_STATE_FAILED;
		}

		ret = bt_bap_scan_delegator_set_pa_state(req_recv_state->src_id, pa_state);
		if (ret) {
			LOG_ERR("set PA state to %d failed, err = %d", pa_state, ret);
		}
	}
}

static K_WORK_DELAYABLE_DEFINE(pa_timer, pa_timer_handler);

/**
 * @brief	Subscribe to periodic advertising sync transfer (PAST).
 *
 * @param[in]	conn		Pointer to the connection object.
 * @param[in]	pa_interval	Periodic advertising interval.
 * @return	0 if success, error otherwise.
 */
static int pa_sync_past(struct bt_conn *conn, uint16_t pa_interval)
{
	int ret;
	struct bt_le_per_adv_sync_transfer_param param = {0};

	param.skip = PA_SYNC_SKIP;
	param.timeout = interval_to_sync_timeout(pa_interval);

	ret = bt_le_per_adv_sync_transfer_subscribe(conn, &param);
	if (ret) {
		LOG_WRN("Could not do PAST subscribe: %d", ret);
		return ret;
	}

	LOG_DBG("Syncing with PAST: %d", ret);

	/* param.timeout is scaled in 10ms, so we need to *10 when we put it into K_MSEC() */
	(void)k_work_reschedule(&pa_timer, K_MSEC(param.timeout * 10));

	return 0;
}

static int pa_sync_req_cb(struct bt_conn *conn,
			  const struct bt_bap_scan_delegator_recv_state *recv_state,
			  bool past_avail, uint16_t pa_interval)
{
	int ret;

	req_recv_state = recv_state;

	if (recv_state->pa_sync_state == BT_BAP_PA_STATE_SYNCED ||
	    recv_state->pa_sync_state == BT_BAP_PA_STATE_INFO_REQ) {
		LOG_DBG("Already syncing");
		/* TODO: Terminate existing sync and then sync to new?*/
		return -EALREADY;
	}

	LOG_INF("broadcast ID received = %X", recv_state->broadcast_id);
	brcast_src_info.id = recv_state->broadcast_id;
	fallback_join = false;

	/* AuracastSub: the dongle may be on a broadcast it joined by itself, or be creating that
	 * sync. A phone's request wins: drop ours first, or the request would be ignored while
	 * pa_sync_busy is set.
	 */
	if (pa_sync_busy) {
		if (pa_sync_established) {
			struct bt_mgmt_msg msg = {.event = BT_MGMT_BROADCAST_SINK_DISABLE};

			/* main.c stops the sink and deletes its PA sync (local termination, so no
			 * rejoin); pa_sync_terminated_cb then clears pa_sync_busy.
			 */
			LOG_INF("Assistant request: leaving the auto-joined broadcast");
			ret = zbus_chan_pub(&bt_mgmt_chan, &msg, K_NO_WAIT);
			ERR_CHK(ret);
		} else {
			k_timer_stop(&pa_sync_timer);

			ret = bt_mgmt_pa_sync_delete(pa_sync);
			if (ret) {
				LOG_WRN("Failed to delete pending PA sync: %d", ret);
			}

			pa_sync_busy = false;
		}
	}

	if (IS_ENABLED(CONFIG_BT_PER_ADV_SYNC_TRANSFER_RECEIVER) && past_avail) {
		ret = pa_sync_past(conn, pa_interval);
		if (ret) {
			LOG_ERR("Subscribe to PA sync PAST failed, ret = %d", ret);
			return ret;
		}

		ret = bt_bap_scan_delegator_set_pa_state(req_recv_state->src_id,
							 BT_BAP_PA_STATE_INFO_REQ);
		if (ret) {
			LOG_ERR("Set PA state to INFO_REQ failed, err = %d", ret);
			return ret;
		}

	} else if (brcast_src_info.id != INVALID_BROADCAST_ID) {
		ret = bt_mgmt_scan_start(0, 0, BT_MGMT_SCAN_TYPE_BROADCAST, NULL,
					 brcast_src_info.id);
		return ret;
	}

	return 0;
}

static int pa_sync_term_req_cb(struct bt_conn *conn,
			       const struct bt_bap_scan_delegator_recv_state *recv_state)
{
	int ret;
	struct bt_mgmt_msg msg;

	msg.event = BT_MGMT_BROADCAST_SINK_DISABLE;
	ret = zbus_chan_pub(&bt_mgmt_chan, &msg, K_NO_WAIT);
	ERR_CHK(ret);

	return 0;
}

static void broadcast_code_cb(struct bt_conn *conn,
			      const struct bt_bap_scan_delegator_recv_state *recv_state,
			      const uint8_t broadcast_code[BT_ISO_BROADCAST_CODE_SIZE])
{
	int ret;
	struct bt_mgmt_msg msg;

	LOG_DBG("Broadcast code received for %p", (void *)recv_state);
	memcpy(bt_mgmt_broadcast_code, broadcast_code, BT_ISO_BROADCAST_CODE_SIZE);

	msg.event = BT_MGMT_BROADCAST_CODE_RECEIVED;
	ret = zbus_chan_pub(&bt_mgmt_chan, &msg, K_NO_WAIT);
	ERR_CHK(ret);
}

static int bis_sync_req_cb(struct bt_conn *conn,
			   const struct bt_bap_scan_delegator_recv_state *recv_state,
			   const uint32_t bis_sync_req[CONFIG_BT_BAP_BASS_MAX_SUBGROUPS])
{
	int ret;
	struct bt_mgmt_msg msg;

	/* Only support one subgroup for now */
	LOG_DBG("BIS sync request received for %p: 0x%08x", (void *)recv_state, bis_sync_req[0]);
	if (bis_sync_req[0] == BIS_SYNC_STATE_NOT_SYNCED) {
		msg.event = BT_MGMT_BROADCAST_SINK_DISABLE;
		ret = zbus_chan_pub(&bt_mgmt_chan, &msg, K_NO_WAIT);
		ERR_CHK(ret);
	}

	return 0;
}

static struct bt_bap_scan_delegator_cb scan_delegator_cbs = {
	.pa_sync_req = pa_sync_req_cb,
	.pa_sync_term_req = pa_sync_term_req_cb,
	.broadcast_code = broadcast_code_cb,
	.bis_sync_req = bis_sync_req_cb,
};

void bt_mgmt_broadcast_code_ptr_get(uint8_t **broadcast_code_ptr)
{
	if (broadcast_code_ptr == NULL) {
		LOG_ERR("Null pointer given");
		return;
	}

	*broadcast_code_ptr = bt_mgmt_broadcast_code;
}

void bt_mgmt_scan_delegator_init(void)
{
	if (!scan_dlg_cb_registered) {
		bt_bap_scan_delegator_register(&scan_delegator_cbs);
		scan_dlg_cb_registered = true;
	}

	if (!sync_cb_registered) {
		bt_le_per_adv_sync_cb_register(&sync_callbacks);
		sync_cb_registered = true;
	}
}

int bt_mgmt_scan_for_broadcast_start(struct bt_le_scan_param *scan_param, char const *const name,
				     uint32_t brdcast_id)
{
	int ret;

	if (!sync_cb_registered) {
		bt_le_per_adv_sync_cb_register(&sync_callbacks);
		sync_cb_registered = true;
	}

	if (!scan_cb_registered) {
		scan_callback.recv = scan_recv_cb;
		bt_le_scan_cb_register(&scan_callback);
		scan_cb_registered = true;
	} else if (scanning && name == srch_name && brdcast_id == BRDCAST_ID_NOT_USED) {
		/* AuracastSub: only "already" if a scan really is running */
		return -EALREADY;
	}

	/* Might already be scanning, stop current scan to update param in case it has
	 * changed.
	 */
	ret = bt_le_scan_stop();
	if (ret && ret != -EALREADY) {
		LOG_ERR("Failed to stop scan: %d", ret);
		return ret;
	}

	scanning = false;

	srch_name = name;
	if (brdcast_id != BRDCAST_ID_NOT_USED) {
		srch_brdcast_id = brdcast_id;
	}

	ret = bt_le_scan_start(scan_param, NULL);
	if (ret) {
		return ret;
	}

	scanning = true;
	if (search_since == 0) {
		search_since = k_uptime_get();
	}

	return 0;
}
