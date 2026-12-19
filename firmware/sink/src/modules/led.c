/*
 * Copyright (c) 2018 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "led.h"

#include <zephyr/kernel.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <stdio.h>
#include <zephyr/device.h>

#include "macros_common.h"
#include "led_assignments.h"

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(led, CONFIG_MODULE_LED_LOG_LEVEL);

#define BLINK_FREQ_MS 1000

/* Maximum number of LED_UNITS. 1 RGB LED = 1 UNIT of 3 LEDS */
#define LED_MONOCHROME 1
#define NUM_COLORS_RGB 3

struct user_config {
	bool blink;
	enum led_color color;
};

struct led_unit_data {
	size_t num_gpios;
	const struct gpio_dt_spec *gpio;
	struct user_config user_cfg;
};

struct led_units_cfg {
	size_t num_units;
	struct led_unit_data *led;
};

#if DT_NODE_EXISTS(DT_NODELABEL(audioleds))
#define LED DT_NODELABEL(audioleds)
#else
#error "No DT_NODELABEL(audioleds) found in overlay"
#endif

/* clang-format off */
#define LED_GPIO_DT_SPEC(led_node_id)                                                              \
	static const struct gpio_dt_spec led_dt_gpio_spec_##led_node_id[] = {                      \
		DT_FOREACH_PROP_ELEM_SEP(led_node_id, gpios, GPIO_DT_SPEC_GET_BY_IDX, (,)),       \
	};
/* clang-format on */

