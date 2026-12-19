#!/bin/sh
# Read rev A's console (RTT, over SWD) on the PC through the Pi Zero W (AuracastSub, 2026-11-26).
#   sh firmware/pi_swd/rtt.sh            # Ctrl-C to stop
# OpenOCD finds the RTT block in the nRF54L10's RAM and serves it on port 9090 on the Pi; netcat on the
# Pi passes it back over SSH. The chip keeps running. The block is at 0x20000060 in the sink builds
# (symbol _SEGGER_RTT in zephyr.elf); a search over all 192 KB did not find it (2026-12-17).
# The log is lossy, and the first lines can be old ones from before the connection.
set -e
PI=${PI:-swdpi.local}
[ -n "$PI_USER" ] && PI="$PI_USER@$PI"
HERE=$(cd "$(dirname "$0")" && pwd)
scp -q "$HERE/auracastsub_reva.cfg" "$PI:/tmp/"
ssh -t "$PI" 'openocd -f /tmp/auracastsub_reva.cfg -c "init; rtt setup 0x20000060 0x100 \"SEGGER RTT\"; rtt start; rtt server start 9090 0" >/tmp/openocd_rtt.log 2>&1 &
  OPID=$!; trap "kill $OPID 2>/dev/null" EXIT INT; sleep 3; nc localhost 9090'
