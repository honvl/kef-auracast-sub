# AuracastSub: an Auracast receiver for KEF subwoofers

A small board that plugs into the wireless-receiver port ("Exp" port) on the back of a KEF subwoofer, where
KEF's own KW1 receiver goes, and plays the bass from any Auracast (Bluetooth LE Audio broadcast) source: a
TV with Auracast built in, or an Auracast transmitter on any other source. No cable to the sub, no pairing.

![Case top, board, case underside](images/auracastsub-hero.jpg)

This repository has everything needed to build one: the board (KiCad, with the files as sent to the
fab), the firmware (Nordic nRF Connect SDK) and the 3D-printed case. Assembled and flashed units are sold
[on Tindie](https://www.tindie.com/products/littlethings/auracastsub-auracast-receiver-for-kef-subwoofers/).

Not made by, endorsed by or affiliated with KEF. KEF, KC62, KF92, KC92, Kube and KW1 are KEF's trademarks and
are used here only to say what the receiver fits. Auracast is a trademark of the Bluetooth SIG.

## What it does

- **Powered by the sub.** It runs from the 6 V on the Exp port and drives the port's audio input. Nothing
  else to connect.
- **Joins by itself.** At the first power-up it listens for 3 s and joins the strongest open (unencrypted)
  broadcast, then remembers it by name. When that source is switched off and on again, the dongle finds it
  again. If the saved broadcast is gone, it falls back to one it has played before, never to an unknown one.
- **In sync with the TV.** A standard receiver waits for the delay the source announces (40 ms on the TV this
  was developed with), which made the sub late against the soundbar. This firmware plays each audio frame
  2.5 ms after its timestamp instead, and raises the delay by itself when a source's packets come late. A
  setting adds 0 to 45 ms if the sub should play later.
- **Mono sum for the sub.** Left and right are mixed; if only one channel's packet arrives, that one is
  played, so a lost packet rarely costs any audio.
- **Looks after itself.** Lost broadcasts are searched for again, the play timing is checked on every frame,
  and a watchdog and a health check restart the firmware if anything stays stuck.
- **Status light.** On while a broadcast plays, fading slowly up and down while the dongle has power but
  nothing to play, blinking after a reset until something plays.
- **Encrypted broadcasts** with a password (broadcast code), set once from a phone.
- **Firmware updates over Bluetooth** (MCUmgr). The signing key is in this repository, so a build of your own
  installs on a sold unit too.

## What fits

The case in [`case/c14/`](case/c14) is shaped around the KC62's raised mount: the mount enters the back of the case
by 1.6 mm, the plug's plastic body drops 1.5 mm into the mount's pocket and rests on the socket, and all 6.0 mm of
pin are in the socket. On a flat panel the back of the case lies on the panel instead. The plug's body then ends
0.1 mm above the panel and the pins reach 5.9 mm past it: all of that is in the socket if the socket is flush with
the panel, 4.4 mm if it sits 1.5 mm down as on the KC62. KEF's own receiver has pins 7.3 mm long below its base,
1.4 mm more. How deep the socket sits on the flat-panel subs is not known.

| Subwoofer | Port | State |
|---|---|---|
| KEF KC62 | **Raised mount**, two M3 screw holes 21.7 mm apart | Developed and listened to on this sub. |
| KEF KF92 | Two screws; KEF packs the same pair as for the KC62. Raised or flat not checked | Not tried. Clears the knobs below the port on paper. |
| KEF KC92, Kube MIE | **Flat**: two screw holes and the socket straight in the panel (KEF's product photos) | Not tried. Take out the two screws that sit in the port's holes, then use the flat-back case in [`case/c15/`](case/c15) with M3 x 12 screws. Pin reach as above. |
| KEF Kube 8b / 10b / 12b | **Flat**, no screw holes at the port; KEF uses one long screw in place of the amp panel's top corner screw | Not tried. The board and both cases have the third hole for that screw (position scaled from KEF's drawings); use the flat-back case in `case/c15/` with an M4 x 20 pan-head tapping screw, not KEF's 42 mm one. Pin reach as above. |

The board cannot sit closer to a flat panel than this without the plug's body risking a flush socket, and the
tallest part under the board is 1.75 mm.

Whether the subs other than the KC62 use the same pins on the port has not been checked on a sub.

Sources it has played: the Auracast broadcast of an LG OLED C5 TV (at both of its quality settings, open and with
a password) and a Qualcomm-based Auracast transmitter. Any LE Audio broadcast with LC3 audio should work.
iPhones cannot broadcast Auracast; a transmitter on the source does.

## Settings from a phone

Out of the box none are needed. For the rest, connect with a generic Bluetooth LE app such as nRF Connect
(the dongle shows up as **AuracastSub**) and open the service `5ab70001-6c1e-4f0a-9d53-a17c5e2b90d4`.
**Step by step: [docs/settings-nrf-connect.md](docs/settings-nrf-connect.md).** In short:

| Characteristic | Use |
|---|---|
| `5ab70002-…` Delay | One byte, 0 to 45: milliseconds of added delay. Kept in flash. |
| `5ab70003-…` Broadcasts | Read: the broadcasts heard, numbered, with signal strength. Write a number to join that one; write 0 to forget the saved one and search again. |
| `5ab70004-…` Password | Write the broadcast's password as text (4 to 16 characters); write a single 0 byte to delete it. Needs a paired link. |

Phones with a built-in Auracast assistant (Android "audio sharing") can also point the dongle at a
broadcast through the standard Broadcast Audio Scan Service, which the firmware implements.

**Reset:** switch the sub's power off and on three times, each of the first two for less than 10 s. That
clears the saved broadcast, the password, the delay and the pairing.

## Hardware

- Nordic **nRF54L10** (Bluetooth LE Audio, LC3 decoded in software), 32 MHz crystal, printed 2.4 GHz antenna.
- Audio out: two PWM pins, filtered and buffered by an LM358 into the sub's analog input, about 1 V rms
  full scale. A sub only reproduces the lowest octaves, so a DAC chip adds nothing here.
- HT7533 regulator from the port's 6 V.
- 26.7 x 54.06 mm, 4 layers, 1.6 mm, parts on one side. J1 (2 x 2 header) goes into the sub's port; J2 is
  five holes for programming (G C D R V = ground, SWCLK, SWDIO, reset, 3.3 V).
- Exp port as measured on a KC62: pin 1 audio in, pins 2 and 3 ground, pin 4 is 6 V, also in standby.

Files in [`hardware/`](hardware):

- `auracast_sub.py`: the schematic as [SKiDL](https://github.com/devbisme/skidl) code, with the reasons
  for each value in the comments; `auracast_sub.net` is its netlist. There is no drawn schematic.
- `auracast_sub.kicad_pcb` (KiCad 10): the routed board, revision C.
- `fab/`: Gerbers, BOM and placement file as ordered from JLCPCB (their part numbers, Economic assembly).

## Case

[`case/c14/`](case/c14) is the current two-part snap case with its print settings (PLA, 0.2 mm layers,
about 9 g). Its notes say what has and has not been checked.

[`case/c15/`](case/c15) is the same lid on a tray with a flat back, for subs whose port sits flat in the panel.
It prints in one material without support and has not been printed or tried on a sub yet.

## Firmware

[`firmware/sink/`](firmware/sink) is a port of Nordic's nRF5340 Audio application (broadcast sink) to the
nRF54L10, with the audio path replaced and the features above added.
[`firmware/sink/PORT.md`](firmware/sink/PORT.md) lists every change against Nordic's code and the
measurements behind them; it is the development log, unedited apart from names.

[`firmware/broadcast_scan/`](firmware/broadcast_scan) is a helper for a Seeed XIAO nRF52840: it lists the
Auracast broadcasts in range and what they carry on its USB serial port.

### Build

Needs the nRF Connect SDK **v3.4.2** and `nrfutil` with its toolchain manager.

```sh
NCS_ROOT=/path/to/ncs RELEASE=1 BOARD=auracastsub_reva/nrf54l10/cpuapp sh firmware/build.sh sink
```

The release build is MCUboot plus the application (about 449 KB of a 456 KB slot). Flash
`mcuboot/zephyr/zephyr.hex` and `sink/zephyr/zephyr.signed.hex` over SWD, or send `dfu_application.zip`
to a running unit over Bluetooth (nRF Connect on a phone: connect, accept the pairing request, DFU).

**The key that signs updates is in this repository, on purpose** (`firmware/keys/`). Units sold on Tindie
accept updates signed with it, so what you build from here installs on them over Bluetooth. The other side
of that: anyone near a unit who has this repository can update it, because the update service needs no
pairing. To close that on your own unit, make a key of your own
(`imgtool.py keygen -t ed25519 -k your.pem`), build with `KEY=your.pem` and flash both files over SWD (J2);
after that it takes only your updates.

### Flash

Any SWD probe that knows the nRF54L works on J2. [`firmware/pi_swd/`](firmware/pi_swd) does it with a
Raspberry Pi Zero W and OpenOCD, four wires:

| Pi header pin | J2 |
|---|---|
| 39 (GND) | G |
| 37 (GPIO26) | C (SWCLK) |
| 35 (GPIO19) | D (SWDIO) |
| 33 (GPIO13) | R (reset) |

Leave V unconnected and power the board through J1 (5 to 6 V on pin 4, ground on pin 2 or 3) or from the
sub. `setup_pi.sh` builds OpenOCD on the Pi (the nRF54L flash driver is only in its main branch),
`flash.sh` programs a hex file, `rtt.sh` shows the debug build's log.

### Update over Bluetooth

The update file for each version is on the [Releases](https://github.com/honvl/kef-auracast-sub/releases)
page (`auracastsub-<version>-update.zip`; from your own build it is `dfu_application.zip`).

1. Put the file on an Android phone and open nRF Connect for Mobile, close to the sub.
2. Scan, connect to **AuracastSub**, and accept Android's pairing request within half a minute (otherwise
   the connection drops).
3. Tap the **DFU** button at the top, choose the file, choose **Test and Confirm**.
4. The upload takes about a minute. The dongle then restarts into the new firmware, the phone reconnects
   and confirms it. Sound stops for a few seconds around the restart.

If the phone does not get to confirm (it was carried away, say), the dongle goes back to the old firmware
at its next power-up; run the update again. Settings and the pairing are kept from version 0.1.0 on. A
dongle on firmware from before 0.1.0 loses them once, during that first update: pair again when Android
asks, and set the password again if you use one. Nordic's nRF Connect Device Manager app (Android and
iPhone) uses the same update method; it has not been tried here, and neither has an iPhone.

## State of the project

- Five revision C boards built; two in use. Listened to on a KC62 beside a soundbar on the same TV.
- Not tested for FCC or CE, and not qualified with the Bluetooth SIG. It is a hobby board for people who
  know what that means.
- The settings service and the update service accept connections from any phone nearby. The password
  needs pairing; the delay, the choice of broadcast and a firmware update do not (the update key is
  public, see "Build").
- An update over Bluetooth has been run from start to finish (nRF Connect on a Pixel 7, about a minute),
  on one board. Not tried: an iPhone, an interrupted upload, whether the sub keeps playing during the
  upload.
- The phone side transmits at 0 dBm since version 0.1.0; reach was measured only with the phone next to
  the sub.

## Licences

- `firmware/sink/`: Nordic 5-Clause licence ([`firmware/sink/LICENSE`](firmware/sink/LICENSE)), as Nordic's
  application it derives from. It may only be used on Nordic chips.
- Everything else (board, case, scripts, the other firmware, photos): MIT, see [`LICENSE`](LICENSE).
