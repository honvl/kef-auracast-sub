/*
 * AuracastSub: hardware watchdog (2026-11-26, DESIGN.md decision 4 "Watchdog on").
 *
 * A thread at the lowest application priority feeds `watchdog0` (wdt31 on the nRF54L) every
 * CONFIG_AURACASTSUB_WATCHDOG_FEED_MS. If it cannot run for CONFIG_AURACASTSUB_WATCHDOG_TIMEOUT_MS,
 * because higher-priority work hogs the CPU or the system has hung (also the debug build's
 * error loop with interrupts locked), the chip resets and starts again: the dongle never stays
 * stuck. Timeslicing (CONFIG_TIMESLICING, 20 ms) keeps same-priority threads such as the logger
 * from starving it. The watchdog pauses while a debugger halts the CPU.
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(sub_watchdog, LOG_LEVEL_INF);

#define WDT_NODE DT_ALIAS(watchdog0)

#if !DT_NODE_HAS_STATUS_OKAY(WDT_NODE)
#error "AuracastSub watchdog: enable the watchdog0 node (wdt31) in the board overlay"
#endif

static const struct device *const wdt = DEVICE_DT_GET(WDT_NODE);

static void reset_cause_log(void)
{
	uint32_t cause;

	if (hwinfo_get_reset_cause(&cause) != 0) {
		return;
	}

	if (cause & RESET_WATCHDOG) {
		LOG_WRN("Started after a WATCHDOG reset (cause 0x%08x)", cause);
	} else {
		LOG_INF("Reset cause 0x%08x", cause);
	}

	(void)hwinfo_clear_reset_cause();
}

static void sub_watchdog_thread(void *p1, void *p2, void *p3)
{
	int ret;
	int channel;
	const struct wdt_timeout_cfg cfg = {
		.window = {.min = 0, .max = CONFIG_AURACASTSUB_WATCHDOG_TIMEOUT_MS},
		.callback = NULL,
		.flags = WDT_FLAG_RESET_SOC,
	};

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	reset_cause_log();

	if (!device_is_ready(wdt)) {
		LOG_ERR("Watchdog not ready");
		return;
	}

	channel = wdt_install_timeout(wdt, &cfg);
	if (channel < 0) {
		LOG_ERR("Watchdog timeout install failed: %d", channel);
		return;
	}

	ret = wdt_setup(wdt, WDT_OPT_PAUSE_HALTED_BY_DBG);
	if (ret) {
		LOG_ERR("Watchdog setup failed: %d", ret);
		return;
	}

	LOG_INF("Watchdog on: %d ms timeout, fed every %d ms", CONFIG_AURACASTSUB_WATCHDOG_TIMEOUT_MS,
		CONFIG_AURACASTSUB_WATCHDOG_FEED_MS);

	while (1) {
		(void)wdt_feed(wdt, channel);
		k_msleep(CONFIG_AURACASTSUB_WATCHDOG_FEED_MS);
	}
}

K_THREAD_DEFINE(sub_watchdog_tid, 1024, sub_watchdog_thread, NULL, NULL, NULL,
		K_LOWEST_APPLICATION_THREAD_PRIO, 0, 0);
