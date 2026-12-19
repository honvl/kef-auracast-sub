#
# Copyright (c) 2022 Nordic Semiconductor
#
# SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
#

target_sources(app PRIVATE
  button_handler.c
  led.c
  audio_sync_timer.c
  audio_clock.c
  sub_out.c # AuracastSub: mono sum and output mute
)

# AuracastSub: rev A's audio leaves as PWM (audio_pwm.c, same API as audio_i2s.c); the DK keeps I2S
if(CONFIG_AURACASTSUB_PWM_OUT)
  target_sources(app PRIVATE
    audio_pwm.c
    pwm_dsp.c
  )
else()
  target_sources(app PRIVATE
    audio_i2s.c
  )
endif()

zephyr_library_include_directories(
  ${ZEPHYR_BASE}/subsys/usb/device_next/class
)

# AuracastSub: hardware watchdog
target_sources_ifdef(CONFIG_AURACASTSUB_WATCHDOG app PRIVATE
  sub_watchdog.c
)

# AuracastSub: reset by quick power-ups
target_sources_ifdef(CONFIG_AURACASTSUB_RESET app PRIVATE
  sub_reset.c
)

# AuracastSub: the dongle looks after itself
target_sources_ifdef(CONFIG_AURACASTSUB_HEALTH app PRIVATE
  sub_health.c
)

# AuracastSub: delay trim over Bluetooth
target_sources_ifdef(CONFIG_AURACASTSUB_CFG app PRIVATE
  sub_cfg.c
)

target_sources_ifdef(CONFIG_AUDIO_SOURCE_USB app PRIVATE
  audio_usb.c
  audio_usb_init.c
)

target_sources_ifdef(CONFIG_NRF_AUDIO_CS47L63_DRIVER app PRIVATE
  hw_codec.c
)

target_sources_ifdef(CONFIG_NRF5340_AUDIO_POWER_MEASUREMENT app PRIVATE
  power_meas.c
)

target_sources_ifdef(CONFIG_NRF_AUDIO_SD_CARD_MODULE app PRIVATE
  sd_card.c
)

target_sources_ifdef(CONFIG_NRF_AUDIO_SD_CARD_LC3_FILE app PRIVATE
  lc3_file.c
)

target_sources_ifdef(CONFIG_SD_CARD_PLAYBACK app PRIVATE
  sd_card_playback.c
)

target_sources_ifdef(CONFIG_NRF_AUDIO_SD_CARD_LC3_STREAMER app PRIVATE
  lc3_streamer.c
)
