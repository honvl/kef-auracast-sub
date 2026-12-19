/*
 * AuracastSub: the delay trim, set from a phone (2026-12-17).
 *
 * Since 2026-12-18 the dongle plays every frame at its minimum delay (about at the frame's
 * timestamp, audio_datapath.c), not at the broadcast's presentation delay: the sub was heard late
 * against the soundbar. How the sub then sits against the other speakers depends on the TV and
 * the soundbar, so it differs per setup. Hence one value the user can set once: the delay trim
 * in ms, added on top of the minimum (audio_datapath_pres_trim_us_set()), for a setup where the
 * minimum is too early.
 *
 * No app of our own: a GATT service with one characteristic, one byte, read and write. In nRF
 * Connect: connect to the dongle, open the service below and write e.g. 05 (5 ms later) or 28
 * (40 ms later, the LG TV's presentation delay). Values over 45 are refused. The
 * output mutes for about half a second while the timing locks to the new value.
 *
 * The value is kept in flash (settings key "subcfg/trim", the same store as the Bluetooth bonds
 * and the saved broadcast name); settings_load() in bt_mgmt_init() applies it at start-up. Without
 * a stored value CONFIG_AURACASTSUB_DELAY_TRIM_MS is used. The quick-power-ups reset
 * (sub_reset.c) deletes it.
 *
 * As built anyone nearby can write it without pairing, as with the update service (PORT.md
 * "Before shipping").
 *
 * The automatic part of the delay (2026-12-18): the reorder stage (le_audio_rx.c, "dly_auto")
 * raises it when a source's last repeats keep coming too late for the minimum, so that frames
 * go out with no audio from either channel. It is added to
 * the trim, kept in flash ("subcfg/auto", one byte, ms) for the saved broadcast and cleared when
 * that changes. It goes back to 0 by itself when it has not been needed for a while. Reading the delay characteristic gives two bytes: the trim, then the automatic
 * part. A write is still the one trim byte.
 *
 * Choosing the broadcast (2026-12-18). Android lets no ordinary app use the standard assistant
 * service (BASS; tested on a Pixel 7, PORT.md "Delay"), and many phones have no assistant of their
 * own. So two more characteristics here, again for nRF Connect:
 * - ...0003, broadcasts. Read: the named broadcasts the dongle has heard, as text, " | " between
 *   them: number, signal in dBm, name, "(password)" for an encrypted one, "(chosen)" for the saved one
 *   (bt_mgmt_scan_broadcast_list()). Write one byte: that number joins it and saves its name; 0
 *   forgets the saved broadcast, clears the list and scans again as at the first power-up. The
 *   byte may also be the digit as text ("1").
 * - ...0004, password. Write the broadcast's password as text, 4 to 16 bytes; it is kept in flash
 *   ("subcfg/code") and used for every encrypted broadcast (broadcast_sink.c). One byte 00, or
 *   nothing, deletes it. Reading gives 01 if one is stored, 00 if not, never the password. The
 *   write needs an encrypted link, so the phone pairs first.
 * For an encrypted broadcast: write the password, then its number.
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "sub_cfg.h"

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/settings/settings.h>
#include <zephyr/logging/log.h>

#include "audio_datapath.h"
#include "bt_mgmt.h"
#include "broadcast_sink.h"

LOG_MODULE_REGISTER(sub_cfg, LOG_LEVEL_INF);

#define TRIM_ROOT   "subcfg"
#define TRIM_KEY    TRIM_ROOT "/trim"
/* The same range as CONFIG_AURACASTSUB_DELAY_TRIM_MS */
#define TRIM_MIN_MS 0
#define TRIM_MAX_MS 45
#define CODE_KEY    TRIM_ROOT "/code"
#define AUTO_KEY    TRIM_ROOT "/auto"
#define AUTO_MAX_MS CONFIG_AURACASTSUB_DELAY_AUTO_MAX_MS
/* A Broadcast_Code is a string of at least 4 bytes, zero-padded to 16 */
#define CODE_MIN_LEN 4
#define CODE_LEN     BT_ISO_BROADCAST_CODE_SIZE
/* HEARD_MAX entries of bt_mgmt_scan_broadcast_list(), each at most 62 bytes */
#define LIST_MAX     384

/* 5ab70001-6c1e-4f0a-9d53-a17c5e2b90d4: AuracastSub settings; ...0002: delay trim;
 * ...0003: broadcasts; ...0004: password
 */
#define BT_UUID_SUB_CFG                                                                            \
	BT_UUID_DECLARE_128(BT_UUID_128_ENCODE(0x5ab70001, 0x6c1e, 0x4f0a, 0x9d53, 0xa17c5e2b90d4))
#define BT_UUID_SUB_CFG_TRIM                                                                       \
	BT_UUID_DECLARE_128(BT_UUID_128_ENCODE(0x5ab70002, 0x6c1e, 0x4f0a, 0x9d53, 0xa17c5e2b90d4))

