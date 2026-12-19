/*
 * AuracastSub: settings a phone can write (2026-12-17). See sub_cfg.c.
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef _SUB_CFG_H_
#define _SUB_CFG_H_

/**
 * @brief Put the delay trim back to CONFIG_AURACASTSUB_DELAY_TRIM_MS and delete the stored value;
 *        delete the stored password for encrypted broadcasts and the automatic delay.
 *
 * Called by the quick-power-ups reset (sub_reset.c), after settings_load().
 */
void sub_cfg_reset(void);

#include <stdbool.h>
#include <stdint.h>

/* The automatic part of the delay (le_audio_rx.c "dly_auto", sub_cfg.c) */
#if defined(CONFIG_AURACASTSUB_CFG)
/** @brief The automatic part of the delay in use, in ms. */
uint8_t sub_cfg_delay_auto_ms_get(void);

/** @brief Set the automatic part (at most CONFIG_AURACASTSUB_DELAY_AUTO_MAX_MS) and store it. */
void sub_cfg_delay_auto_set(uint8_t ms);

/** @brief Put the automatic part back to 0, now and in flash: the saved broadcast changed. */
void sub_cfg_delay_auto_clear(void);
#else
static inline void sub_cfg_delay_auto_clear(void)
{
}
#endif

#endif /* _SUB_CFG_H_ */
