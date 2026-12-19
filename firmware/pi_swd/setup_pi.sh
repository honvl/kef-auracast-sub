#!/bin/sh
# Runs ON the Raspberry Pi Zero W (Raspberry Pi OS Lite, 32-bit): installs OpenOCD built from the main
# branch, the only version with the nRF54L flash driver (AuracastSub, 2026-11-26). Takes about an hour
# on a Zero (one core). Run from the PC with:
#   ssh PI 'sh -s' < firmware/pi_swd/setup_pi.sh
set -e
sudo apt-get update
sudo apt-get install -y git build-essential libtool autoconf automake texinfo pkg-config \
    libusb-1.0-0-dev libjim-dev netcat-openbsd
cd "$HOME"
[ -d openocd ] || git clone https://github.com/openocd-org/openocd.git
cd openocd
git pull --ff-only
git log -1 --format='OpenOCD source: %H %cd' | tee "$HOME/openocd_version.txt"
./bootstrap
./configure --enable-bcm2835gpio --disable-werror
make -j1
sudo make install
# the GPIO driver opens /dev/gpiomem: the default user is already in the gpio group
openocd --version 2>&1 | head -1 | tee -a "$HOME/openocd_version.txt"
ls /usr/local/share/openocd/scripts/target/nordic/nrf54l.cfg
echo "OpenOCD ready."
