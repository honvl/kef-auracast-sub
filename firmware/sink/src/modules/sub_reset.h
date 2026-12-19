/*
 * AuracastSub: the no-button reset (2026-11-26). See sub_reset.c.
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef _SUB_RESET_H_
#define _SUB_RESET_H_

/**
 * @brief Count this power-up and, on the third quick one in a row, forget the saved broadcast and
 *        all Bluetooth pairings.
 *
 * Call once at start-up, after settings_load() (bt_mgmt_init()) and before the first scan.
 *
 * @return 0 on success, or a negative error code.
 */
int sub_reset_check(void);

#endif /* _SUB_RESET_H_ */
