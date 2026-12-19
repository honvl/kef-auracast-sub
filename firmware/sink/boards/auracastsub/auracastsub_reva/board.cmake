# AuracastSub rev A: SWD on the Tag-Connect TC2030 pads (J2)
# SPDX-License-Identifier: Apache-2.0

if(CONFIG_SOC_NRF54L10_CPUAPP)
  board_runner_args(jlink "--device=nRF54L10_M33" "--speed=4000")
elseif(CONFIG_SOC_NRF54L15_CPUAPP)
  board_runner_args(jlink "--device=nRF54L15_M33" "--speed=4000")
endif()

include(${ZEPHYR_BASE}/boards/common/nrfutil.board.cmake)
include(${ZEPHYR_BASE}/boards/common/jlink.board.cmake)
