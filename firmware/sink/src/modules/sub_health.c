/*
 * AuracastSub: the dongle looks after itself (2026-12-18): everything recovers by itself in
 * steady state, so nobody has to power cycle it or use the phone settings.
 *
 * What already recovers elsewhere: a lost broadcast is scanned for again, by its saved name,
 * for as long as it takes (main.c "rejoin"); the delay is set again when it is off
 * (audio_datapath.c "sub_relock_diag"); the automatic delay goes back down (le_audio_rx.c
 * "dly_auto"); a hung CPU is reset by the watchdog (sub_watchdog.c).
 *
 * This is the net under those. Every HEALTH_PERIOD_S seconds:
 * - No stream, no scan, no periodic sync in the making or held, HEALTH_IDLE_TICKS times in a
 *   row: nothing is on its way to a broadcast. Scan again.
 * - A stream that passes no frame on for HEALTH_STALL_TICKS checks: leave it and scan again.
 * - A stream whose output ran dry in each of HEALTH_STARVE_TICKS checks in a row while under a
 *   tenth of its packets were lost: the fault is in the dongle, not on the air (seen once, with
 *   the advertising stuck after a phone disconnected: reception and decoding suffered until a
 *   restart). Restart the chip, as the power cycle would. A software reset is not a power-up
 *   for the three-power-ups reset (sub_reset.c), and the settings stay.
 * A broadcast that is not on the air, or one with a wrong password, is none of these: the dongle
 * keeps looking, silently. In its place it takes only a broadcast that played before
 * (bt_mgmt_scan_for_broadcast.c "known"), never any other (that could be a neighbour's).
 *
 * sub_health_kept counts what was done; it is in RAM that a restart does not clear.
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/logging/log.h>

#include "streamctrl.h"
#include "audio_datapath.h"
#include "le_audio_rx.h"
#include "bt_mgmt.h"

LOG_MODULE_REGISTER(sub_health, LOG_LEVEL_INF);

#define HEALTH_PERIOD_S	    10
#define HEALTH_IDLE_TICKS   2
#define HEALTH_STALL_TICKS  2
#define HEALTH_STARVE_TICKS 6
#define HEALTH_MAGIC	    0x53554248

/* Not static and volatile: for the debugger */
__noinit volatile struct {
	uint32_t magic;
	uint32_t restarts; /* Restarts of the chip by this module */
	uint32_t rejoins;  /* Leave-and-scan-again by this module */
} sub_health_kept;

volatile struct {
	uint8_t idle;
	uint8_t stall;
	uint8_t starve;
} sub_health_diag;

static void health_worker(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(health_work, health_worker);

static void health_rejoin(const char *why)
{
	LOG_WRN("%s: scanning again", why);
	sub_health_kept.rejoins++;
	bt_mgmt_scan_broadcast_rejoin();
}

static void health_worker(struct k_work *work)
{
	static uint32_t last_frames;
	static uint32_t last_sdus;
	static uint32_t last_lost;
	static uint32_t last_underruns;
	uint32_t frames;
	uint32_t sdus;
	uint32_t lost;
	uint32_t underruns = audio_datapath_sub_underruns_get();

	ARG_UNUSED(work);

	le_audio_rx_sub_stats_get(&frames, &sdus, &lost);

	if (stream_state_get() != STATE_STREAMING) {
		sub_health_diag.stall = 0;
		sub_health_diag.starve = 0;

		if (bt_mgmt_scan_broadcast_busy()) {
			sub_health_diag.idle = 0;
		} else if (++sub_health_diag.idle >= HEALTH_IDLE_TICKS) {
			sub_health_diag.idle = 0;
			health_rejoin("Nothing under way");
		}
	} else {
		uint32_t new_sdus = sdus - last_sdus;
		uint32_t new_lost = lost - last_lost;

		sub_health_diag.idle = 0;

		if (frames != last_frames) {
			sub_health_diag.stall = 0;
		} else if (++sub_health_diag.stall >= HEALTH_STALL_TICKS) {
			sub_health_diag.stall = 0;
			health_rejoin("Stream without frames");
		}

		if (underruns > last_underruns && new_sdus > 0 && new_lost * 10 < new_sdus) {
			if (++sub_health_diag.starve >= HEALTH_STARVE_TICKS) {
				LOG_ERR("Output starved while the packets arrive: restarting");
				sub_health_kept.restarts++;
				sys_reboot(SYS_REBOOT_COLD);
			}
		} else {
			sub_health_diag.starve = 0;
		}
	}

	last_frames = frames;
	last_sdus = sdus;
	last_lost = lost;
	last_underruns = underruns;

	(void)k_work_schedule(&health_work, K_SECONDS(HEALTH_PERIOD_S));
}

static int sub_health_init(void)
{
	if (sub_health_kept.magic != HEALTH_MAGIC) {
		sub_health_kept.magic = HEALTH_MAGIC;
		sub_health_kept.restarts = 0;
		sub_health_kept.rejoins = 0;
	}

	(void)k_work_schedule(&health_work, K_SECONDS(3 * HEALTH_PERIOD_S));

	return 0;
}

SYS_INIT(sub_health_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
