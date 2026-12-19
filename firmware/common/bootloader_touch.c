/*
 * XIAO nRF52840 (Adafruit nRF52 bootloader): go back into the bootloader when the PC opens our USB
 * serial port at 1200 baud, the way Arduino's loader does it. SPDX-License-Identifier: MIT
 *
 * The bootloader looks at the retained register GPREGRET after a reset: 0x4E = stay in the
 * bootloader, serial loader only (what adafruit-nrfutil talks to); 0x57 = the same with the UF2 drive.
 * With this in every firmware, load.py needs no press of the reset button.
 *
 * Zephyr's new USB stack (SDK v3.4.2, 2026-11-23) reports a change of the serial port's settings as a
 * USB device message (USBD_MSG_CDC_ACM_LINE_CODING); the firmware that owns the USB device passes it
 * to bootloader_touch_line_coding(). The old stack's rate callback (cdc_acm_dte_rate_callback_set) is
 * gone with the old stack.
 */
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <hal/nrf_power.h>
#include "bootloader_touch.h"

#define DFU_MAGIC_SERIAL_ONLY_RESET 0x4E

void bootloader_touch_line_coding(const struct device *dev)
{
    uint32_t rate = 0;

    if (dev && !uart_line_ctrl_get(dev, UART_LINE_CTRL_BAUD_RATE, &rate) && rate == 1200) {
        NRF_POWER->GPREGRET = DFU_MAGIC_SERIAL_ONLY_RESET;
        NVIC_SystemReset();
    }
}
