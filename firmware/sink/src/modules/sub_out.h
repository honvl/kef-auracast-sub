/*
 * AuracastSub: the sub's output stage (2026-11-26).
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef _SUB_OUT_H_
#define _SUB_OUT_H_

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/net_buf.h>

/**
 * @brief Set up the output's mute and start muted.
 *
 * I2S build (the DK with a PCM5102A): the DAC's XSMT (soft mute) pin, from `xsmt-gpios` in the
 * devicetree's `zephyr,user` node; without it, the mute calls do nothing.
 * PWM build (rev A, CONFIG_AURACASTSUB_PWM_OUT): nothing to set up; the PWM output starts muted.
 *
 * @return 0 on success, or a negative error code.
 */
int sub_out_init(void);

/**
 * @brief Mute or unmute the output.
 *
 * I2S build: XSMT low = soft mute, high = play. PWM build: a CONFIG_AURACASTSUB_PWM_RAMP_MS ramp
 * of the signal to or from silence, where both PWM channels are equal (audio_pwm_mute()).
 * The datapath unmutes when presentation compensation locks and mutes on any other state, so the
 * sub stays silent while the timing is still being adjusted (DESIGN.md decision 2).
 */
void sub_out_mute(bool mute);

/**
 * @brief Mix a decoded interleaved stereo frame to mono, in place: both channels get the sum.
 *
 * Two decoded input channels give (L+R)/2. When one of them had no data for this frame (the
 * decoder concealed it), the other is taken alone; the change is spread over 2.7 ms. One decoded
 * channel lands in only one of the two outputs (the other is zero), so it is copied to both at
 * full level instead of being halved.
 *
 * @param pcm			Interleaved stereo PCM, 16 or 32 bits per sample.
 * @param carried_bits		Bits per sample in the buffer (16 or 32).
 * @param num_decoded_chans	Number of input channels the decoder wrote.
 * @param bad_chans		The decoded channels that had no data: bit 0 the first, bit 1 the
 *				second.
 */
void sub_out_mono_sum(struct net_buf *pcm, uint8_t carried_bits, uint8_t num_decoded_chans,
		      uint8_t bad_chans);

#endif /* _SUB_OUT_H_ */
