/*
 * AuracastSub rev A: audio out as PWM on PWM20 (2026-11-27).
 *
 * audio_pwm.c implements the audio_i2s.h API (init, start, set_next_buf, stop, block-complete
 * callback with frame_start_ts) on the PWM, so audio_datapath.c drives it like the I2S. These are
 * the extra calls the PWM build needs. Built when CONFIG_AURACASTSUB_PWM_OUT=y.
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef _AUDIO_PWM_H_
#define _AUDIO_PWM_H_

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Mute (ramp to silence: both PWM channels equal) or unmute (ramp up).
 * Called by sub_out_mute(). Starts muted.
 */
void audio_pwm_mute(bool mute);

/**
 * @brief Set the resampler ratio, in ppm of nominal (PWM_DSP_RATIO_ONE = 1,000,000).
 * Called by audio_clock_set(): a higher value consumes input faster, as a faster I2S clock would.
 */
void audio_pwm_ratio_set(uint32_t ratio);

#endif /* _AUDIO_PWM_H_ */
