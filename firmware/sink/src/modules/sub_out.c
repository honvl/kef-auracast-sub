/*
 * AuracastSub: the sub's output stage (2026-11-26). See sub_out.h.
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "sub_out.h"

#include <errno.h>
#include <zephyr/sys/util.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(sub_out, LOG_LEVEL_INF);

#define USER_NODE DT_PATH(zephyr_user)

#if defined(CONFIG_AURACASTSUB_PWM_OUT)
/* Rev A, PWM out (2026-11-27): no DAC and no XSMT. Mute = a ramp to A = B in the PWM output
 * (pwm_dsp.c), which starts muted.
 */
#include "audio_pwm.h"
#define HAS_XSMT 0
#elif DT_NODE_HAS_PROP(USER_NODE, xsmt_gpios)
static const struct gpio_dt_spec xsmt = GPIO_DT_SPEC_GET(USER_NODE, xsmt_gpios);
#define HAS_XSMT 1
#else
#define HAS_XSMT 0
#endif

static bool muted = true;

int sub_out_init(void)
{
#if HAS_XSMT
	if (!gpio_is_ready_dt(&xsmt)) {
		return -ENODEV;
	}

	/* Start muted: XSMT low */
	return gpio_pin_configure_dt(&xsmt, GPIO_OUTPUT_INACTIVE);
#else
	return 0;
#endif
}

void sub_out_mute(bool mute)
{
	if (mute == muted) {
		return;
	}

	muted = mute;

#if defined(CONFIG_AURACASTSUB_PWM_OUT)
	audio_pwm_mute(mute);
#elif HAS_XSMT
	(void)gpio_pin_set_dt(&xsmt, mute ? 0 : 1);
#endif

	LOG_INF("Output %s", mute ? "muted" : "playing");
}

/* The second channel's share of the mono output, Q15: 16384 is (L+R)/2, 0 the first channel
 * alone, 32768 the second alone. It moves to its target over 2.7 ms, so a change makes no step.
 */
#define SHARE_HALF 16384
#define SHARE_STEP 128

void sub_out_mono_sum(struct net_buf *pcm, uint8_t carried_bits, uint8_t num_decoded_chans,
		      uint8_t bad_chans)
{
	static int32_t share = SHARE_HALF;
	int32_t target = SHARE_HALF;

	if (num_decoded_chans >= 2) {
		/* One channel without data (the decoder concealed it): take the other alone */
		if ((bad_chans & 0x03) == 0x01) {
			target = 2 * SHARE_HALF;
		} else if ((bad_chans & 0x03) == 0x02) {
			target = 0;
		}
	} else {
		share = SHARE_HALF;
	}

	if (carried_bits == 16) {
		int16_t *s = (int16_t *)pcm->data;
		size_t frames = pcm->len / (2 * sizeof(int16_t));

		for (size_t i = 0; i < frames; i++, s += 2) {
			int32_t m;

			if (num_decoded_chans >= 2) {
				share += CLAMP(target - share, -SHARE_STEP, SHARE_STEP);
				m = s[0] + ((((int32_t)s[1] - (int32_t)s[0]) * share) >> 15);
			} else {
				m = CLAMP((int32_t)s[0] + (int32_t)s[1], INT16_MIN, INT16_MAX);
			}

			s[0] = (int16_t)m;
			s[1] = (int16_t)m;
		}
	} else if (carried_bits == 32) {
		int32_t *s = (int32_t *)pcm->data;
		size_t frames = pcm->len / (2 * sizeof(int32_t));

		for (size_t i = 0; i < frames; i++, s += 2) {
			int64_t m;

			if (num_decoded_chans >= 2) {
				share += CLAMP(target - share, -SHARE_STEP, SHARE_STEP);
				m = s[0] + ((((int64_t)s[1] - (int64_t)s[0]) * share) >> 15);
			} else {
				m = CLAMP((int64_t)s[0] + (int64_t)s[1], INT32_MIN, INT32_MAX);
			}

			s[0] = (int32_t)m;
			s[1] = (int32_t)m;
		}
	}
}
