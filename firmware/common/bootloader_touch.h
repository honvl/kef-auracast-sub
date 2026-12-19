/*
 * XIAO nRF52840: into the board's loader when the PC opens our USB serial port at 1200 baud
 * (bootloader_touch.c). SPDX-License-Identifier: MIT
 */
#pragma once
#include <zephyr/device.h>

/* Call from the USB device's message callback on USBD_MSG_CDC_ACM_LINE_CODING, with the message's
 * device (Zephyr's new USB stack). */
void bootloader_touch_line_coding(const struct device *dev);
