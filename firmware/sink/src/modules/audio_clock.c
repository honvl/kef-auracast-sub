/*
 * Copyright (c) 2025 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "audio_clock.h"

#include <errno.h>
#include <zephyr/sys/util.h>
#include <zephyr/kernel.h>

#if NRF_CLOCK_HAS_HFCLKAUDIO

int audio_clock_set(uint32_t freq_value)
{
	freq_value = CLAMP(freq_value, APLL_FREQ_MIN, APLL_FREQ_MAX);

	nrfx_clock_hfclkaudio_config_set((uint16_t)freq_value);

	return 0;
}

int audio_clock_init(void)
{
	int ret;

	ret = nrfx_clock_divider_set(NRF_CLOCK_DOMAIN_HFCLK, NRF_CLOCK_HFCLK_DIV_1);
	if (ret) {
		return ret;
	}

	ret = audio_clock_set(APLL_FREQ_CENTER);
	if (ret) {
		return ret;
	}

	NRF_CLOCK->TASKS_HFCLKAUDIOSTART = 1;

	/* Wait for ACLK to start */
	while (!NRF_CLOCK_EVENT_HFCLKAUDIOSTARTED) {
		k_sleep(K_MSEC(1));
	}

	return 0;
}

#else /* nRF54L (AuracastSub port, 2026-11-26) */

#include <zephyr/devicetree.h>
#include <zephyr/drivers/clock_control/nrf_clock_control.h>

static struct onoff_client hfclk_cli;

#if defined(CONFIG_AURACASTSUB_PWM_OUT)
/* AuracastSub rev A (2026-11-27): PWM out at a fixed rate; the "audio clock" is the resampler
 * ratio (audio_clock.h). Nothing in hardware changes, so no click is possible here.
 */
#include "audio_pwm.h"

int audio_clock_set(uint32_t freq_value)
{
	freq_value = CLAMP(freq_value, APLL_FREQ_MIN, APLL_FREQ_MAX);

	audio_pwm_ratio_set(freq_value);

	return 0;
}

#else /* I2S out */
#include <hal/nrf_i2s.h>

#define AUDIO_I2S_REG ((NRF_I2S_Type *)DT_REG_ADDR(DT_NODELABEL(i2s20)))

int audio_clock_set(uint32_t freq_value)
{
	freq_value = CLAMP(freq_value, APLL_FREQ_MIN, APLL_FREQ_MAX);

	/* NOT TESTED ON HARDWARE: whether the I2S takes a new MCKFREQ cleanly while it runs
	 * (DESIGN.md Phase 1c). If it clicks, drift compensation moves to software resampling.
	 */
	AUDIO_I2S_REG->CONFIG.MCKFREQ = freq_value << 12;

	return 0;
}
#endif /* CONFIG_AURACASTSUB_PWM_OUT */

int audio_clock_init(void)
{
	int ret;
	int res;
	struct onoff_manager *mgr = z_nrf_clock_control_get_onoff(CLOCK_CONTROL_NRF_SUBSYS_HF);

	if (mgr == NULL) {
		return -ENODEV;
	}

	/* The dongle never sleeps, so the request is never released. */
	sys_notify_init_spinwait(&hfclk_cli.notify);

	ret = onoff_request(mgr, &hfclk_cli);
	if (ret < 0) {
		return ret;
	}

	while (sys_notify_fetch_result(&hfclk_cli.notify, &res) == -EAGAIN) {
		k_sleep(K_MSEC(1));
	}

	return res;
}

#endif /* NRF_CLOCK_HAS_HFCLKAUDIO */