#define BT_UUID_SUB_CFG_LIST                                                                       \
	BT_UUID_DECLARE_128(BT_UUID_128_ENCODE(0x5ab70003, 0x6c1e, 0x4f0a, 0x9d53, 0xa17c5e2b90d4))
#define BT_UUID_SUB_CFG_CODE                                                                       \
	BT_UUID_DECLARE_128(BT_UUID_128_ENCODE(0x5ab70004, 0x6c1e, 0x4f0a, 0x9d53, 0xa17c5e2b90d4))

static int8_t trim_ms = CONFIG_AURACASTSUB_DELAY_TRIM_MS;
static uint8_t code[CODE_LEN];
static bool code_set;

static void trim_apply(int8_t ms)
{
	trim_ms = ms;
	audio_datapath_pres_trim_us_set((int32_t)ms * 1000);
}

/* The flash write is kept out of the Bluetooth receive thread */
static void trim_save_worker(struct k_work *work)
{
	int8_t ms = trim_ms;
	int ret;

	ARG_UNUSED(work);

	ret = settings_save_one(TRIM_KEY, &ms, sizeof(ms));
	if (ret) {
		LOG_WRN("Could not store the delay trim: %d", ret);
	}
}

static K_WORK_DEFINE(trim_save_work, trim_save_worker);

/* The automatic part of the delay: in use, in flash, and on its way to flash */
static uint8_t auto_ms;
static uint8_t auto_saved_ms;
static uint8_t auto_to_save_ms;

static void auto_save_worker(struct k_work *work)
{
	uint8_t ms = auto_to_save_ms;
	int ret;

	ARG_UNUSED(work);

	if (ms == auto_saved_ms) {
		return;
	}

	if (ms > 0) {
		ret = settings_save_one(AUTO_KEY, &ms, sizeof(ms));
	} else {
		ret = settings_delete(AUTO_KEY);
	}

	if (ret) {
		LOG_WRN("Could not store the automatic delay: %d", ret);
		return;
	}

	auto_saved_ms = ms;
}

static K_WORK_DEFINE(auto_save_work, auto_save_worker);

static void auto_store(uint8_t ms)
{
	auto_to_save_ms = ms;
	(void)k_work_submit(&auto_save_work);
}

static void auto_apply(uint8_t ms)
{
	auto_ms = ms;
	audio_datapath_pres_auto_us_set((int32_t)ms * 1000);
}

uint8_t sub_cfg_delay_auto_ms_get(void)
{
	return auto_ms;
}

void sub_cfg_delay_auto_set(uint8_t ms)
{
	auto_apply(MIN(ms, AUTO_MAX_MS));
	auto_store(auto_ms);
	LOG_INF("Automatic delay now %d ms", auto_ms);
}

void sub_cfg_delay_auto_clear(void)
{
	auto_apply(0);
	auto_store(0);
}

static void code_apply(const uint8_t *new_code)
{
	if (new_code == NULL) {
		memset(code, 0, sizeof(code));
		code_set = false;
		broadcast_sink_sub_code_set(NULL);
		return;
	}

	memcpy(code, new_code, sizeof(code));
	code_set = true;
	broadcast_sink_sub_code_set(code);
}

static void code_save_worker(struct k_work *work)
{
	int ret;

	ARG_UNUSED(work);

	if (code_set) {
		ret = settings_save_one(CODE_KEY, code, sizeof(code));
	} else {
		ret = settings_delete(CODE_KEY);
	}

	if (ret) {
		LOG_WRN("Could not store the password: %d", ret);
	}
}

static K_WORK_DEFINE(code_save_work, code_save_worker);

static int sub_cfg_settings_set(const char *key, size_t len, settings_read_cb read_cb,
				void *cb_arg)
{
	const char *next;
	int8_t ms;
	ssize_t n;

	if (settings_name_steq(key, "code", &next) && next == NULL) {
		uint8_t stored[CODE_LEN];

		if (len != sizeof(stored)) {
			return -EINVAL;
		}

		n = read_cb(cb_arg, stored, sizeof(stored));
		if (n < 0) {
			return (int)n;
		}

		code_apply(stored);
		LOG_INF("Saved password for encrypted broadcasts");

		return 0;
	}

	if (settings_name_steq(key, "auto", &next) && next == NULL) {
		uint8_t stored_ms;

		if (len != sizeof(stored_ms)) {
			return -EINVAL;
		}

		n = read_cb(cb_arg, &stored_ms, sizeof(stored_ms));
		if (n < 0) {
			return (int)n;
		}

		if (stored_ms > AUTO_MAX_MS) {
			return -EINVAL;
		}

		auto_saved_ms = stored_ms;
		auto_to_save_ms = stored_ms;
		auto_apply(stored_ms);
		LOG_INF("Saved automatic delay: %d ms", stored_ms);

		return 0;
	}

	if (!settings_name_steq(key, "trim", &next) || next != NULL) {
		return -ENOENT;
	}

	if (len != sizeof(ms)) {
		return -EINVAL;
	}

	n = read_cb(cb_arg, &ms, sizeof(ms));
	if (n < 0) {
		return (int)n;
	}

	if (ms < TRIM_MIN_MS || ms > TRIM_MAX_MS) {
		return -EINVAL;
	}

	trim_apply(ms);
	LOG_INF("Saved delay trim: %d ms", ms);

	return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(auracastsub_cfg, TRIM_ROOT, NULL, sub_cfg_settings_set, NULL, NULL);

static ssize_t trim_read(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
			 uint16_t len, uint16_t offset)
{
	/* The trim, then the automatic part */
	uint8_t ms[2] = {(uint8_t)trim_ms, auto_ms};

	return bt_gatt_attr_read(conn, attr, buf, len, offset, ms, sizeof(ms));
}

static ssize_t trim_write(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
			  uint16_t len, uint16_t offset, uint8_t flags)
{
	int8_t ms;

	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	ARG_UNUSED(flags);

	if (offset != 0) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}

	if (len != sizeof(ms)) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	}

	ms = *(const int8_t *)buf;
	if (ms < TRIM_MIN_MS || ms > TRIM_MAX_MS) {
		return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
	}

	trim_apply(ms);
	(void)k_work_submit(&trim_save_work);
	LOG_INF("Delay trim written: %d ms", ms);

	return len;
}