#define LED_GPIO(led_node_id)                                                                      \
	{                                                                                          \
		.num_gpios = ARRAY_SIZE(led_dt_gpio_spec_##led_node_id),                           \
		.gpio = led_dt_gpio_spec_##led_node_id,                                            \
	},

DT_FOREACH_CHILD(LED, LED_GPIO_DT_SPEC)

static struct led_unit_data led_units_data[] = {DT_FOREACH_CHILD(LED, LED_GPIO)};

static const struct led_units_cfg led_units = {.num_units = ARRAY_SIZE(led_units_data),
					       .led = led_units_data};

static bool initialized;

/**
 * @brief Internal handling to set the status of a led unit
 */
static int led_set_int(uint8_t led, enum led_color color)
{
	int ret;

	if (led == LED_AUDIO_NOT_ASSIGNED) {
		LOG_WRN("LED unit not assigned");
		return 0;
	}

	struct led_unit_data *led_unit = &led_units.led[led];

	if (led_unit->num_gpios == LED_MONOCHROME) {
		if (color) {
			return gpio_pin_set_dt(led_unit->gpio, 1);
		} else {
			return gpio_pin_set_dt(led_unit->gpio, 0);
		}
	} else {
		for (uint8_t i = 0; i < NUM_COLORS_RGB; i++) {
			if (color & BIT(i)) {
				ret = gpio_pin_set_dt(&led_unit->gpio[i], 1);
				if (ret) {
					return ret;
				}
			} else {
				ret = gpio_pin_set_dt(&led_unit->gpio[i], 0);
				if (ret) {
					return ret;
				}
			}
		}
	}

	return 0;
}

static void led_blink_work_handler(struct k_work *work);

K_WORK_DEFINE(led_blink_work, led_blink_work_handler);

/**
 * @brief Submit a k_work on timer expiry.
 */
void led_blink_timer_handler(struct k_timer *dummy)
{
	k_work_submit(&led_blink_work);
}

K_TIMER_DEFINE(led_blink_timer, led_blink_timer_handler, NULL);

/**
 * @brief Periodically invoked by the timer to blink LEDs.
 */
static void led_blink_work_handler(struct k_work *work)
{
	int ret;
	static bool on_phase;

	for (uint8_t i = 0; i < led_units.num_units; i++) {
		if (led_units.led[i].user_cfg.blink) {
			if (on_phase) {
				ret = led_set_int(i, led_units.led[i].user_cfg.color);
				ERR_CHK(ret);
			} else {
				ret = led_set_int(i, LED_COLOR_OFF);
				ERR_CHK(ret);
			}
		}
	}

	on_phase = !on_phase;
}

#if defined(CONFIG_AURACASTSUB_LED_BREATHE)
/* AuracastSub: the sync LED breathes while no broadcast plays, so that a powered dongle never
 * looks dead. Rev A's LED is on P2.00, which no PWM and no GPIOTE reaches (the nRF54L's PWM20-22
 * drive port 1 only), so the pin is switched from two kernel timers: one starts each 5 ms period
 * and turns the LED on, the other turns it off after the on-time. The on-time follows a square
 * law over a triangle (2 s up, 2 s down) from half a tick to the whole period; the fraction of
 * a tick is carried into the next period. Pulses under 256 us are made inside the first timer's
 * interrupt with a busy wait instead: measured on the board, the two interrupts are each up to
 * 80 us late while the radio scans, which is as much as a dim pulse is long. Runs only while
 * the LED would otherwise be off.
 */
#define BREATHE_PERIOD_TICKS 156 /* 4.99 ms at 31,250 ticks a second: 200 Hz */
#define BREATHE_HALF_PERIODS 400 /* 2 s up, 2 s down */
#define BREATHE_FLOOR_Q8     128 /* dimmest: half a tick (16 us, 0.3 %) */
#define BREATHE_SHORT_TICKS   8   /* below this (256 us) the pulse is made with a busy wait */

BUILD_ASSERT(CONFIG_SYS_CLOCK_TICKS_PER_SEC == 31250, "The breathing times assume 32 us ticks");

static const struct gpio_dt_spec *breathe_gpio;
static uint32_t breathe_pos;
static uint32_t breathe_acc;
static uint32_t breathe_on_cyc;
static uint32_t breathe_on_ticks;
static bool breathe_running;

/* For the debugger: periods run, the last on-time in ticks, and how far the measured on-times
 * were from the wanted ones (us, smallest and largest since start).
 */
volatile struct {
	uint32_t periods;
	uint32_t on_ticks;
	int32_t err_min_us;
	int32_t err_max_us;
} sub_led_diag = {.err_min_us = INT32_MAX, .err_max_us = INT32_MIN};

static void breathe_off_fn(struct k_timer *timer)
{
	int32_t err = (int32_t)(k_cycle_get_32() - breathe_on_cyc) -
		      (int32_t)k_ticks_to_us_floor32(breathe_on_ticks);

	ARG_UNUSED(timer);
	(void)gpio_pin_set_dt(breathe_gpio, 0);
	if (err < sub_led_diag.err_min_us) {
		sub_led_diag.err_min_us = err;
	}
	if (err > sub_led_diag.err_max_us) {
		sub_led_diag.err_max_us = err;
	}
}

K_TIMER_DEFINE(breathe_off_timer, breathe_off_fn, NULL);

static void breathe_period_fn(struct k_timer *timer)
{
	uint32_t tri = breathe_pos < BREATHE_HALF_PERIODS ? breathe_pos
							   : 2 * BREATHE_HALF_PERIODS - breathe_pos;
	uint32_t on;
	uint32_t q8;

	ARG_UNUSED(timer);
	if (++breathe_pos >= 2 * BREATHE_HALF_PERIODS) {
		breathe_pos = 0;
	}

	/* On-time in 1/256 tick */
	q8 = BREATHE_FLOOR_Q8 +
	     tri * tri * BREATHE_PERIOD_TICKS / (BREATHE_HALF_PERIODS * BREATHE_HALF_PERIODS / 256);
	sub_led_diag.periods++;
	if (q8 < BREATHE_SHORT_TICKS * 256) {
		(void)gpio_pin_set_dt(breathe_gpio, 1);
		k_busy_wait(k_ticks_to_us_floor32(q8) >> 8);
		(void)gpio_pin_set_dt(breathe_gpio, 0);
		breathe_acc = 0;
		sub_led_diag.on_ticks = 0;
		return;
	}
	breathe_acc += q8;
	on = breathe_acc >> 8;
	breathe_acc &= 0xff;
	sub_led_diag.on_ticks = on;

	(void)gpio_pin_set_dt(breathe_gpio, 1);
	if (on < BREATHE_PERIOD_TICKS) {
		breathe_on_cyc = k_cycle_get_32();
		breathe_on_ticks = on;
		k_timer_start(&breathe_off_timer, K_TIMEOUT_ABS_TICKS(sys_clock_tick_get() + on),
			      K_NO_WAIT);
	}
}

K_TIMER_DEFINE(breathe_period_timer, breathe_period_fn, NULL);

static void breathe_stop(void)
{
	breathe_running = false;
	k_timer_stop(&breathe_period_timer);
	k_timer_stop(&breathe_off_timer);
}

static void breathe_start(const struct gpio_dt_spec *gpio)
{
	breathe_running = true;
	breathe_gpio = gpio;
	breathe_pos = 0;
	breathe_acc = 0;
	k_timer_start(&breathe_period_timer, K_TICKS(1), K_TICKS(BREATHE_PERIOD_TICKS));
}
#endif /* CONFIG_AURACASTSUB_LED_BREATHE */

static int led_set(uint8_t led, enum led_color color, bool blink)
{
	int ret;

	if (!initialized) {
		return -EPERM;
	}

	if (led == LED_AUDIO_NOT_ASSIGNED) {
		LOG_WRN("LED unit not assigned");
		return 0;
	}

#if defined(CONFIG_AURACASTSUB_LED_BREATHE)
	if (led == LED_AUDIO_SYNC_STATUS && led_units.led[led].num_gpios == LED_MONOCHROME) {
		if (color == LED_COLOR_OFF && !blink) {
			/* "Off" for this LED means no broadcast plays: breathe instead.
			 * Already breathing (the lock steps each call this): carry on.
			 */
			if (breathe_running) {
				return 0;
			}
			led_units.led[led].user_cfg.blink = false;
			led_units.led[led].user_cfg.color = color;
			breathe_start(led_units.led[led].gpio);
			return 0;
		}
		breathe_stop();
	}
#endif

	ret = led_set_int(led, color);
	if (ret) {
		return ret;
	}

	led_units.led[led].user_cfg.blink = blink;
	led_units.led[led].user_cfg.color = color;

	return 0;
}

int led_on(uint8_t led, ...)
{
	if (led == LED_AUDIO_NOT_ASSIGNED) {
		LOG_WRN("LED on unit not assigned: %d", led);
		return 0;
	}

	if (led_units.led[led].num_gpios == LED_MONOCHROME) {
		return led_set(led, LED_ON, LED_SOLID);
	}

	va_list args;

	va_start(args, led);
	int color = va_arg(args, int);

	va_end(args);

	if (color <= 0 || color >= LED_COLOR_NUM) {
		LOG_ERR("Invalid color code %d", color);
		return -EINVAL;
	}

	return led_set(led, color, LED_SOLID);
}

int led_off(uint8_t led)
{
	if (led == LED_AUDIO_NOT_ASSIGNED) {
		LOG_WRN("LED off unit not assigned: %d", led);
		return 0;
	}

	return led_set(led, LED_COLOR_OFF, LED_SOLID);
}

int led_blink(uint8_t led, ...)
{
	if (led == LED_AUDIO_NOT_ASSIGNED) {
		LOG_WRN("LED blink unit not assigned: %d", led);
		return 0;
	}

	if (led_units.led[led].num_gpios == LED_MONOCHROME) {
		return led_set(led, LED_ON, LED_BLINK);
	}

	va_list args;

	va_start(args, led);

	int color = va_arg(args, int);

	va_end(args);

	if (color <= 0 || color >= LED_COLOR_NUM) {
		LOG_ERR("Invalid color code %d", color);
		return -EINVAL;
	}

	return led_set(led, color, LED_BLINK);
}

int led_init(void)
{
	if (initialized) {
		return -EPERM;
	}

	__ASSERT(led_units.num_units != 0, "No LEDs found in dts");

	for (size_t i = 0; i < led_units.num_units; i++) {
		int ret;
		struct led_unit_data *led_unit = &led_units.led[i];

		for (size_t j = 0; j < led_unit->num_gpios; j++) {
			if (!device_is_ready(led_unit->gpio[j].port)) {
				LOG_ERR("GPIO device not ready");
				return -ENODEV;
			}

			ret = gpio_pin_configure_dt(&led_unit->gpio[j],
							    GPIO_OUTPUT_INACTIVE);
			if (ret) {
				LOG_ERR("Cannot configure GPIO (ret %d)", ret);
				return ret;
			}
		}
	}

	k_timer_start(&led_blink_timer, K_MSEC(BLINK_FREQ_MS / 2), K_MSEC(BLINK_FREQ_MS / 2));

	initialized = true;

#if defined(CONFIG_AURACASTSUB_LED_BREATHE)
	/* Nothing plays yet */
	if (LED_AUDIO_SYNC_STATUS != LED_AUDIO_NOT_ASSIGNED) {
		(void)led_off(LED_AUDIO_SYNC_STATUS);
	}
#endif

	return 0;
}
