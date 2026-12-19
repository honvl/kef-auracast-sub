/*
 * Copyright (c) 2025 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

/** @file
 * @defgroup audio_clock Audio Clock
 * @{
 * @brief Audio clock management for nRF Audio application.
 *
 * On the nRF5340 the audio clock is the audio PLL (HFCLKAUDIO), and drift compensation trims it.
 *
 * AuracastSub port (2026-11-26): the nRF54L has no audio PLL. Its I2S master clock (MCK) comes
 * from the 32 MHz peripheral clock through a fractional divider, CONFIG.MCKFREQ = 4096 * F, with
 *   F = floor(f_MCK * 2^20 / (32 MHz + f_MCK / 2))
 * (the formula nrfx_i2s_prescalers_calc uses). Drift compensation nudges F instead of the PLL.
 * The "APLL_FREQ_*" names are kept so audio_datapath.c is unchanged apart from the gain macro.
 *
 * AuracastSub rev A (2026-11-27, CONFIG_AURACASTSUB_PWM_OUT): the audio leaves as PWM at a fixed
 * rate from the 32 MHz crystal, so there is no audio clock to trim. The "clock" value is the
 * resampler ratio in ppm (audio_pwm.c, pwm_dsp.c): a higher value consumes input faster, exactly
 * as a faster I2S clock would, so drift compensation keeps its signs and its loop gain.
 */

#ifndef _AUDIO_CLOCK_H_
#define _AUDIO_CLOCK_H_

#include <stdint.h>
#include <nrfx_clock.h>

#if NRF_CLOCK_HAS_HFCLKAUDIO

/** @brief HFCLKAUDIO frequency value for 12.288-MHz output.
 *
 * This macro defines the frequency value for the High Frequency Clock Audio (HFCLKAUDIO)
 * to generate a 12.288-MHz output frequency. The value is calculated according to the formula
 * in the nRF5340 SoC documentation.
 */
#define HFCLKAUDIO_12_288_MHZ 0x9BA6

#define HFCLKAUDIO_12_165_MHZ 0x8FD8

#define HFCLKAUDIO_12_411_MHZ 0xA774

/* Audio clock - nRF5340 Analog Phase-Locked Loop (APLL) */
#define APLL_FREQ_MIN	 HFCLKAUDIO_12_165_MHZ
#define APLL_FREQ_CENTER HFCLKAUDIO_12_288_MHZ
#define APLL_FREQ_MAX	 HFCLKAUDIO_12_411_MHZ

/* Clock steps for a timing error of t us over one drift measurement (Nordic's value). */
#define AUDIO_CLOCK_FREQ_ADJ(t) (-((t)*1000) / 331)

#elif defined(CONFIG_AURACASTSUB_PWM_OUT) /* nRF54L, PWM out: resampler ratio in ppm */

#include "pwm_dsp.h"

#define APLL_FREQ_CENTER PWM_DSP_RATIO_ONE /* 1,000,000 = nominal */
#define APLL_FREQ_MIN	 PWM_DSP_RATIO_MIN /* -1 % */
#define APLL_FREQ_MAX	 PWM_DSP_RATIO_MAX /* +1 % */

/* Nordic's loop gain, 10 ppm per us of timing error (as both branches here); one step is 1 ppm */
#define AUDIO_CLOCK_FREQ_ADJ(t) (-((t)*10))

#else /* nRF54L: fractional I2S MCK divider */

/** Source of the I2S clock generator on the nRF54L (PCLK32M, from the 32 MHz crystal). */
#define AUDIO_CLOCK_SRC_HZ 32000000ULL

/** MCK = 256 x 48 kHz. The highest MCK below the 16 MHz limit gives the finest steps. */
#define AUDIO_CLOCK_MCK_HZ 12288000ULL

/** MCK/LRCK ratio that goes with AUDIO_CLOCK_MCK_HZ. */
#define AUDIO_CLOCK_I2S_RATIO NRF_I2S_RATIO_256X

#define AUDIO_CLOCK_FACTOR(f_hz) ((uint32_t)(((f_hz) * 1048576ULL) / (AUDIO_CLOCK_SRC_HZ + (f_hz) / 2)))

/* F for 12.288 MHz is about 337,800. Range +-1%, as the nRF5340's 12.165-12.411 MHz. */
#define APLL_FREQ_CENTER AUDIO_CLOCK_FACTOR(AUDIO_CLOCK_MCK_HZ)
#define APLL_FREQ_MIN	 AUDIO_CLOCK_FACTOR(AUDIO_CLOCK_MCK_HZ * 99 / 100)
#define APLL_FREQ_MAX	 AUDIO_CLOCK_FACTOR(AUDIO_CLOCK_MCK_HZ * 101 / 100)

/* Same loop gain as Nordic's nRF5340 version, in ppm terms.
 * nRF5340: one HFCLKAUDIO step = 32 MHz / 12 / 65536 = 40.69 Hz = 3.311 ppm of 12.288 MHz, and the
 * gain is 1000/331 steps per us, i.e. 10.0 ppm per us of error.
 * nRF54L: one F step changes f_MCK by d(ln f)/dF = 1/F + 1/(2^21 - F) = 3.53 ppm at F = 337,800,
 * so 10.0 ppm per us is 1000/353 steps per us.
 */
#define AUDIO_CLOCK_FREQ_ADJ(t) (-((t)*1000) / 353)

#endif /* NRF_CLOCK_HAS_HFCLKAUDIO */

/**
 * @brief Set the audio clock frequency.
 * The value is clamped to APLL_FREQ_MIN..APLL_FREQ_MAX.
 *
 * @param[in]	freq_value	nRF5340: HFCLKAUDIO FREQ_VALUE. nRF54L: the MCK divider factor F.
 *				PWM out: the resampler ratio in ppm.
 *
 * @return 0 on success, or a negative error code on failure.
 */
int audio_clock_set(uint32_t freq_value);

/**
 * @brief Initialize the audio clock.
 * nRF5340: starts HFCLKAUDIO. nRF54L: requests the 32 MHz crystal (HFXO) and keeps it on, so the
 * I2S clock (or the PWM, which runs from it) is crystal-accurate before drift compensation trims it.
 *
 * @return 0 on success, or a negative error code on failure.
 */
int audio_clock_init(void);

/**
 * @}
 */

#endif /* _AUDIO_CLOCK_H_ */
