# The update-signing key (public on purpose)

`mcuboot_ed25519.pem` is the ED25519 key that signs this dongle's firmware. The bootloader (MCUboot) on
every unit sold on Tindie checks updates against it. It is published so that anyone who builds this
firmware can put their build on such a unit over Bluetooth.

- Public key SHA-256 (raw 32 bytes): `cc2cdbdaacdb9be6b06306cb4abcf1efb04eb7b364f13e63b3b902887cd017b5`
- Used by the release build only (`sink/sysbuild_release.conf`, `build.sh`).
- **It protects nothing.** Anyone can sign with it, and the update service needs no pairing, so anyone
  near a unit can update it. For a unit that takes only your updates, make your own key and flash your
  own MCUboot over SWD (main README, "Build").
- **Do not use this key for anything else.** It belongs to this dongle alone.