static ssize_t list_read(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
			 uint16_t len, uint16_t offset)
{
	/* A long read comes in pieces: the text is made once, at the first */
	static char list[LIST_MAX];
	static uint16_t list_len;

	if (offset == 0) {
		list_len = bt_mgmt_scan_broadcast_list(list, sizeof(list));
	}

	return bt_gatt_attr_read(conn, attr, buf, len, offset, list, list_len);
}

static ssize_t list_write(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
			  uint16_t len, uint16_t offset, uint8_t flags)
{
	uint8_t num;

	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	ARG_UNUSED(flags);

	if (offset != 0) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}

	if (len != sizeof(num)) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	}

	num = *(const uint8_t *)buf;
	if (num >= '0' && num <= '9') {
		/* Written as text */
		num -= '0';
	}

	if (bt_mgmt_scan_broadcast_pick(num)) {
		return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
	}

	LOG_INF("Broadcast number written: %d", num);

	return len;
}

static ssize_t code_read(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
			 uint16_t len, uint16_t offset)
{
	uint8_t stored = code_set ? 1 : 0;

	return bt_gatt_attr_read(conn, attr, buf, len, offset, &stored, sizeof(stored));
}

static ssize_t code_write(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
			  uint16_t len, uint16_t offset, uint8_t flags)
{
	uint8_t new_code[CODE_LEN] = {0};

	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	ARG_UNUSED(flags);

	if (offset != 0) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}

	if (len == 0 || (len == 1 && *(const uint8_t *)buf == 0)) {
		code_apply(NULL);
		LOG_INF("Password deleted");
	} else if (len < CODE_MIN_LEN || len > CODE_LEN) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	} else {
		memcpy(new_code, buf, len);
		code_apply(new_code);
		LOG_INF("Password written");
	}

	(void)k_work_submit(&code_save_work);

	return len;
}

BT_GATT_SERVICE_DEFINE(sub_cfg_svc, BT_GATT_PRIMARY_SERVICE(BT_UUID_SUB_CFG),
		       BT_GATT_CHARACTERISTIC(BT_UUID_SUB_CFG_TRIM,
					      BT_GATT_CHRC_READ | BT_GATT_CHRC_WRITE,
					      BT_GATT_PERM_READ | BT_GATT_PERM_WRITE, trim_read,
					      trim_write, NULL),
		       BT_GATT_CUD("Added delay ms: set, automatic", BT_GATT_PERM_READ),
		       BT_GATT_CHARACTERISTIC(BT_UUID_SUB_CFG_LIST,
					      BT_GATT_CHRC_READ | BT_GATT_CHRC_WRITE,
					      BT_GATT_PERM_READ | BT_GATT_PERM_WRITE, list_read,
					      list_write, NULL),
		       BT_GATT_CUD("Broadcasts: read list, write number", BT_GATT_PERM_READ),
		       BT_GATT_CHARACTERISTIC(BT_UUID_SUB_CFG_CODE,
					      BT_GATT_CHRC_READ | BT_GATT_CHRC_WRITE,
					      BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT,
					      code_read, code_write, NULL),
		       BT_GATT_CUD("Password (text, 4-16)", BT_GATT_PERM_READ));

void sub_cfg_reset(void)
{
	int ret;

	trim_apply(CONFIG_AURACASTSUB_DELAY_TRIM_MS);

	ret = settings_delete(TRIM_KEY);
	if (ret) {
		LOG_WRN("Could not delete the stored delay trim: %d", ret);
	}

	code_apply(NULL);

	ret = settings_delete(CODE_KEY);
	if (ret) {
		LOG_WRN("Could not delete the stored password: %d", ret);
	}

	sub_cfg_delay_auto_clear();
}
