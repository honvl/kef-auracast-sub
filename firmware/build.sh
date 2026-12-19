#!/bin/sh
# Build one of the firmwares in this folder with Nordic's nRF Connect SDK v3.4.2.
#   sh firmware/build.sh broadcast_scan     (XIAO nRF52840: lists the Auracast broadcasts in range)
#   sh firmware/build.sh sink               (nRF54L15 DK run as an nRF54L10, see sink/PORT.md)
#   BOARD=auracastsub_reva/nrf54l10/cpuapp sh firmware/build.sh sink             (the dongle, debug build)
#   RELEASE=1 BOARD=auracastsub_reva/nrf54l10/cpuapp sh firmware/build.sh sink   (the dongle, as shipped)
#       release settings through sysbuild: MCUboot + the app with updates over Bluetooth.
#       For SWD flash both mcuboot/zephyr/zephyr.hex and sink/zephyr/zephyr.signed.hex;
#       dfu_application.zip = the update package for a phone.
#       Signed with firmware/keys/mcuboot_ed25519.pem, the key the sold units accept (README, "Build");
#       KEY=path/to/key.pem for a key of your own.
# (The board is still called auracastsub_reva; revision C has the same pins.)
# Settings (environment):
#   NCS_ROOT   where the SDK is installed, with the SDK itself in $NCS_ROOT/v3.4.2   (default F:/ncs)
#   NRFUTIL    Nordic's nrfutil with the toolchain-manager command                    (default nrfutil)
#   BUILD_ROOT where the build folders go                                             (default $NCS_ROOT/build)
# Output: $BUILD_ROOT/NAME for the firmware's default board, $BUILD_ROOT/NAME-BOARD_SOC for any other
# board (e.g. sink-auracastsub_reva_nrf54l10), with -release added for RELEASE=1.
set -e
HERE=$(cd "$(dirname "$0")" && (pwd -W 2>/dev/null || pwd))
NAME=$1; shift
case $NAME in
  sink) DEFAULT_BOARD=nrf54l15dk/nrf54l10/cpuapp ;;
  *) DEFAULT_BOARD=xiao_ble/nrf52840/sense ;;
esac
BOARD=${BOARD:-$DEFAULT_BOARD}
NCS=v3.4.2
NCS_ROOT=${NCS_ROOT:-F:/ncs}
N=${NRFUTIL:-nrfutil}
export ZEPHYR_BASE=$NCS_ROOT/$NCS/zephyr
DIR=$NAME
[ "$BOARD" = "$DEFAULT_BOARD" ] || DIR=$NAME-$(echo "$BOARD" | cut -d/ -f1-2 | tr '/' '_')
[ -z "$RELEASE" ] || DIR=$DIR-release
OUT=${BUILD_ROOT:-$NCS_ROOT/build}/$DIR
if [ ! -f "$OUT/build.ninja" ]; then
  if [ -n "$RELEASE" ]; then
    KEY=${KEY:-$HERE/keys/mcuboot_ed25519.pem}
    [ -f "$KEY" ] || { echo "no signing key at $KEY (README, \"Build\")"; exit 2; }
    # sysbuild: MCUboot (sysbuild_release.conf) + the app on prj_release.conf
    "$N" toolchain-manager launch --ncs-version "$NCS" --chdir "$NCS_ROOT/$NCS" -- \
      cmake -GNinja -B "$OUT" -S "$ZEPHYR_BASE/share/sysbuild" -DAPP_DIR="$HERE/$NAME" \
      -DBOARD="$BOARD" -DBOARD_ROOT="$HERE/$NAME" -DFILE_SUFFIX=release \
      "-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\"$KEY\"" "$@"
  else
    "$N" toolchain-manager launch --ncs-version "$NCS" --chdir "$NCS_ROOT/$NCS" -- \
      cmake -GNinja -B "$OUT" -S "$HERE/$NAME" -DBOARD="$BOARD" "$@"
  fi
fi
"$N" toolchain-manager launch --ncs-version "$NCS" --chdir "$NCS_ROOT/$NCS" -- cmake --build "$OUT"
