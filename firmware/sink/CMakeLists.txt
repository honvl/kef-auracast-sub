#
# Copyright (c) 2022 Nordic Semiconductor ASA
#
# SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
#

cmake_minimum_required(VERSION 3.20.0)

# Flag which defines whether application is compiled as gateway/dongle or headset
add_compile_definitions(HEADSET=1)
add_compile_definitions(GATEWAY=2)

# AuracastSub: this copy only builds the broadcast sink, so its overlay is the default.
# It must be set before find_package(Zephyr), which reads it.
if(NOT DEFINED EXTRA_CONF_FILE)
  set(EXTRA_CONF_FILE ${CMAKE_CURRENT_LIST_DIR}/broadcast_sink/overlay-broadcast_sink.conf)
endif()

# AuracastSub: the rev A board definition lives in this app (boards/auracastsub/auracastsub_reva)
list(APPEND BOARD_ROOT ${CMAKE_CURRENT_LIST_DIR})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(nrf_audio)

string(TIMESTAMP NRF_AUDIO_CORE_APP_COMP_DATE "%a %b %d %H:%M:%S %Y")

# Generate fw_info_app.c
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/src/utils/fw_info_app.c.in"
               "${CMAKE_BINARY_DIR}/fw_info_app.c"
               @ONLY)

# Target sources below are specific to the nRF5340 Audio DK HW
target_sources(app PRIVATE
  ${CMAKE_BINARY_DIR}/fw_info_app.c
)

if(CONFIG_BT_BAP_BROADCAST_SINK)
  add_subdirectory(broadcast_sink)
endif()

if(CONFIG_BT_BAP_BROADCAST_SOURCE)
  add_subdirectory(broadcast_source)
endif()

if(CONFIG_BT_BAP_UNICAST_CLIENT)
  add_subdirectory(unicast_client)
endif()

if(CONFIG_BT_BAP_UNICAST_SERVER)
  add_subdirectory(unicast_server)
endif()


# Include application events and configuration headers
zephyr_library_include_directories(
  include
  src/audio
  src/bluetooth
  src/drivers
  src/modules
  src/utils
  src/utils/macros
)

zephyr_library_include_directories(app PRIVATE ${ZEPHYR_NRF_MODULE_DIR}/boards/arm/nrf5340_audio_dk_nrf5340)

# Application sources
add_subdirectory(src/audio)
add_subdirectory(src/bluetooth)
add_subdirectory(src/drivers)
add_subdirectory(src/modules)
add_subdirectory(src/utils)

## Cirrus Logic
if(CONFIG_HW_CODEC_CIRRUS_LOGIC)
  if(ZEPHYR_CIRRUS_LOGIC_MODULE_DIR)
    add_subdirectory(${ZEPHYR_CIRRUS_LOGIC_MODULE_DIR} cirrus_logic_bin_dir)
  else()
    message(FATAL_ERROR "Cirrus Logic/sdk-mcu-drivers repository not found\n")
  endif()
endif()
