#!/bin/sh
# Flash AuracastSub rev A from the PC through the Pi Zero W (AuracastSub, 2026-11-26).
#   sh firmware/pi_swd/flash.sh build/sink-auracastsub_reva_nrf54l10-release/sink/zephyr/zephyr.signed.hex
#   RECOVER=1 sh firmware/pi_swd/flash.sh ...   # first erase and unlock a locked chip (erases all)
# PI = the Pi's SSH address (default swdpi.local; the user name comes from ~/.ssh/config or PI_USER).
set -e
HEX=$1
[ -f "$HEX" ] || { echo "usage: flash.sh path/to/zephyr.hex"; exit 2; }
PI=${PI:-swdpi.local}
[ -n "$PI_USER" ] && PI="$PI_USER@$PI"
HERE=$(cd "$(dirname "$0")" && pwd)
scp -q "$HERE/auracastsub_reva.cfg" "$HEX" "$PI:/tmp/"
NAME=$(basename "$HEX")
PRE=""
[ -n "$RECOVER" ] && PRE="nrf54l_recover;"
ssh "$PI" "openocd -f /tmp/auracastsub_reva.cfg -c \"init; $PRE program /tmp/$NAME verify reset; exit\""
