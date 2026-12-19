# sink: Nordic's nRF Audio broadcast sink, ported to the nRF54L10 (2026-11-26)

A copy of `nrf/applications/nrf_audio` from nRF Connect SDK **v3.4.2**, broadcast sink only (the
broadcast source, unicast client/server, docs, tools and the nRF5340 Audio DK board files were left
out). Licence: Nordic 5-Clause (`LICENSE`), which allows use on Nordic chips; the nRF54L is one.

**Status: compiles and links, never run.** No nRF54L15 DK yet (DESIGN.md Phase 1b).
**Rev A has no DAC since 2026-11-27:** its audio leaves the nRF54L10 as PWM (section "PWM out (rev A)");
the DK build keeps I2S to a PCM5102A.
**This is the product firmware.** These are the development notes, kept as written: they also
mention material that is not in this repository (`DESIGN.md`, `fw/sub_rx`, `fw/i2s_nudge`, boards
rev A and B).

## Build

```sh
sh firmware/build.sh sink          # board defaults to nrf54l15dk/nrf54l10/cpuapp
```

Output in `build/sink`. Measured 2026-11-26 (nRF54L10: 1012 KB flash, 192 KB RAM):

| Settings | Flash | RAM |
|---|---|---|
| `prj.conf` (Nordic's debug: logging, RTT shell, asserts) | 596 KB (57%) | 149 KB (76%) |
| `prj_release.conf` (`-DFILE_SUFFIX=release`) | 434 KB (42%) | 132 KB (67%) |

(With mono sum, mute, rejoin, watchdog and phone control, no volume service, 2026-11-26: 595,556 / 148,532 and 434,468 / 131,548 bytes. Phone control alone added about 15-19 KB of flash and 2.4 KB of RAM.)

Two firmware-update slots need the image under about 480 KB, so updates over Bluetooth will be built
on the release settings.

## What changed against Nordic's app

| File | Change | Why |
|---|---|---|
| `src/modules/audio_clock.[ch]` | nRF54L branch: requests the 32 MHz crystal (HFXO) and keeps it on; `audio_clock_set()` writes the I2S fractional divider `CONFIG.MCKFREQ` instead of trimming HFCLKAUDIO. MCK = 12.288 MHz (256 × 48 kHz) from the 32 MHz peripheral clock; F ≈ 337,800, one step ≈ 3.5 ppm, range ±1%. `AUDIO_CLOCK_FREQ_ADJ` keeps Nordic's loop gain in ppm terms (10 ppm per µs). | The nRF54L has no audio PLL. |
| `src/audio/audio_datapath.c` | `APLL_FREQ_ADJ` now comes from `audio_clock.h`. I2S RX pool cut to one frame in a receive-only headset. | The gain differs per chip. The RX pool is only filled while the encoder runs (never in a sink); 23 KB. |
| `src/audio/audio_system.c` | Input and USB output pools cut to one block in a receive-only headset without USB. | Unused in a sink; 49 KB. |
| `src/modules/audio_i2s.c` | Uses `i2s20` and `NRF_I2S_RATIO_256X` with the divider from `audio_clock.h`; the clock-source and bypass fields only where the chip has them (`NRF_I2S_HAS_CLKCONFIG`). 48 kHz only. | nRF54L I2S20 runs from PCLK32M. |
| `src/modules/audio_sync_timer.c` | nRF54L branch: the sync timer is the GRTC SYSCOUNTER, the controller's own 1 MHz clock (as in `nrf/samples/bluetooth/iso_time_sync/src/controller_time_nrf54.c`). I2S FRAMESTART captures it into a GRTC channel over DPPI. No RTC, TIMER, EGU or IPC. | The nRF5340 mirrors the network core's clock over IPC; the nRF54L has one core. |
| `src/utils/uicr.c` | nRF54L branch: location reads as unset (default used), writes return `-ENOTSUP`. | No NVMC and no free UICR words on the nRF54L. |
| `src/modules/Kconfig`, `src/audio/Kconfig.defaults`, `src/utils/Kconfig.defaults` | RTC, TIMER and NVMC drivers only off the nRF54L. | nRF5340 peripherals. |
| `Kconfig.defaults` | Audio DK hardware (sensors, regulators, I2C codec, SD card, ADC, file system) and `NRFX_CLOCK` only off the nRF54L. | Not on our board. |
| `Kconfig.sysbuild` | No network-core image (`NRF_DEFAULT_IPC_RADIO` removed). | One core. |
| `CMakeLists.txt` | `EXTRA_CONF_FILE` defaults to `broadcast_sink/overlay-broadcast_sink.conf`. | Only the sink is built here. |
| `broadcast_sink/overlay-broadcast_sink.conf` | Stereo lines on (2 RX streams, 2 decode channels, LC3 2 channels, minimum presentation delay 10 ms); location front left + front right at compile time; encoder stack 512 bytes; device name "AuracastSub". | The LG TV sends 2 BIS. The encoder thread is never created in a sink. |
| `boards/nrf54l15dk_nrf54l10_cpuapp.{overlay,conf}` | New. The rev A board's pins: I2S20 BCK P1.11, LRCK P1.12, DIN P1.08, no MCK; XSMT P1.10 (`zephyr,user` `xsmt-gpios`); status LED P1.09 = synced, plus DK LED0 (connection) and LED2 (app running). DK buttons 1 and 2 and their aliases deleted. `CONFIG_NRFX_GPPI`. | The DK is wired like the board. Nordic's button handler takes every child of the buttons node, so the two buttons sharing P1.08/P1.09 are deleted, not just disabled. |
| `src/modules/sub_out.[ch]` (new), `src/modules/CMakeLists.txt` | AuracastSub output stage: mono sum, (L+R)/2 on both channels (one decoded channel is copied to both at full level); mute, muted at start: XSMT soft mute in the I2S build, the PWM output's ramp in the PWM build (2026-11-27). | DESIGN.md decisions 2 and 3. |
| `src/audio/audio_datapath.c` (again) | Calls `sub_out_init()` before I2S starts, `sub_out_mono_sum()` after each decode, and unmutes only in presentation state LOCKED (mutes on INIT, MEAS, WAIT and stop). | The sub stays silent while the timing is still being adjusted. |
| `broadcast_sink/main.c` | Each button `case` is compiled only when that button is assigned. | With buttons 1 and 2 gone, three cases had the same "not assigned" value. |
| `broadcast_sink/main.c` (rejoin) | One `rejoin_worker` for every loss: BIG sync lost, PA sync lost (not by us), no valid config (after 10 s). It rescans by name with no Broadcast ID and retries every second until the scan runs. A failed first scan at start-up is retried instead of being fatal. BUTTON_5 (DK button 3) now forgets the joined broadcast and takes the next one, instead of Nordic's toggle between two fixed names. | Never sleep. Nordic rescanned for `last_broadcast_id`, which the LG TV changes on every restart. |
| `src/bluetooth/bt_management/scanning/bt_mgmt_scan_for_broadcast.c`, `bt_mgmt.h` | The name of the broadcast joined is kept (`locked_name`) and later scans match on it. An empty search name means auto: the first named broadcast heard. An assistant's Broadcast-ID request is used once, then cleared. "Already scanning" (`-EALREADY`) is returned only if a scan really runs. No second PA sync while one is pending or established. New `bt_mgmt_scan_broadcast_forget()`. | Nordic's ID filter never cleared, so after one loss only the old ID matched. Its restart check returned `-EALREADY` even after the scan had stopped at PA sync, so a rescan could silently not happen. |
| `src/modules/sub_watchdog.c` (new), `src/modules/Kconfig`, `src/modules/CMakeLists.txt`, board overlay | `CONFIG_AURACASTSUB_WATCHDOG` (default y, selects WATCHDOG and HWINFO): `watchdog0` = wdt31 (enabled in the overlay), 4 s timeout (`..._TIMEOUT_MS`), fed every 1 s (`..._FEED_MS`) by a thread at `K_LOWEST_APPLICATION_THREAD_PRIO`; `WDT_OPT_PAUSE_HALTED_BY_DBG`; logs the reset cause at start-up (a watchdog reset as a warning). | DESIGN.md decision 4. A hang or a CPU hog restarts the dongle. Timeslicing (20 ms) keeps the logger and shell, at the same priority, from starving the feeder. In the debug build Nordic's error handler locks interrupts and loops, so the watchdog now resets it after 4 s (its error message is logged first). |
| `broadcast_sink/overlay-broadcast_sink.conf` (assistant) | `CONFIG_BT_AUDIO_SCAN_DELEGATOR=y` (BASS, CAP acceptor, CSIP set member, PAST receiver, connectable advertising; the VCP volume renderer is removed, next row); `CONFIG_BT_BAP_SCAN_DELEGATOR_RECV_STATE_COUNT=2`. | Phone control. One receive state holds the broadcast the dongle joined by itself (Zephyr's sink adds it), one stays free for a phone's "add source". |
| `src/bluetooth/bt_stream/broadcast/Kconfig` | `BT_AUDIO_SCAN_DELEGATOR` no longer selects `BT_VCP_VOL_REND`. Every volume call in Nordic's app is behind `IS_ENABLED(CONFIG_BT_VCP_VOL_REND)`, so nothing else changes; DK button 0 (volume down) now does nothing. | No volume on the dongle: the sub's knob sets the level. Phones show no volume slider. Saves about 2 KB of flash. |
| `broadcast_sink/main.c` (assistant) | In assistant mode it still starts its own scan at power-up (by name or auto, retried); DK button 3 forget-and-rescan works in both modes. | Nordic's assistant mode never scans by itself ("depend on a broadcast assistant"). |
| `src/bluetooth/bt_management/scanning/bt_mgmt_scan_for_broadcast.c` (assistant) | `pa_sync_req_cb`: if the dongle is on, or creating, a sync of its own, it leaves it first (established: publishes `BT_MGMT_BROADCAST_SINK_DISABLE`, a local stop so nothing rejoins; still being created: deletes it), then follows the phone. `pa_synced_cb` also records syncs a phone hands over (PAST); `pa_sync_terminated_cb` clears the busy flags only for the current sync. | A phone's request wins over auto-join. Without this, the request was ignored while `pa_sync_busy` was set, and a late termination of the old sync could clear the flags of the new one. |
| `boards/auracastsub/auracastsub_reva/*` (new), `boards/auracastsub_reva_*_cpuapp.{conf,overlay}` (new), `CMakeLists.txt` (`BOARD_ROOT`) | The rev A board definition and its app files (section "Rev A board"). | The product board, with its own pins, one LED, no buttons and no UART. |
| `src/modules/button_handler.c` | Zero buttons is accepted (returns 0 instead of `-EINVAL`, which stopped the app). | Rev A has no buttons. |
| `src/utils/error_handler.c` | The debug build's error LEDs are only those the board has (`led0`-`led3` if they exist). | It named the DK's four LEDs; rev A has only `led0`. |
| `broadcast_sink/overlay-broadcast_sink.conf` (pinctrl) | `CONFIG_PINCTRL=y`. | `audio_i2s.c` applies the I2S pins with the pinctrl API; on the DK the UART driver had switched pinctrl on, rev A has no UART (it failed to link). |
| `../build.sh` | A board other than the firmware's default builds into its own folder (`sink-auracastsub_reva_nrf54l10`); `sub_rx` defaults to the DK. | So a rev A build does not land on top of the DK build. |
| `src/bluetooth/bt_management/scanning/bt_mgmt_scan_for_broadcast.c` (name in flash) | The joined name is saved as settings key `sub/name` (NVS, the same store as the Bluetooth bonds) from a work item, only when it changes; `SETTINGS_STATIC_HANDLER_DEFINE(auracastsub, "sub", ...)` reads it back during `settings_load()` in `bt_mgmt_init()`, before the first scan; `bt_mgmt_scan_broadcast_forget()` deletes it. | A power cycle goes straight back to the same broadcast. A stored name wins over the build-time name. |
| `src/bluetooth/bt_management/scanning/bt_mgmt_scan_for_broadcast.c` (strongest) | Auto mode (no saved name, no configured name, no phone request) notes every named, unencrypted broadcast for 3 s (up to 4, best RSSI each, the weakest replaced when full), then `auto_pick_worker` joins the strongest; the pick is dropped if a phone request, a forget or a stop came first. "Encrypted" is bit 0 of the Auracast announcement's features (service data UUID 0x1856), read directly since `CONFIG_BT_PBP` is off. `periodic_adv_sync()` split into `pa_sync_start(addr, sid, interval, source)`. | DESIGN.md "Selling it": out of the box it joins the strongest open broadcast. A neighbour's broadcast heard first no longer sticks. |
| `src/modules/sub_reset.[ch]` (new), `src/modules/Kconfig`, `src/modules/CMakeLists.txt`, `broadcast_sink/main.c` | `CONFIG_AURACASTSUB_RESET` (default y): each real power-up adds one to `subrst/count` in flash; 10 s of uptime (`..._WINDOW_S`) clears it; the 3rd in a row (`..._POWER_UPS`) forgets the saved broadcast (`bt_mgmt_scan_broadcast_forget()`) and all pairings (`bt_mgmt_bonding_clear()`), and the status LED blinks until a broadcast locks. Only power-on and brown-out count: the reset cause is read at POST_KERNEL (before `sub_watchdog.c` clears it) and must be empty, which on nRF means power-on; pin, watchdog, software, debugger and lock-up resets are ignored. `main.c` calls `sub_reset_check()` right after `bt_mgmt_init()` (settings loaded), before any scan. | DESIGN.md "Selling it": the no-button reset. On rev A, the only way besides a phone to change the saved broadcast. A crash or watchdog loop can't wipe the settings. |
| `prj_release.conf`, `sysbuild_release.conf` (new), `src/bluetooth/bt_management/bt_mgmt.c`, `../build.sh` | Release builds get MCUboot and MCUmgr over Bluetooth (section "Updates over Bluetooth"). `bt_mgmt.c` no longer unregisters the SMP service when updates are built in. `build.sh` `RELEASE=1` builds through sysbuild into `NAME[-board]-release`. | Firmware updates from a phone. With `CONFIG_MCUMGR_TRANSPORT_BT_DYNAMIC_SVC_REGISTRATION=y` (on by default), Nordic's leftover from its old separate DFU mode would have removed the update service at every start-up. |
| `broadcast_sink/overlay-broadcast_sink.conf` (name) | `CONFIG_BT_AUDIO_BROADCAST_NAME=""` (auto). Pin the user's TV with `"[LG] webOS TV OLED48C5PUA"`. | Out of the box it joins the broadcast it hears (DESIGN.md "Selling it"). |
| `src/modules/audio_pwm.[ch]`, `src/modules/pwm_dsp.[ch]` (new), `src/modules/CMakeLists.txt`, `src/modules/Kconfig` (PWM out, 2026-11-27) | `CONFIG_AURACASTSUB_PWM_OUT` (default y on `auracastsub_reva`, n elsewhere; needs `pwm20` enabled): `audio_pwm.c` is built instead of `audio_i2s.c` and implements the same API; `CONFIG_AURACASTSUB_PWM_RAMP_MS` (default 5). Section "PWM out (rev A)". | Rev A has no DAC (hw/auracast_sub.py, 2026-11-27). |
| `src/modules/audio_clock.[ch]` (PWM out) | In the PWM build the "audio clock" is the resampler ratio in ppm: `APLL_FREQ_CENTER` 1,000,000, range ±1 %, `AUDIO_CLOCK_FREQ_ADJ(t)` = -10 t (Nordic's 10 ppm per µs); `audio_clock_set()` calls `audio_pwm_ratio_set()`. HFXO handling unchanged. | Drift compensation keeps its states, signs and gain. |
| `src/modules/audio_sync_timer.c` (PWM out) | In the PWM build PWM20 `SEQSTARTED[0]` and `SEQSTARTED[1]` (both on one DPPI channel) capture the GRTC instead of I2S `FRAMESTART`. | Block times come from the PWM. |
| `src/audio/audio_datapath.c` (PWM out) | On an output underrun the PWM build hands the output `NULL` (no data) instead of a zeroed spare buffer; the test tone is mixed only into real blocks. | So the output can fade instead of stepping to zero. |
| `Kconfig.defaults` (PWM out) | `NRFX_I2S` only when `AURACASTSUB_PWM_OUT` is off. | No I2S on rev A. |
| `boards/auracastsub/auracastsub_reva/*`, `boards/auracastsub_reva_*_cpuapp.conf` (PWM out) | `i2s20`, its pinctrl and `xsmt-gpios` removed; `pwm20` on, pinctrl OUT0 = P1.06, OUT1 = P1.07 with `nordic,drive-mode = <NRF_DRIVE_S0S1>`; board yaml lists `pwm` instead of `i2s`. | Rev A's PWM output. |
| `broadcast_sink/main.c` (first rev C board, 2026-12-17) | `ext_adv_populate()` accepts `-ENOTSUP` from `bt_r_and_c_uuid_populate()`. | With the volume renderer removed that call has nothing to add; the error stopped the app at start-up (reboot loop every 6 s with the watchdog). |
| `src/bluetooth/bt_stream/broadcast/broadcast_sink.c` (SDU timestamps, 2026-12-17) | `sdu_ts_fix()`: every SDU's timestamp is rebuilt as (base + sequence number × SDU interval); one base for the BIG, set from a run of valid SDUs one ISO interval long, then kept up from every valid SDU. `syncable_cb()` logs the BIG's timing. Unchanged with one SDU per ISO interval. | The LG TV sends 3 SDUs of 10 ms per 30 ms ISO interval. The SoftDevice Controller then stamps an interval's SDUs with its three timestamps rotated by (16-bit sequence number mod 3), e.g. X+10, X+20, X ms for SDUs that are in sequence, and a lost SDU with (the one before + 10 ms). Nordic's datapath takes the stamps as the order of the frames: "sdu_ref_us not from consecutive frames" every interval, output overruns, never locked, 99 % CPU. The comment in the file has the measurements. |
| `src/audio/le_audio_rx.c` (reorder stage, 2026-12-17) | Frames wait in slots by timestamp (8) and go to the datapath one per frame period, in order: at once when both streams' data is there, otherwise 12 ms before they are played, with a missing stream marked bad or as an empty bad frame (a work item wakes up for it). Data that comes later is dropped. `data_rx_ts_us` is set to the timestamp. The queue to the datapath holds 3 more. Once a minute it logs SDUs, SDUs lost on air, frames passed on, incomplete, empty, too late. | Nordic's handler expects the two streams' frames for one timestamp one after the other. With 3 SDUs per interval a stream's 3 frames come together, 6 to 28 ms early, the streams in any order, and after a lost SDU the controller holds the next ones back. The datapath now gets every frame once, in order and in time, so its output and presentation delay stay locked through losses (10 minutes locked with up to 36 % of the SDUs lost in a minute). |
| `broadcast_sink/overlay-broadcast_sink.conf` (advertising, 2026-12-17) | `CONFIG_BLE_ACL_EXT_ADV_INT_MIN=0x640`, `..._MAX=0x780` (1 to 1.2 s; Nordic's default with broadcast is 30 to 40 ms). | Each advertising event takes the radio from the stream. Rev C at -75 dBm from the LG TV: 10.5 % of the SDUs lost over 13 minutes before, 1.3 % over 7 minutes after. A phone takes a few seconds longer to find the dongle. |
| `broadcast_sink/main.c`, `src/bluetooth/bt_stream/broadcast/broadcast_sink.[ch]` (PA sync lost, 2026-12-17) | A PA sync that times out while streams run is only noted (`pa_lost_while_streaming`; `broadcast_sink_pa_sync_lost()` makes the sink forget the freed sync): no rescan. The rescan by name is made when the streams stop (`LE_AUDIO_EVT_NOT_STREAMING` with the flag set, or `LE_AUDIO_EVT_SYNC_LOST` as before, which no longer deletes a PA sync that is already gone). Not streaming: rescan at once, as before. | A synced BIG does not need the PA sync (Zephyr's sink keeps it). The rescan brought a new PA sync, which replaced the sink and so stopped and restarted a BIG that was fine: 2 s of silence, seen twice in 25 minutes at -75 dBm. Tested on rev C by deleting the PA sync 25 s after each join: streams went on with no state change; then the BIG was lost too (2.5 s debugger halt): rescan, playing again in 3 s. Not tested: the broadcaster ending the BIG itself after the PA sync was lost. |
| `src/audio/audio_datapath.c` (drift lock, 2026-12-17) | In `DRIFT_STATE_LOCKED` a reading over the unlock limit (±32 us after the halving) no longer drops the lock: the clock is steered with the error held at the limit, and the lock is given up only after 20 such readings in a row (3 s, `DRIFT_OUT_OF_RANGE_CNT_MAX`). `err_us_calculate()` takes the 32-bit difference of the two times instead of widening each to 64 bits first. Counters for a debugger: `sub_drift_diag` (here), `sub_ts_diag` (`broadcast_sink.c`), `sub_pwm_diag` (`audio_pwm.c`). | First listening test on the KC62: dropouts of 1 to 2 s. Read from RAM on the release build: the drift lock was lost up to 8 times in 2 minutes (then not once in 35 minutes), each time on ONE reading where the output block time stood about 0.24 ms off (190 to 310 us) against the frame timestamps; Nordic's code then mutes until drift and presentation lock are back (0.6 to 2 s). The rebuilt SDU timestamps did not move (base within 3 us, no step over 10 us). Cause: the next row. Tested by shifting the output 0.21 ms through the debugger (centre frequency +800 ppm for 300 ms): lock held, never muted, error back within the limit in 0.75 s (105, 85, 65, 45, 24, 11 us). The 64-bit widening was wrong by 2^32 (296 us after the modulo) whenever the two times straddle the microsecond clock's wrap, every 71.6 minutes: not seen, found by reading. |
| `src/modules/audio_sync_timer.c` (GRTC kept active, 2026-12-17) | `audio_sync_timer_init()` calls `nrfx_grtc_active_request_set(true)` and sets the KEEPRUNNING request: the SYSCOUNTER stays in its 1 MHz mode whether the CPU is awake or idle. | The cause of the dropouts. Zephyr's driver keeps the SYSCOUNTER active only while the CPU is awake (`CONFIG_NRF_GRTC_TIMER_AUTO_KEEP_ALIVE`). When the CPU idles between interrupts the counter falls back to the 32.768 kHz clock, and the capture of a PWM buffer start is then off by a tick (30.5 us) or lands about 0.25 ms late. Measured with `sub_pwm_diag` on the release build: buffer starts 977, 1038 or 250 us apart instead of 1008, in half of all buffers for two minutes (163 out-of-range drift readings in that time, all ridden through by the row above); in other runs not once in 20 minutes, so it depends on how much the CPU idles. With the request set: 75 s with every buffer start 1008 us apart (1009 once every 131 ms, the counter's steady 2^-17 rate offset against the PWM clock), no out-of-range reading. The debug build was never caught at it. |
| `src/audio/audio_datapath.[ch]`, `src/modules/sub_cfg.[ch]` (new), `src/modules/sub_reset.c`, `src/modules/Kconfig`, `src/modules/CMakeLists.txt` (delay trim, 2026-12-17) | Frames are played at the broadcast's presentation delay plus a trim (`pres_dly_eff_us()`; negative = earlier), kept between 25 ms (or the broadcast's own delay, if shorter) and `CONFIG_AUDIO_MAX_PRES_DLY_US`. `audio_datapath_pres_delay_us_get()` returns that delay, so the reorder stage's deadline in `le_audio_rx.c` follows it with no change there. `audio_datapath_pres_trim_us_set()` sets the trim; the datapath thread then starts presentation compensation again (muted for about 0.5 s). `CONFIG_AURACASTSUB_DELAY_TRIM_MS` (-15 to 20, default 0) is the value at power-up. `CONFIG_AURACASTSUB_CFG` (default y) adds a GATT service with one read/write characteristic, one signed byte in ms, kept as settings key `subcfg/trim` and deleted by the three-power-up reset. | First listening test on the KC62: the sub is slightly late against the Sonos Beam, enough to hear. Adding delay cannot fix a late sub, so the dongle must be able to play earlier than the presentation delay. Section "Delay". Release +936 bytes. On the board (2026-12-17) the trim itself works, set through the debugger; the Bluetooth write and the stored value are not tested. |
| `src/audio/audio_datapath.[ch]`, `src/audio/le_audio_rx.c`, `src/modules/sub_out.[ch]`, `src/modules/sub_cfg.c`, `src/modules/Kconfig` (minimum delay, 2026-12-18) | Frames are played at the dongle's own minimum delay plus the trim, and no longer at the broadcast's presentation delay, which is still stored but unused: `pres_dly_eff_us()` = `sub_dly_min_us` + `sub_pres_trim_us`, signed, -10 to 60 ms against the timestamp. `CONFIG_AURACASTSUB_DELAY_MIN_US` (-10000 to 40000, default 2500) and `CONFIG_AURACASTSUB_DECODE_MARGIN_US` (3000 to 15000, default 8000; replaces `REORDER_DECODE_MARGIN_US` = 12 ms). `reorder_late_limit_us()` = delay - margin, so a frame is passed on 5.5 ms before its timestamp at the latest, with the channels that have come. `sub_out_mono_sum()` takes a fourth argument, the channels without data: with one missing it plays the other alone (cross-faded over 2.7 ms) instead of averaging in the concealed one. `audio_datapath_sub_delay_us_get()` is new; `audio_datapath_pres_delay_us_get()` returns the broadcast's value again. The trim now only adds delay: `CONFIG_AURACASTSUB_DELAY_TRIM_MS` and the Bluetooth byte are 0 to 45 ms (this replaces the -15 to +20 of the row above). In RAM for the debugger: `sub_dly_diag` (decode time, spare time per frame), `sub_arr_diag` (SDU arrival times against the timestamp); `sub_dly_min_us` and `sub_decode_margin_us` are volatile globals the debugger can change on a running board (then write 1 to `sub_pres_trim_changed`). | User, 2026-12-18: "aim for minimum delay similar to the KW1 dongle", then "make it closest to 0, maybe by decoding when only one of the packets is heard". Section "Delay" has the measurements. Release +688 bytes, RAM +520. On the board since 2026-12-18 (build in `build/sink-auracastsub_reva_nrf54l10-release-mindelay`): plays at 2.49 ms, locked. Listened to on the KC62 the same night: "It's working well now!" (user). |
| `src/modules/sub_cfg.[ch]`, `src/bluetooth/bt_management/scanning/bt_mgmt_scan_for_broadcast.c`, `bt_mgmt.h`, `include/zbus_common.h`, `broadcast_sink/main.c`, `src/bluetooth/bt_stream/broadcast/broadcast_sink.[ch]` (broadcast list and password, 2026-12-18) | Two more characteristics on the dongle's own service: `5ab70003-...` (read: the broadcasts heard; write: a number to join one, 0 to forget and rescan) and `5ab70004-...` (the password for encrypted broadcasts, kept in flash as `subcfg/code`). Every named broadcast a scan hears is noted (up to 6, encrypted ones too). A pick sets the saved name and publishes the new event `BT_MGMT_SUB_REJOIN`; main.c leaves the current broadcast and scans for the name. `syncable_cb` uses the stored password for an encrypted BIG when no assistant sent a code. | Android lets no ordinary app use the assistant service, and many phones have no assistant of their own (section "Choosing the broadcast from a phone"). |
| `src/audio/le_audio_rx.c`, `audio_datapath.[ch]`, `src/modules/sub_cfg.[ch]`, `Kconfig`, `bt_mgmt_scan_for_broadcast.c`, `advertising/bt_mgmt_adv.c` (self-adjusting delay; no directed advertising, 2026-12-18) | The reorder stage counts frames passed on with no audio that more delay would have saved and raises an automatic part of the delay (at most `CONFIG_AURACASTSUB_DELAY_AUTO_MAX_MS`), stored as `subcfg/auto` and cleared when the saved broadcast changes. `CONFIG_AURACASTSUB_ADV_UNDIRECTED` skips Nordic's directed advertising to a bonded phone. | User: "Can't the board figure it out for each source?". After a bonded phone disconnected, directed advertising never ended and the broadcast suffered until a restart (section "Choosing the broadcast from a phone"). |
| `src/modules/sub_health.c` (new), `src/audio/audio_datapath.[ch]`, `le_audio_rx.[ch]`, `sub_cfg.[ch]`, `bt_mgmt_scan_for_broadcast.c`, `bt_mgmt.h`, `src/modules/CMakeLists.txt`, `Kconfig` (self-recovery, 2026-12-18) | The play time is checked every frame while locked and set again when off. The automatic delay falls back to 0 while playing. A health check every 10 s rescans when nothing is under way and restarts the chip when the output starves while packets arrive (`CONFIG_AURACASTSUB_HEALTH`). | User: "make everything self-recovering in steady state" (section "Self-recovery in steady state"). |
| `bt_mgmt_scan_for_broadcast.c`, `bt_mgmt.h`, `broadcast_sink/main.c`, `src/modules/Kconfig` (fallback, 2026-12-18) | The last four broadcasts that played are kept (`sub/known`). When the saved one is not heard for 20 s, a known one is joined; the saved name stays (`CONFIG_AURACASTSUB_FALLBACK_WAIT_S`). | User: join another when the saved one is not heard, without a reset (section "Falling back to a broadcast played before"). |

## Rev A board (2026-11-26)

A board definition of its own, `boards/auracastsub/auracastsub_reva` (found through `BOARD_ROOT` in
`CMakeLists.txt`), for `auracastsub_reva/nrf54l10/cpuapp` and the drop-in `auracastsub_reva/nrf54l15/cpuapp`:

```sh
BOARD=auracastsub_reva/nrf54l10/cpuapp sh firmware/build.sh sink   # output build/sink-auracastsub_reva_nrf54l10
```

| What | Rev A |
|---|---|
| Audio out (2026-11-27) | PWM20: PWM_A = OUT0 on P1.06 (pin 7), PWM_B = OUT1 on P1.07 (pin 8), each into 4.7k + 10 nF and the LM358 difference amplifier. Standard drive: set explicitly in the pinctrl (`nordic,drive-mode = <NRF_DRIVE_S0S1>`, which is also the SoC default), so the edges stay slow near the radio (Nordic's advice for toggling GPIOs; the raw PWM runs about 6 mm on B.Cu near the RF area before its RC). Section "PWM out (rev A)". |
| Free pins | P1.05 (the old DAC XSMT) and P1.08 (the old I2S SCK): not connected any more |
| Status LED | D1 white, P2.00 (pin 11) through R8 220 ohm, high = on: `led0`, and the app's `led_sync_status` (on while locked; since 2026-12-18 it fades up and down while nothing plays, `CONFIG_AURACASTSUB_LED_BREATHE`, section "Breathing LED") |
| Watchdog | wdt31 (`watchdog0`) |
| Crystals | 32 MHz X201632MKB4SI (CL 8 pF); the 32.768 kHz SC-20S (CL 9 pF) is **not fitted since routed v4 (2026-11-26)**: `&lfxo` is disabled and `CONFIG_CLOCK_CONTROL_NRF_K32SRC_SYNTH=y` makes the 32 kHz clock from the 32 MHz crystal. Both were Nordic's config 1 reference parts. Internal load caps 15000 / 17000 fF: the setting is the capacitor on each pin (about 2 CL minus stray), as on Nordic's DK. A first version set the CL values (8000 / 9000), which would have run both crystals fast; the board session caught it. Not measured. |
| Power | DC/DC on (L1 4.7 uH), Nordic's QFN48 circuit configuration 1 |
| Debug | SWD on J2 (five locking holes, no part: push a loose 1x5 header in; `fw/pi_swd/`); no UART, so logs and the shell go over RTT |
| TX power | `CONFIG_BT_CTLR_TX_PWR_0=y` in `boards/auracastsub_reva_nrf54l1*_cpuapp.conf` since 2026-12-19: 0 dBm, Nordic's default. It was `..._MINUS_8` from 2026-11-26 ("rev A's matching network runs on fee-free near values with the 0.3 pF harmonic trim empty, so it transmits low"); at -8 dBm a phone had to be right next to the sub to see the dongle (section "Update over Bluetooth, 0 dBm, version 0.1.0"). It transmits only to a phone |
| Buttons | none |
| Not used yet | VIN sense P1.04/AIN0 (100k over 47k from 6 V, 10 nF) |

Pin map from the board session, final on 2026-11-26 (`hardware/auracast_sub.py`); the routed PCB still has
the older map and is being redone.

Builds clean (2026-11-26, the I2S version, never run): nRF54L10 debug 572 KB flash / 147 KB RAM, release
418 KB / 131 KB; nRF54L15 debug 572 KB / 147 KB. (Load caps since corrected to 15 / 17 pF per pin.) The PWM
version's sizes are in "PWM out (rev A)".

App-level files for it: `boards/auracastsub_reva_<soc>_cpuapp.conf` (UART console and UART logging
off, logs to the RTT shell, `CONFIG_NRFX_GPPI`) and `.overlay` (the app's `audioleds` with only the
sync LED, and an empty `buttons` node).

## PWM out (rev A, 2026-11-27)

The PCM5102A is gone (hw/auracast_sub.py "audio out: PWM + LM358"). On the board, PWM_A and PWM_B each go
through 4.7k + 10 nF into an LM358 difference amplifier: out = 0.68 (A - B) + 2.40 V, with a 1.6 kHz pole.
Then 470R + 100 nF and the DC-blocking capacitor to the sub. A worst-case LM358 on 6 V swings +1.90 / -1.80 V around
that bias: 4.3 V at the top (onsemi: VOH = VCC - 1.7 V min), and at the bottom only while the 2.2k pull-down
R18 keeps it sourcing (it sinks only tens of µA near ground), about 0.6 V into a 10k sub input. So full scale
is ±1.45 V (1.03 V rms) and the clamp ±1.50 V (review of routed v8, 2026-11-27; before that 2.02 V, which
did not fit, and a short-lived 2.18 V bias that clipped at the bottom instead).
None of this has run on hardware.

**Kconfig:**
- `CONFIG_AURACASTSUB_PWM_OUT` (src/modules/Kconfig) is on by default for `auracastsub_reva` and off for every
  other board. The DK build therefore keeps I2S, the PCM5102A and XSMT.
- With it on, CMake builds `src/modules/audio_pwm.c` + `pwm_dsp.c` instead of `audio_i2s.c`.
- `CONFIG_AURACASTSUB_PWM_RAMP_MS` (1-20, default 5) sets the mute ramp.
- Zephyr's PWM driver stays off (`CONFIG_PWM` unset): `audio_pwm.c` drives PWM20 through the nrfx HAL.

**Files:**
- `audio_pwm.c`: the hardware and datapath glue. It implements `audio_i2s.h`: `audio_i2s_init`, `_start`,
  `_set_next_buf`, `_stop`, `_blk_comp_cb_register`, and the block-complete callback with `frame_start_ts`.
- `pwm_dsp.c`: the signal processing, in plain C with no Zephyr calls. The host test builds it unchanged.
- `audio_pwm.h`: adds `audio_pwm_mute()` (called from `sub_out_mute()`) and `audio_pwm_ratio_set()` (called
  from `audio_clock_set()`).
- `audio_datapath.c`: two small changes only (the underrun and the test tone, below).

**PWM20 settings:**
- 16 MHz, up-down counter, COUNTERTOP **126** (not 125): 252 ticks = 15.75 µs per period, so **63,492 Hz**.
  125 would give exactly 64 kHz, but it has no middle compare value, so with A + B = TOP silence could not
  be two identical waveforms.
- EasyDMA decoder in Individual load mode: four halfwords per period (channels 2 and 3 have no pins).
  REFRESH 0.
- Two sequence buffers of 64 periods each (1.008 ms, 512 bytes), played back to back. LOOP = 65535 with the
  LOOPSDONE -> SEQ[0].START short, so playback never ends.
- The `SEQSTARTED[n]` interrupt refills the other buffer, which plays next. The deadline is one buffer (1 ms).
- Both channels set the polarity bit (bit 15: first edge falling, duty = compare / 126), so both pulses are
  centred on the same instant of the period.

**Modulation (BD):**
- Channel A's compare value is 63 + q and channel B's is 63 - q. A has duty d, B has duty 1 - d, and A - B
  averages 2q/126 × VDD.
- At q = 0 both pins carry the same 50 % waveform. The carrier and any ripple on the 3.3 V rail then cancel
  in the difference amplifier, up to its resistor matching. That includes the radio's bursts at the broadcast
  interval (33 Hz on the LG TV).
- The difference signal's carrier sits at 2 × 63.5 kHz.
- Polarity: a positive sample gives q > 0, so A runs above 50 % and the output rises above its bias. A drives
  the amplifier's non-inverting side (hw/auracast_sub.py R11), so the output is not inverted.

**Signal chain** (pwm_dsp.c). For each 48 kHz input sample:
1. Mono: (L+R)/2 of the datapath's 16-bit stereo block (24 frames = 0.5 ms). sub_out.c has already made both
   channels the sum.
2. Source select (see "Underruns and stop").
3. Mute gain (a smoothstep ramp).
4. 2nd-order Butterworth low-pass at **300 Hz**, Q30 fixed point, DC gain exactly 1. It is -0.78 dB at
   200 Hz, -21 dB at 1 kHz and -40 dB at 3 kHz, which keeps interpolation images and LC3 artefacts out.

For each PWM period:
1. **Linear interpolation** at the ratio: 0.756 input samples per period × ratio.
2. Scale: int16 full scale = 40.75 levels (about 1.45 V peak at the LM358's output; 55.125 until 2026-11-27).
3. **Clamp at 42.1 levels (about 1.50 V)**, inside the LM358's worst-case swing (1.80 V below the bias, 1.90 above).
4. **2nd-order error-feedback noise shaper**, NTF (1 - z^-1)^2: q = u + e - 2e1 + e2, rounded to an integer.

With the clamp, the quantiser input stays within ±58.2 levels. It never saturates, and the error stays within
half a level, so the shaper is stable for any input and no state can run away.

**Mute and silence:**
- Mute ramps the gain to 0 over `CONFIG_AURACASTSUB_PWM_RAMP_MS` (smoothstep: zero slope at both ends). The
  gain sits before the low-pass, so A - B never steps.
- When it is used: while presentation compensation is not LOCKED (the datapath's existing calls, now
  `sub_out_mute()` -> `audio_pwm_mute()`), at start-up, and at stop.
- After 16 ms of exact zeros into the low-pass, every filter and shaper state is cleared. Silence is then
  exactly A = B = 50 % in every period, with no idle pattern from the shaper.
- The PWM runs from power-up to power-down. At init both pins ramp together from 0 % to 50 % over 254 ms
  (a common-mode soft start, A = B throughout). After that, start and stop only switch the input on and off,
  so no pin ever jumps.

**Underruns and stop:**
- When the datapath has no block (FIFO empty), it now hands the output `NULL` instead of a zeroed spare
  buffer. `audio_i2s_stop()` drops the current block at once.
- In both cases pwm_dsp plays its last samples backwards (..., x[n-2], x[n-1], x[n-1], x[n-2], ...), so the
  waveform stays continuous while the gain ramps to 0. Then it stays silent.
- Data is taken back only once the gain is at 0, and it fades in.
- An underrun's released "block" goes back to the datapath as a dummy pointer, because the datapath treats a
  `NULL` release as fatal.

**Drift compensation:**
- `audio_clock_set(freq)` sets the resampler ratio to freq / 1,000,000, clamped to ±1 %.
- A higher value consumes input faster, as a faster I2S clock would. So `audio_datapath.c`'s states (CALIB,
  OFFSET, LOCKED), signs and gain stay unchanged: 10 ppm per µs, where one step is now 1 ppm.
- A new ratio takes effect from the next PWM period. The interpolation stays phase-continuous, so a ratio
  step cannot click.
- The PWM itself runs at a fixed rate from the 32 MHz crystal.

**Timing (`frame_start_ts`):**
- SEQSTARTED[0] and [1] capture the GRTC over DPPI (audio_sync_timer.c), as I2S FRAMESTART did.
- In the SEQSTARTED interrupt, `audio_pwm.c` takes the capture + 1008 µs as the start of the buffer being
  filled.
- When the resampler takes the first sample of a new block (at period j, fraction µ), the block's time is:
  - that start + (j + (1 - µ)/step + 1/2) × 15.75 µs (each period's waveform is symmetric about its centre),
  - + the low-pass's group delay at 50 Hz (770 µs),
  - + the analog path's group delay at 50 Hz (179 µs).

  So the time is when the block reaches the board's output.
- The datapath gets that time in the block-complete callback. The PWM interrupt calls it at each block
  boundary, two blocks per fill, the way the I2S interrupt did.
- These are future times (the buffer plays about 1 ms later). That does not matter: the datapath only uses
  differences and the 500 µs grid.

**Test (on the PC, no hardware):** `sh firmware/sink/test/pwm/run.sh`. It needs gcc, or WSL's gcc on
this PC, and takes about 2 s.
- It compiles pwm_dsp.c unchanged and drives it the way `audio_pwm.c` does.
- The PWM waveforms (16 MHz ticks) go through an exact state-space model of the board's analog path: matched
  parts, C32/R7 not modelled.

Results, 2026-11-27: every check passes.

| Check | Result |
|---|---|
| Silence: zeros in, with mute/unmute, underruns, ratio ±1 %, stop/start and the soft start | A == B in all 44,416 periods; output 9e-14 V |
| 40 Hz at -1 dBFS, band 0-200 Hz, re full scale | SNR 132.1 dB at the 40.75-level full scale (138.9 at the old 55.125). SINAD 121.3 dB, set by the 16-bit test signal's own harmonics. Largest spur -148.6 dB |
| 40 Hz at -60 dBFS (idle tones) | In-band noise -138.2 dBFS, largest spur -153.2 dBFS |
| 33 Hz ripple, ±5 mV on the 3.3 V rail | Silence: nothing reaches the output. With -1 dBFS 40 Hz: sidebands 62.4 dB below the tone (VDD × signal, inherent in a PWM DAC run from the rail) |
| Mute/unmute, ratio steps (+0.1 %, -1 %, +1 %, back), underruns (0.5 ms, 20 ms), stop/start, all with -1 dBFS 40 Hz | Largest per-sample step into the low-pass 0.69 % of the tone amplitude (steady sine 0.52 %, bound 1.17 %). Resampler = double-precision reference within -129 dB. In-band output error -127 to -131 dBFS in every event window; a single wrong PWM value of one level would show at about -75 dBFS |
| Reported block time vs. the analog output's zero crossings (50 Hz) | -13.0 µs at ratio 1, -13.4 µs at 1.0005; expected -13.1, because a sine shows phase delay and the firmware reports group delay |
| Headroom: full-scale square wave, noise, 150 Hz sine | Max \|q\| 44 of 63, shaper error ≤ 0.5 level, the clamp works on the square wave, peak out 1.501 V (< 1.80 V, the worst-case LM358 swing) |
| Delay constants vs. the models | Low-pass 770.4 µs (firmware 770), analog 178.9 µs (firmware 179) |

**CPU** (estimated from the debug build's code, not measured):
- LTO inlines the DSP into the PWM interrupt (1,440 bytes).
- Per PWM period about 48 instructions, plus about 72 per input sample, plus a 64-bit division and the
  datapath's callback per block. That is about 4.4 M + 4.8 M + 1 M cycles per second.
- Total: roughly **10 M cycles/s, about 8 % of the 128 MHz CPU** while playing. In silence it drops to about
  3-4 %, because the states are zero and the arithmetic is skipped.
- Each interrupt fills 1 ms in about 80 µs.
- The firmware logs the real figure once a minute at INF level: "PWM out: late N, max fill N us, no-data
  blocks, clamped".

**Sizes:** built clean 2026-11-27 (bytes; never run). The comparison column is the I2S version from 2026-11-26's
logs.

| Build | Flash | RAM | I2S version |
|---|---|---|---|
| Rev A nRF54L10 debug (`prj.conf`) | 575,292 (55.5 % of 1012 KB) | 148,460 (75.5 % of 192 KB) | 576,052 / 147,292 |
| Rev A nRF54L10 `RELEASE=1` (MCUboot + updates) | app 431,912 (95.0 % of the 454,512 slot, 22.6 KB free); MCUboot 39,820 | app 149,980 (76.3 %) | 431,536 / 148,764; MCUboot 39,804 |
| Rev A nRF54L15 debug | 575,388 (36.9 % of 1524 KB) | 148,340 (56.6 % of 256 KB) | 575,748 / 147,156 |
| DK, nRF54L10 debug (still I2S) | 598,500 (57.8 %) | 148,964 (75.8 %) | 598,564 / 148,964 |

The PWM output costs about 1.2 KB of RAM: the two 512-byte sequence buffers plus the DSP's state, which
includes 484 bytes of mirror history at the 5 ms ramp. Flash went down slightly, since the I2S driver is
gone. The DK build is unchanged apart from two log strings.

**Not verified (no hardware):**
- That SEQSTARTED[n] marks the start of the sequence's first period. Also that the LOOPSDONE ->
  SEQ[0].START restart (every 131 s) runs on without a gap. If it slips a period, the next capture corrects
  the times, and a one-sample glitch would be inaudible.
- That compare values load at the start of each up-down period, so both channels' pulses are symmetric about
  the same instant. This is the nRF52 PWM's behaviour; the nRF54L documentation describes the same counter.
- That PWM20 can drive P1.06 / P1.07. Supporting evidence:
  - the devicetree puts PWM20 (0x500D2000) in the same PERI region as GPIO P1 (0x500D8200), I2S20 and DPPIC20;
  - Nordic's own nRF54L15 DK board uses `pwm20` on P1.10;
  - PWM does not need clock pins: the DK's P1.10 is not one either (the QFN48's P1 clock pins are P1.03,
    P1.04, P1.08, P1.11 and P1.12, section "Pins and the other firmware").

  Not checked against the nRF54L10 datasheet's pin table itself, which is not in the SDK.
- The DPPI attach of SEQSTARTED[1] to SEQSTARTED[0]'s channel (`nrfx_gppi_ep_attach`), and the GRTC capture.
- The analog path. The model has matched parts and an ideal op-amp. Real mismatch (1 % resistors, the 10 nF
  capacitors' tolerance) lets some common mode through, about 32 dB down (hw/auracast_sub.py).
- The CPU figure, which is estimated from instruction counts.

## Updates over Bluetooth (2026-11-26)

Release builds only. A debug image (about 576 KB) is bigger than an update slot (456 KB on the
nRF54L10's default layout), so debug builds have no boot loader.

```sh
RELEASE=1 BOARD=auracastsub_reva/nrf54l10/cpuapp sh firmware/build.sh sink
# output build/sink-auracastsub_reva_nrf54l10-release:
#   mcuboot/zephyr/zephyr.hex + sink/zephyr/zephyr.signed.hex   flash both over SWD
#   (no merged.hex: this SDK only makes one with the partition manager, which is off)
#   dfu_application.zip   the signed update, for nRF Connect Device Manager or our app
```

- **How:** `sysbuild_release.conf` adds MCUboot (swap using move, ED25519 signatures);
  `prj_release.conf` adds `CONFIG_NCS_SAMPLE_MCUMGR_BT_OTA_DFU` (MCUmgr SMP over Bluetooth: image and
  OS groups). A phone connects to the same advertising the broadcast assistant uses.
- **Runs on rev C (2026-12-17):** MCUboot + the signed app flashed over SWD from the Pi (both hex files
  with `program ... verify`; a debug image is larger than slot 0, so its tail in slot 1, 0x82000 to
  0x90000, was first overwritten with 0xFF: `reset halt; flash fillb 0x82000 0xff 0xE000`). MCUboot
  starts the app, it joins the LG TV and plays. No log in this build, so read from RAM with OpenOCD
  while it ran, every 30 s for 5 minutes: presentation and drift state LOCKED, not muted, 100 frames
  a second passed on, 1 of 60,006 SDUs lost, 0 late, 0 queue overruns, PWM late 0. A phone (nRF
  Connect) sees the advertising: "AuracastSub", extended, UUIDs 0xFE58 0x184F 0x1850, at -92 dBm
  where it sees the TV's broadcast at -73 dBm (transmit power is -8 dBm, section "Rev A board").
  Not tested then: an update over Bluetooth, a phone connecting (both done since: 2026-12-18 and
  2026-12-19, sections below).
- **Fits, but not by much** (app now 449.3 KB, 98.8 % of the slot, 5.3 KB free, with the
  minimum delay, the broadcast list and password and the self-adjusting delay, 2026-12-18; the
  list and password cost 1.9 KB, the self-adjusting delay 0.5 KB, the self-recovery 0.8 KB, the fallback to a known broadcast 0.9 KB, the breathing LED 0.7 KB; `build/sink-auracastsub_reva_nrf54l10-release` still holds the build before
  both, the current one is in `...-release-mindelay`):

  | Release with updates | App (slot 454.5 KB) | App RAM | MCUboot (62 KB) |
  |---|---|---|---|
  | Rev A nRF54L10 (PWM out, 2026-11-27) | 431.9 KB (95.0%), 22.6 KB free | 150 KB (76%) | 39.8 KB |
  | DK | 447.2 KB (98.4%), 7 KB free | 149 KB (76%) | 40.5 KB |

  The update service added about 13 KB of flash and 18 KB of RAM. If features outgrow the slot:
  drop CSIP (not needed for one dongle), trim logging further, or fit the nRF54L15 (bigger slots).
- **Signing key: our own since 2026-11-26** (ED25519), passed in by `build.sh`; published in this
  repository since 2026-12-19 (`firmware/keys/`, README "Build"), so that anyone's build installs
  on a sold unit. Checked: `imgtool verify` accepts the release image
  with it and rejects it with MCUboot's default key, and the MCUboot binary carries our public
  key, not the default one.
- **Before shipping:**
  - Who may update: SMP over Bluetooth needs no pairing as built. MCUboot only boots images signed
    with our key, which is public since 2026-12-19, so anyone nearby with this repository can
    update a unit, upload or reset. Consider requiring an encrypted,
    bonded link for SMP.
  - The delay trim (section "Delay") can also be written by anyone nearby without pairing.
- **Not tested:** an update end to end (upload, swap, confirm), and how a swap behaves with the
  watchdog on.

## Delay

**Since 2026-12-18 the dongle plays every frame 2.5 ms after its timestamp, on whichever channel
has come, and no longer at the broadcast's presentation delay** (40 ms on the LG TV). The aim is the smallest delay, like KEF's KW1 receiver; a first
version played 15 ms after the timestamp, and decoding as soon as one of the two channel packets
is heard brought that down. 2.5 ms is the
measured floor of this firmware on rev C with the LG TV at its 24 kHz setting (below). Listened to
on the KC62 with the Sonos Beam the same night (2026-12-18: in sync), trim
at 0.

History: until 2026-12-17 the firmware played at the presentation delay. At the first listening test the sub was slightly late
against the Sonos Beam (2026-12-17), and a delay trim around the presentation delay was added
that day (-15 to +20 ms, default 0). The TV's 24 kHz setting did not change the presentation delay
(40,000 us read from the board, 2026-12-18).

The BASE's presentation delay is still read and stored (`audio_datapath_pres_delay_us_set()` from
`broadcast_sink/main.c`, accepted range 10-60 ms), but only `pres_dly_eff_us()` in
`audio_datapath.c` sets the timing: `sub_dly_min_us` + `sub_pres_trim_us`, between -10 ms and
`CONFIG_AUDIO_MAX_PRES_DLY_US` (60 ms, which sizes the output FIFO).

**Where the lateness came from** (analysis of 2026-12-17 at the 40 ms presentation delay, nothing
measured with a microphone):

| Stage | ms | How sure |
|---|---|---|
| Rebuilt SDU timestamp against the spec's reference (BIG anchor + BIG_Sync_Delay, + 10 ms per later SDU of the interval; Core Vol 6 Part G 3.2.2) | 0 (±0.5) | Indirect: the interval's first SDU arrives 10 ms before its timestamp, and BIG_Sync_Delay cannot be under 10.54 ms for this BIG (2 BIS, 9 subevents, 100 bytes, 2M). An error of a whole SDU interval would show as 0 or 20 ms. |
| Board output against the timestamp | 39.0 to 39.5, target 40.0 | `current_pres_dly_us` read from RAM. Includes the PWM half period, the 300 Hz low-pass (0.77 ms) and the analog path (0.18 ms). Once LOCKED the datapath does not measure again, so a 0.5 ms slip stays; cause not traced. |
| LC3: a decoded frame's content is 2.5 ms behind the frame boundary | + 2.5 | Property of the codec, the same in every sink |
| KC62 DSP | + 0.4 | KEF staff forum post, no method given |
| KC62 crossover low-pass, MANUAL mode | about + 3 to + 9 | Calculated for 24 dB/octave at 140 to 50 Hz; the slope was not checked and nobody has published a measurement |
| TV: sound into the encoder until the dongle's output | at least 83 | Calculated: 12.5 (LC3) + 30.5 (transport: BIG_Sync_Delay + ISO interval - SDU interval) + 40 |
| TV: how far it delays eARC to match its broadcast | unknown | No LG documentation; LG has no delay setting for Bluetooth output |
| Sonos Beam, eARC in to sound | about 30 | A community post; Sonos publishes no figure |

So the dongle plays where the Bluetooth timing says, and the offset is set by the TV, the soundbar
and the sub. It differs per setup, hence a setting and not a constant.

**What sets the minimum.** A frame's timestamp is the end of the BIG event that carries it, after
the last repeat of every frame of the ISO interval. So "delay 0" is not the earliest possible: the
delay is a choice of how many of the TV's packets to wait for, plus the time to decode.
- The TV sends each of an interval's three frames three times on each of its two channels. Only
  the first frame of each interval is short of time: the second and third have every copy in at
  least 10 and 20 ms earlier.
- The reorder stage (`le_audio_rx.c`) passes a frame to the decoder `sub_decode_margin_us` before
  it is played, with the channels that have come by then; a frame with both channels goes at once.
- One channel is enough: the sub gets mono, so `sub_out_mono_sum()` takes the channel
  that came when the other is missing, and (L+R)/2 when both are there. The change between the two
  is spread over 2.7 ms. Until now a missing channel was concealed by the decoder and averaged in.

**Measured on rev C, 2026-12-18** (LG TV at 24 kHz, release build, read over SWD without halting):

When the first frame of an interval arrives, against its timestamp (`sub_arr_diag`, 60 s):

| Copy | Channel 0 | Channel 1 | Share of frames that needed it |
|---|---|---|---|
| 1st | 9 to 10 ms before | 9 to 10 ms before | 83 % / 85 % |
| 2nd | 6 to 7 ms before | 5 to 6 ms before | 14 % / 13 % |
| 3rd | 2 to 3 ms before | 2 to 3 ms before | 2.7 % / 1.6 % |

- So the two channels are interleaved, the copies are 3.5 ms apart, and about one packet in six
  is lost on this link. After three copies 0.4 to 0.7 % of SDUs are still lost.
- The controller reported lost SDUs at the end of the BIG event: 72 of 78 before the first
  frame's timestamp, 4 within 1 ms after, 2 more than 8 ms after. (The reorder stage's older note,
  12 to 21 ms after the timestamp, did not show up in this run.)
- Decoding one frame (two channels at 24 kHz and the conversion to 48 kHz) takes 3.7 ms on
  average and 5.0 ms at most, wall clock.
- A frame must be in the output FIFO about 3.3 ms before it is played (two 1 ms PWM buffers,
  low-pass, analog path). When it is not, the output repeats a block and everything after it is
  0.5 ms later: the delay creeps up by itself until it holds.

Settings tried, about a minute each (delay and margin written on the running board):

| Delay set | Margin | Frame goes to the decoder | Delay measured | Frames from one channel | Empty frames | Result |
|---|---|---|---|---|---|---|
| 15 ms | 12 ms | 3 ms after the timestamp | 14,988 us | 6 of 13,393 | 2 | first version, 135 s, old averaging of a concealed channel |
| 2.0 ms | 8 ms | 6.0 ms before | 1,989 us | 326 of 5,955 | 25 | 0.2 ms too early for channel 1's second copy |
| **2.5 ms** | **8 ms** | **5.5 ms before** | **2,490 us** | 125 of 6,003 | 0 | holds; least spare time 3.45 ms |
| 1.5 ms | 7 ms | 5.5 ms before | 2,489 us | 71 of 6,000 | 1 | output ran dry, crept back to 2.5 ms |
| 0.5 ms | 6 ms | 5.5 ms before | 2,489 us | 120 of 6,000 | 3 | output ran dry, crept back to 2.5 ms |
| -1.0 ms | 8 ms | 9.0 ms before | -510 us | 494 of 6,000 | 46 | first copies only: a concealed 10 ms frame every 1.3 s |

- **2.5 ms / 8 ms are the values in the firmware** (`CONFIG_AURACASTSUB_DELAY_MIN_US`,
  `CONFIG_AURACASTSUB_DECODE_MARGIN_US`): the second copy of both channels is in, and the worst
  decode just fits. On the flashed builds: 200 s at 2,493 to 2,495 us with no new underrun,
  least spare time 3.47 ms, 6 empty frames of 19,590; then the final build for 85 s (until the
  board was unplugged for the listening test) at 2,490 us, least spare time 3.33 ms, 14 empty
  frames of 8,496 with 125 of 16,991 SDUs lost on air.
- **What 2.5 ms costs:** empty (concealed) frames came at 0 to 10 a minute across these runs,
  against about 1 a minute when every copy is waited for (2 in 135 s at 15 ms). They are frames
  whose first two copies were missed on both channels and whose third copy came after the
  deadline. A trim of 4 ms (byte `04`, delay 6.5 ms) moves the deadline behind the third copy.
- Playing on the first copy alone gets to 0.5 ms before the timestamp, 3 ms earlier, for 46
  concealed frames a minute on this link.
- **What would get lower without losing frames** (not built): the 8 ms is 5.0 ms of decoding plus
  3.3 ms of output lead. Decoding each channel as it arrives instead of both at the deadline would
  save about the decode time of one channel (roughly 2 ms); PWM buffers of 0.5 ms instead of 1 ms
  about 0.5 to 1 ms. Why a 24 kHz frame takes 1.9 ms per channel has not been looked at (the
  measurement is wall clock and includes the PWM interrupt's work). Replacing the sample rate
  converter by linear interpolation was tried and changed nothing (3.73 ms average), so it was
  taken out again.
- Not measured: a 48 kHz broadcast (decode time unknown; if it is longer, the delay creeps up
  by 0.5 ms steps to what holds), another TV, a better or worse link.

**The data for choosing**, all in RAM for the debugger (the release build has no log):
- `sub_arr_diag` (`le_audio_rx.c`): when SDUs come against their timestamps, one bin per ms, per
  channel (`good[2][40]`) and for SDUs reported lost (`lost[40]`). Bin 31 is "0 to 1 ms before
  the timestamp", bin 21 is 10 ms before, bins 32 to 39 are after it.
- `sub_dly_diag` (`audio_datapath.c`), 7 words: `delay_us` (signed), `frames`, `decode_max_us`,
  `slack_min_us` and `slack_last_us` (time between a frame reaching the output FIFO and its first
  sample being played), `slack_under_4ms`, `decode_sum_us` (divide by `frames` for the average).
- The reorder counters (`reorder` + 92, 7 words): frames passed on, with a channel missing, empty,
  pieces too late, queue overruns, SDUs, SDUs lost on air.
- `ctrl_blk.current_pres_dly_us`: the delay really played, signed; `ctrl_blk.out.total_blk_underruns`.
- To change a value on a running board: write `sub_dly_min_us` or `sub_decode_margin_us` (us,
  signed), then 1 to `sub_pres_trim_changed`; the output mutes for about 0.5 s and the
  `sub_dly_diag` counters start again.
- Addresses change with every build. For the build on the board (444,792 B) an OpenOCD Tcl file
  with them is in the sessions' notes folder, `snap_mindelay_444792.tcl` (`snap`, `arr`, `setdly`).

**Against the KW1.** KEF gives the KW1 under 17 ms from its transmitter's input to the sub. Here
the path before the dongle is the TV's: at least 43 ms from the TV's encoder input to a frame's
timestamp (LC3 12.5 ms + transport about 30.5 ms, calculated), then our 2.5 ms, then 2.5 ms of
codec lag: at least 48 ms, where 40 ms gave 86. Whether that is early enough against the Beam is
for the listening test; the TV's own timing of HDMI against the broadcast is unknown.

**The trim: added delay.** Delay in use = minimum + trim, for a setup where the minimum is too
early.
- At power-up: `CONFIG_AURACASTSUB_DELAY_TRIM_MS` (0 to 45, default 0), or the value stored in
  flash (`subcfg/trim`; a stored value outside 0 to 45 is ignored).
- From a phone, no app of ours: in nRF Connect connect to "AuracastSub", open service
  `5ab70001-6c1e-4f0a-9d53-a17c5e2b90d4` and write one byte to characteristic `5ab70002-...`
  (description "Added delay, ms"; since the self-adjusting delay "Added delay ms: set, automatic", and a read gives two bytes): `00` = none, `05` = 5 ms later, `26` = 38 ms later (about the
  TV's presentation delay), up to `2D` = 45 ms. Other values are refused. Reading gives the value
  in use.
- A write mutes the output for about half a second while the timing locks to the new value, and
  the value is stored. The three-power-up reset puts it back to the firmware's value.
- The dongle advertises once a second, at 0 dBm since 2026-12-19 (at -8 dBm before, a phone had to
  be right next to the sub).
- Android asks to pair on every first connection, because the dongle asks for an encrypted link.
  Accept within 30 s or the link drops (both sides give up on the pairing).

**Tested from a phone (2026-12-18).** Pixel 7 (Android 17, build CP3A.261005.002.A1), driven over
adb, against a second rev C board on the Pi (this build, no broadcast in range, so no audio).
- Android's Bluetooth settings list "AuracastSub" under "Pair new device", pair with it (LE
  Secure Connections, shown with a headset icon) and connect.
- nRF Connect 4.29.1 lists the services (the dongle's own, SMP, PACS, CSIS, CAS, BASS). Reading
  the characteristic gave `00`, its description "Added delay, ms".
- Writing `05`: the phone read back `05`; on the board `trim_ms` = 5 and `sub_pres_trim_us` =
  5,000.
- Writing `2E` (46, out of range): refused; the phone still read `05`.
- Board restarted over SWD: the stored value came back (5 and 5,000 in RAM; the phone read `05`
  after reconnecting). Written back to `00`, restarted again: 0.
- Signal: the phone measured the dongle at -68 to -72 dBm ("Read remote RSSI", four readings; the
  distance was not measured; they were close together). The link works at -8 dBm.
- Android's own "audio streams" page does not take the dongle on this phone: it says to first
  connect headphones that support LE Audio. This Pixel 7 runs no broadcast-assistant service (no
  `BassClientService`, no `bluetooth.profile.bap.broadcast.assist.enabled`), so the page cannot be
  judged here; it needs a phone that has the assistant.

- **No ordinary Android app can be the assistant.** nRF Connect on this phone, connected and
  bonded, could not read the Broadcast Receive State (0x2BC8), enable its notifications or write
  the Broadcast Audio Scan Control Point (0x2BC7): Android answered "Neither user 10025 nor
  current process has android.permission.BLUETOOTH_PRIVILEGED". That permission is for system apps
  only, so the block holds for every app from the Play Store, not only nRF Connect. The dongle's
  own service (`5ab70001-...`) is not blocked. So on a phone without the built-in assistant,
  choosing a broadcast from the phone needs a characteristic on our own service; the standard
  service cannot be reached.

**Not tested:** the three-power-up reset clearing the stored value (needs real power cycles; an SWD
reset does not count as one); the change of delay on a playing stream after a phone write (the
debugger write on the first board showed it); whether a connection costs the stream SDUs while it
is open; a write without pairing first (the phone was paired from Android's settings before nRF
Connect connected); anything longer than a few minutes at the new delay.

## Choosing the broadcast from a phone (2026-12-18)

For phones without a broadcast assistant, and since no Android app can be one (section "Delay",
phone test). Two characteristics on the dongle's own service `5ab70001-6c1e-4f0a-9d53-a17c5e2b90d4`,
used from nRF Connect like the delay byte:

- **Broadcasts, `5ab70003-...`** (description "Broadcasts: read list, write number").
  - Read: the named broadcasts the dongle has heard, as text, e.g.
    `1 -62 [LG] webOS TV OLED48C5PUA (chosen) | 2 -80 Kitchen (password)`: number, signal in dBm,
    name; "(password)" if the announcement says it is encrypted; "(chosen)" for the saved one.
    With nothing heard: `none heard yet`. Up to 6, in the order heard, so a number keeps its
    meaning. nRF Connect shows the text after the hex only if every byte is printable ASCII, so
    the entries are separated by " | " (a line feed gave hex only) and other bytes show as "?".
  - Write one byte: `01`..`06` joins that broadcast and saves its name (as after any join);
    `00` forgets the saved broadcast, clears the list and scans again as at the first power-up
    (3 s of listening, then the strongest open broadcast). The digit as text ("1") also works.
    A number that is not in the list is refused.
  - When the list is complete: at the first power-up and after `00`, because only then the scan
    listens for 3 s before joining. With a saved name the scan stops at the first packet of that
    name, so the list holds only what was heard before that.
- **Password, `5ab70004-...`** (description "Password (text, 4-16)").
  - Write the broadcast's password as text (in nRF Connect choose "TEXT (UTF-8)"), 4 to 16
    bytes. It is kept in flash and used for every encrypted broadcast. `00` as one byte deletes
    it. Reading gives `01` if one is stored, `00` if not, never the password.
  - The write needs an encrypted link, so the phone pairs first.
  - For an encrypted broadcast: write the password, then the broadcast's number. Auto-join still
    skips encrypted broadcasts, so an encrypted one is always picked by number. A wrong password
    ends in a MIC failure and the dongle tries again with each BIGInfo, so writing the right one
    is enough.
- The three-power-up reset deletes the password with the saved name and the delay.

**Tested (Pixel 7, nRF Connect 4.29.1, second rev C board on the Pi, release build 446,664 B):**
no broadcast was in range (TV off), so two entries were put into the board's list through the
debugger. From the phone: the list read as text over a long read (83 bytes); `03` refused; `02`
chose entry 2 (saved name on the board, "(chosen)" in the list); "1" as text chose entry 1;
password "pass1234" stored zero-padded and read back as `01`; "abc" refused; name and password
both kept over a restart; `00` forgot the name and cleared the list; password `00` deleted it,
also after a restart. The board kept scanning throughout.

**Tested over the air (2026-12-18, same board, phone and build; LG OLED48C5 broadcasting, first
open, then with the TV's authentication code set to 1111; the TV reaches this board at -71 to
-78 dBm).** The board is on the Pi with no sub attached, so "plays" below means the decoder's
frame count rises 100 a second with the output unmuted; nobody listened.
- With nothing saved the dongle joined the open broadcast by itself and played 53 s, until the
  code was set on the TV. It then held the periodic sync and stayed silent.
- The phone read the list from the real scan: `1 -71 [LG] webOS TV OLED48C5PUA (password)
  (chosen)`. The TV's announcement does mark the broadcast as encrypted.
- Password "1111" written as text: the dongle joined the encrypted broadcast by itself within
  seconds, with no pick needed (it was still synced to the saved name). The code is the text
  zero-padded to 16 bytes, which is what the LG TV uses.
- `01` while playing (the broadcast already chosen): nothing happens, the stream runs on with
  no packet lost in the next 10 s.
- `00` while playing: the stream stops, the name is forgotten, the scan runs; 6 s later the
  list shows the TV again from a fresh scan, "(password)", not chosen. Auto-join left it alone.
- Wrong password ("2222" stored, then `01`): periodic sync, no audio, output stays muted, for
  16 s watched. Writing "1111" then started the audio by itself within 10 s.
- Restart (debugger reset) with name and password saved: playing again about 3 s after the
  reset.
- Lost packets, of 6000 in 30 s: 1 with no phone connected (two 30 s windows: 0 and 2), 6 with
  the phone connected and idle, 2 while the phone read values the whole time, 9 in the 27 s
  around the phone connecting. One frame in 16,000 had both channels missing. Small samples at
  a weak signal; a phone connection costs at most a few packets.

**A second source (2026-12-18): an AliExpress Auracast transmitter with a Qualcomm chip**,
broadcasting open as "Auracast_006c", -73 to -78 dBm at the board on the Pi.
- After a power-up the list held both: `1 -78 Auracast_006c | 2 -80 [LG] webOS TV OLED48C5PUA
  (password) (chosen)`. `01` from the phone moved the board from the playing TV broadcast to
  the transmitter: saved name changed, playing within seconds, "(chosen)" moved in the list.
- Its BASE asks for 20 ms presentation delay (the TV: 40 ms); ignored as for the TV.
- Reception: 100 frames a second, drift and presentation locked, no frame with both channels
  missing in 80 s, 1 to 10 packets lost of 6000 per 30 s.
- **But 4 to 5 % of frames play from one channel only at the minimum delay.** Arrival times
  against the timestamp (sub_arr_diag, 20 s): most packets come 20 ms or more early; a packet
  that needs this transmitter's last repeat comes 5 to 6 ms before its timestamp on the first
  stream and only 1 to 2 ms before on the second (4.3 % of the second stream's packets at this
  signal). The frame is passed on 5.5 ms before its timestamp (2.5 ms delay, 8 ms margin), so
  the second stream's last repeat is dropped as late and the frame plays the first stream
  alone. With the delay byte at `06` (6 ms added, written from the phone while playing; the
  change took effect at once): 0 one-channel frames, 0 late, 0 lost in 3000 frames. Back at
  `00`: 146 of 3000. So this source wants about 6 ms added where the signal is weak; the TV's
  last repeat comes 2 to 3 ms before the timestamp and has the same limit in principle.
- Left: the board on the Pi is locked to "Auracast_006c", delay `00`, password 1111 still
  stored.

### The delay adjusts itself (2026-12-18, build 447,120 B)

The board works the delay out for each source, and one channel is enough: it plays after the
first packet. (The TV does send left and right as two streams, two packets a
frame; they come in the same radio burst.)
- Not from what the source announces: every source's last repeat ends just before the
  frame's timestamp (2 to 3 ms before on the TV, 1 to 3 ms on the transmitter's second
  stream), so that rule gives every source the same 5 to 6 ms. What differs is how often the
  last repeat is needed, and the board counts that.
- The rule (`le_audio_rx.c` "dly_auto", `CONFIG_AURACASTSUB_DELAY_AUTO_MAX_MS` = 6): a frame
  that plays one channel is fine. A frame passed on with no audio counts when a good packet
  for it then comes that more delay (up to the 6 ms) would have caught. 10 of those in 3000
  frames (0.33 % in 30 s): the delay goes up, once, by what the latest needed, and is stored
  (`subcfg/auto`). The output mutes about half a second for the step. Since the self-recovery
  build (below) it comes down by itself while playing: if in 10 minutes under 0.1 % of the
  frames needed the added time, it goes back to 0. A change of the saved broadcast, and the
  three-power-up reset, clear it.
- From the phone: the delay characteristic now reads two bytes, the set value and the
  automatic part (`00-04` = none set, 4 ms automatic). A write is still one byte.
- Tested on the board on the Pi with the transmitter:
  - First version (every late packet counted, threshold 1 %): after 60 s at -70 dBm the
    board added 4 ms; late packets went from about 1 % of the frames to none; the value
    survived a restart; the phone read `00-04`. Replaced by the rule above the same day.
  - Rule above, at -67 dBm: 120 s, 0.2 % of the frames on one channel, no frame silent for
    lack of delay, automatic part stays 0.
  - Rise, forced through the debugger (frames passed on 25 ms before their timestamps, so
    every second one went out silent): 2 ms added at the end of the window, silent frames
    stopped (110 before, 3 in the next 40 s), half of the frames counted as needing it.
  - Coming down (build 447,120 B: only for the next start): 10-minute window fast-forwarded
    through the debugger with nothing needing the added time: flash value 0, value in use
    unchanged; after a restart 0.
  - `00` on the broadcast characteristic cleared it (phone then read `00-00`).
- Not tested: a source and place where frames really go silent for lack of delay; how the
  half-second mute sounds; the TV with this build (it reaches the board on the Pi at only
  -88 dBm now and still has its code set).

### The dongle got stuck after a phone disconnected (found and fixed 2026-12-18)

Nordic's `bt_mgmt_adv.c` advertises directed, at high duty, to a bonded phone for 1.28 s and
then falls back to normal advertising. On rev C that works at power-up. After the bonded phone
disconnected, the dongle stayed in directed advertising for good (connection state
`BT_CONN_ADV_DIR_CONNECTABLE` for minutes; why the time-out does not come there is not found).
The broadcast then suffered: 0.6 % of the packets lost at once, within minutes 3 %, periodic
sync lost, decoding 9 ms a frame instead of 3, output running dry; the phone could not
connect again. A restart cleared it. Reproduced once on purpose (connect, read, disconnect).
Earlier tests did not show it because the board was restarted or reflashed soon after each
phone session.
- Fix: `CONFIG_AURACASTSUB_ADV_UNDIRECTED` (default y): never directed, always the normal
  advertising. After it: phone connected on the first try, disconnect leaves the state at
  normal advertising, 1 packet lost of 12,000 in the 60 s after.
- A phone connecting costs about 5 silent frames (50 ms), once, at the moment it connects.
- Only a board bonded to a phone had the bug; the board on the sub has no bond, but would get
  one with the first password write. It ran the 444,792 B build until the evening of
  2026-12-18 and has the fix since then (448,816 B, see "Both boards on the same build").

### Self-recovery in steady state (2026-12-18, build 447,928 B)

Goal: everything recovers by itself in steady state, so nobody has to power cycle the dongle or
use the phone settings. What could not recover by itself, and what
was done:

| Gap | Now |
|---|---|
| The automatic delay stayed up until the next power-up | It goes back to 0 while playing when it was not needed for 10 minutes. A rise after such a fall doubles that time, up to 160 minutes (`le_audio_rx.c` "dly_auto") |
| The play time was set once and never checked. Each time the output ran dry it played 0.5 ms later, for good: seen at 56 to 65 ms where 6.5 ms was set, state still "locked" | While locked the delay is compared with the wanted one every frame. Off by 0.75 ms or more for 1 s: it is measured and set again (half a second of mute). The 1 s doubles with every such relock, up to 5 minutes, and goes back after 10 calm minutes (`audio_datapath.c` "sub_relock_diag") |
| Nothing noticed a state that was stuck | `src/modules/sub_health.c` (`CONFIG_AURACASTSUB_HEALTH`), every 10 s: no stream and nothing on its way to one for 20 s, or a stream without frames for 20 s: leave and scan again. Output running dry in six checks in a row while under a tenth of the packets are lost: restart the chip (a software reset: settings stay, and it does not count for the three-power-ups reset) |
| Directed advertising stuck after a phone disconnect | Removed (above) |

Deliberately not automatic: a wrong password (stays silent until the right one is written),
and taking a broadcast the dongle has never played (it could be a neighbour's). Since build
448,816 B a saved broadcast that is not on the air is covered by the next section.

Tested on the board on the Pi, playing the transmitter, each fault made through the debugger:
- Output run dry for 3 s (decode margin set to 1.5 ms, then back): play time 1.5 ms late;
  set again 2 s after the margin was restored; stays.
- The same left on: relocks at growing intervals, then after six checks (about 65 s) the chip
  restarted itself and played again about 5 s later, healthy; `sub_health_kept.restarts` = 1
  survived the restart.
- Automatic delay forced up (2 ms), conditions restored, its 10-minute window fast-forwarded:
  back to 0 while playing. Forced up again (6 ms): the window had doubled to 20 minutes; after
  it, 0 again.
- "Nothing under way" (stream state and the busy flags overwritten): frames stopped; 16 s
  later the health check acted (`rejoins` = 1) and 4 s after that the board played again.
  But it got there through a restart, not a clean leave-and-scan: the frame counters began
  at 0 again while `restarts` stayed 1, so something else reset the chip (not found; the
  faked state was inconsistent, a stream and a periodic sync really existed). A real idle
  state cannot be made from outside, so the clean path of this check is not shown.
- Three minutes untouched afterwards: 18,000 frames, no packet lost of 36,000, no relock, no
  health tick, automatic delay 0, play time 2.49 ms where 2.5 is set, no silent frame, 0.4 %
  of the frames on one channel.
- Not tested: the "stream without frames" check (same action as the one above); any of this
  with a real fault instead of a forced one, other than the stuck advertising that led to
  it; how the half-second mutes sound.

### Falling back to a broadcast played before (2026-12-18, build 448,816 B)

When the saved broadcast is not heard, the dongle joins another, so that nobody has to reset
it; but only one it has played
before: the TV is off most of the day, and "any broadcast" would put a neighbour's open
broadcast on the sub.

- The names of the last four broadcasts that really played are kept in flash (`sub/known`,
  newest first). A name gets in when its stream starts, not at the periodic sync, so a
  broadcast with a wrong password never gets in.
- A scan that has not heard the saved name for `CONFIG_AURACASTSUB_FALLBACK_WAIT_S` (20 s)
  joins the first known one it hears. The saved name does not change.
- Every new search (the playing broadcast stopped) starts with the saved one alone again.
  The dongle cannot scan while it plays, so with two sources on it stays on what it plays;
  switching off the unwanted one moves it.
- A fallback that brings no audio in 20 s (its password is not the stored one) is left and
  not taken again for 5 minutes, or until something plays or a phone picks.
- `00` on the broadcast characteristic and the three-power-ups reset clear the list.
- The automatic delay belongs to the broadcast that played last: it is cleared when another
  one starts to play.

Tested on the board on the Pi with the transmitter (-65 dBm) and the TV (-73 dBm, open
again), the stream dropped each time by halting the CPU for 2.5 s:
- Saved name set to one that does not exist (in RAM), transmitter known: no join for about
  20 s, then the transmitter, playing; saved name unchanged.
- Transmitter saved, TV known, both on: back on the transmitter within 3 s.
- TV saved, transmitter known and stronger: on the TV within 3 s; list order then TV first.
- Saved name absent, both known: after about 20 s the transmitter (the first heard).
- Restart: list read back from flash.
- From the phone: `00` cleared the list and the board joined the strongest again; `02`
  moved it to the TV (list: TV, transmitter), `01` back (list: transmitter, TV).
- A minute untouched after the phone left: no relock, no health tick, 1 packet lost of 12,000.
- Not tested: a source really switched off (the saved name was faked instead); the
  no-audio check on a fallback (both sources are open, nothing here has a wrong password);
  the list filling past four.

**Not tested:** a password write from a phone
that is not paired yet; the three-power-up reset deleting the password (needs real power
cycles).

### Both boards on the same build (2026-12-18, evening)

The first rev C board (the one from the sub) went back onto the Pi and got the 448,816 B
build (programmed and verified, sha256 of `zephyr.signed.hex` starts `217e548a`). Both rev C
boards that have firmware now run it.

- Its saved broadcast survived the flash: it joined the TV by itself and was playing within
  about 10 s of the restart; the known list now holds the TV.
- 40 s watched on the Pi's 5 V, no sub attached: play time 2.49 ms after the timestamp, no
  relock, no automatic delay, health checks quiet, PWM counter 7.6 per second.
  2 packets lost of 6,006 in the last 30 s; 140 underruns, all in the first seconds after
  the start, none later.
- The scan heard the TV at -89 dBm from the Pi's place (the second board read about -73 dBm
  there earlier); one reading, not looked into.
- It has no bond with a phone, no password and trim 0.
- Listened to on the sub the same evening (KC62 with the Beam, TV broadcast, trim 0). Result:
  in sync with the TV and the soundbar.
  How long they listened is not known; the self-recovery and the fallback were not
  provoked while listening.
- The Pi was switched off for the swap: `/tmp` on it is empty after a power-up. Copy back
  `pi_swd/auracastsub_reva.cfg`, the hex and the snap file from the shared notes folder.

### Breathing LED (2026-12-18)

The status LED used to be off whenever no broadcast played, so a powered dongle looked dead.

| LED | Meaning |
|---|---|
| Fades up and down, 4 s a cycle | Powered, nothing playing (searching, or the source is off) |
| On | Playing |
| Blinks once a second | After the three-power-up reset, until something plays |
| Off | No power |

- Rev A's LED is on P2.00. The nRF54L's PWM20-22 reach port 1 only and port 2 has no GPIOTE, so the
  fade is made in software (`src/modules/led.c`): two kernel timers at 200 Hz, a square law over a
  triangle, 0.3 % at the dimmest. Pulses under 256 us are made with a busy wait inside one
  interrupt, because the timer edges come up to about 95 us late while the radio scans.
- Measured through the debugger (the LED pin sampled, duty per 200 ms over two cycles): rises and
  falls as intended; while playing the LED is steady and playing is not disturbed (60 s: 7 lost of
  12,006 packets, no relock, no underruns). The fade has not been judged by eye, and the blink after
  a reset was not tried together with it.

### Update over Bluetooth, 0 dBm, version 0.1.0 (2026-12-19)

One board on the sub, an Android phone (Pixel 7) lying next to it, nRF Connect's DFU button with the
build's `dfu_application.zip`.

- **Transmit power 0 dBm** (-8 dBm since 2026-11-26). At -8 dBm the phone had to be right next to
  the dongle to see it. The aim is use from a few feet, not the maximum (+7 dBm on this package).
  The phone's reading of the dongle from its place by the sub: -80 dBm on the -8 dBm build (one
  reading), -68 to -71 dBm on 0 dBm (five readings; 8 dB expected, the phone may have been moved).
  The old reason for -8, "no harmonic filter worth the name", does not hold by a model of the
  matching network (2nd harmonic -30 dB against Nordic's -22, 3rd -50 against -44): modelled, not
  measured.
- **First update** ("Test and Confirm", to the 0 dBm build): 447,228 B in 67 s (6.7 kB/s), the
  dongle was back on the air in the new image 9 s after its restart. Two things then went wrong:
  - The dongle had forgotten everything: pairing, password, saved broadcasts. Nordic's update
    option (`CONFIG_NCS_SAMPLE_MCUMGR_BT_OTA_DFU`) switches on MCUmgr's "erase storage" command
    by default (`CONFIG_MCUMGR_GRP_ZBASIC_STORAGE_ERASE`), which flattens the whole settings
    partition, and the phone app's update procedure asks for it. The app's log has no line for
    the command; this is concluded from: the wipe came with each of the app's two procedures,
    the second being only confirm and restart with no image swap; command number 3 is missing
    from that log with a 0.46 s gap in its place; and the wipe stopped once the command was
    taken out of the firmware.
  - The phone could not confirm the new image. After the restart the dongle refused the phone's
    stored key (Android: `HCI_ERR_KEY_MISSING`), Android put up a pairing request, nobody
    answered it, and the link dropped after 30 s, every time. The image stayed "test, not
    confirmed" and would have gone back to the old one at the next power-up. Paired again from
    the phone and confirmed with the app's "Confirm only".
- **Fix:** `CONFIG_MCUMGR_GRP_ZBASIC=n` in `prj_release.conf` (168 B smaller). Checked on the
  same board: a password saved, then the app's confirm and restart: the stored key was accepted
  after the restart (no pairing request) and the password was still there.
- **Complete update on the fixed firmware** ("Test and Confirm", to the versioned build):
  447,060 B in 60 s (7.5 kB/s), restart, the phone reconnected with its stored key 8 s after the
  link dropped and confirmed by itself. The dongle then reported slot 0 version 0.1.0 active and
  confirmed, slot 1 the previous image; password still saved.
- **Version:** `CONFIG_MCUBOOT_IMGTOOL_SIGN_VERSION="0.1.0+0"` (every build before showed
  0.0.0). A label only: the bootloader does not refuse an older version.
- An update from any build before 0.1.0 still wipes the settings once, because the erase is done
  by the firmware being replaced.
- Not checked: whether the sub keeps playing during the upload; an upload that is interrupted;
  an iPhone; Nordic's Device Manager app. Open: the update service needs no pairing and the
  signing key is public (`firmware/keys/`), so anyone in range can update or restart a dongle.

## Pins and the other firmware

- The DK overlay matches rev A's first map (BCK P1.11, LRCK P1.12, DIN P1.08, XSMT P1.10, LED
  P1.09). On the DK, LED1 shares P1.10, so it lights while the DAC plays. The DK stays on I2S and a PCM5102A
  breakout; rev A moved to PWM on 2026-11-27 (PWM_A P1.06, PWM_B P1.07). To try the PWM output on a DK,
  enable `pwm20` with those pins in the DK overlay and set `CONFIG_AURACASTSUB_PWM_OUT=y` (not built or tried).
- 2026-11-26: the board session moved rev A to BCK P1.05, LRCK P1.06, XSMT P1.07, LED P2.00. Not
  followed here: the nRF54L needs I2S SCK (and MCK) on a clock pin (datasheet "Clock pins", Table 2),
  and in the QFN48 the P1 clock pins are P1.03, P1.04, P1.08, P1.11 and P1.12, not P1.05. On the DK,
  P1.04-P1.07 are also the debugger chip's VCOM UART. Sent back to the board session; the rev A
  board file follows its final map.
- `fw/sub_rx` is a separate, from-scratch receiver for the same chip, written in parallel on
  2026-11-26. Not carried forward.

## Not tested (needs the DK)

- Rev A has had no I2S since 2026-11-27: it uses PWM out, with drift compensation by resampling (section "PWM
  out (rev A)", which lists what is unverified there). The next three items concern the DK build only.
- Whether the I2S takes a new `MCKFREQ` while running without a click (DESIGN.md Phase 1c). If not,
  drift compensation moves to software resampling.
  Test ready: `fw/i2s_nudge` (DK build in `build/i2s_nudge_l10`). On the XIAO nRF52840 it found that
  chip's divider whole-number only (12.288 MHz asked for gives 41.67 kHz); nrfx says the nRF54L's is fractional,
  but that is unmeasured until the DK run.
- The DPPI link from I2S20 FRAMESTART to the GRTC capture task, and that the captured times line up
  with the controller's SDU references.
- The PCM5102A locking to a BCK made by the fractional divider (about 31 ns of jitter).
- Everything else Nordic's app does, on this chip.

## Not done yet (our features, DESIGN.md decisions 4-5 and "Selling it")

- Not tested on the real sub: how fast the KC62's 6 V drops after its mains switch goes off. If it
  lingers, a quick off-on may not power the dongle down, and the 10 s window
  (`CONFIG_AURACASTSUB_RESET_WINDOW_S`) may need changing.
- CSIP uses Nordic's default set key (logged as "must be changed before production"): give each unit
  its own key, or drop CSIP (a lone dongle is not part of a coordinated set).
- Not tried with any phone (Android audio sharing, nRF Connect, our own app).
- The app's own Bluetooth service (settings for our phone app).
