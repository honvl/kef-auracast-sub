/*
 * AuracastSub: the no-button reset (2026-11-26, DESIGN.md "Selling it": switch the sub off and on
 * three times quickly; that clears the saved broadcast and the pairings, and the dongle goes back
 * to auto-join).
 *
 * Every real power-up adds one to a counter in flash (settings key "subrst/count"). Staying up for
 * CONFIG_AURACASTSUB_RESET_WINDOW_S clears it. So three power-ups in a row, the first two shorter
 * than the window, trigger the reset on the third, which then carries on normally (auto-join).
 *
 * Only power-on and brown-out resets count. On nRF chips those leave the reset cause empty, while
 * pin, watchdog, software, debugger and lock-up resets each set their own bit. So a crash or
 * watchdog loop, or a debugger reset, never wipes the settings. The cause is read at POST_KERNEL,
 * before sub_watchdog.c logs and clears it.
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "sub_reset.h"

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/settings/settings.h>
#include <zephyr/logging/log.h>

#include "bt_mgmt.h"
#include "led.h"
#include "led_assignments.h"
#include "sub_cfg.h"

LOG_MODULE_REGISTER(sub_reset, LOG_LEVEL_INF);

#define RESET_KEY "subrst/count"

static uint8_t boot_count;
static uint32_t reset_cause;
static bool reset_cause_valid;

static int reset_cause_read(void)
{
	reset_cause_valid = (hwinfo_get_reset_cause(&reset_cause) == 0);

	return 0;
}

SYS_INIT(reset_cause_read, POST_KERNEL, 99);

static int sub_reset_set(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	const char *next;
	ssize_t n;

	if (!settings_name_steq(key, "count", &next) || next != NULL) {
		return -ENOENT;
	}

	if (len != sizeof(boot_count)) {
		return -EINVAL;
	}

	n = read_cb(cb_arg, &boot_count, sizeof(boot_count));

	return (n < 0) ? (int)n : 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(auracastsub_reset, "subrst", NULL, sub_reset_set, NULL, NULL);

static void count_store(uint8_t count)
{
	int ret = settings_save_one(RESET_KEY, &count, sizeof(count));

	if (ret) {
		LOG_WRN("Could not store the power-up count: %d", ret);
	}
}

static void window_worker(struct k_work *work)
{
	ARG_UNUSED(work);

	count_store(0);
	LOG_DBG("Up for %d s: power-up count cleared", CONFIG_AURACASTSUB_RESET_WINDOW_S);
}

static K_WORK_DELAYABLE_DEFINE(window_work, window_worker);

int sub_reset_check(void)
{
	int ret;
	uint8_t count;

	/* Power-on and brown-out leave no cause bits on nRF; anything else is not a power-up */
	if (!reset_cause_valid || (reset_cause & ~(uint32_t)(RESET_POR | RESET_BROWNOUT)) != 0) {
		LOG_INF("Not a power-up (reset cause 0x%08x): power-up count unchanged", reset_cause);
		return 0;
	}

	count = (boot_count < UINT8_MAX) ? (boot_count + 1) : boot_count;

	if (count < CONFIG_AURACASTSUB_RESET_POWER_UPS) {
		count_store(count);
		(void)k_work_schedule(&window_work, K_SECONDS(CONFIG_AURACASTSUB_RESET_WINDOW_S));
		LOG_INF("Power-up %d of %d for a reset (cleared after %d s)", count,
			CONFIG_AURACASTSUB_RESET_POWER_UPS, CONFIG_AURACASTSUB_RESET_WINDOW_S);
		return 0;
	}

	LOG_WRN("%d quick power-ups: forgetting the saved broadcast and all pairings",
		CONFIG_AURACASTSUB_RESET_POWER_UPS);

	count_store(0);
	bt_mgmt_scan_broadcast_forget();

	/* The delay trim written from a phone goes back to the firmware's own value */
	if (IS_ENABLED(CONFIG_AURACASTSUB_CFG)) {
		sub_cfg_reset();
	}

	ret = bt_mgmt_bonding_clear();
	if (ret) {
		LOG_ERR("Clearing the pairings failed: %d", ret);
		return ret;
	}

	/* Visible confirmation: the status LED blinks until a broadcast is joined and locked */
	(void)led_blink(LED_AUDIO_SYNC_STATUS);

	return 0;
}
