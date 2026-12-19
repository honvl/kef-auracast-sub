cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(auracast_broadcast_scan)
# Auracast broadcast scanner for the XIAO nRF52840 (AuracastSub, 2026-11-26): lists the broadcasts in
# range and what each one carries, before the receiver is designed. Receives no audio.
target_include_directories(app PRIVATE ../common)
target_sources(app PRIVATE src/main.c ../common/bootloader_touch.c)
