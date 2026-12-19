# Changing AuracastSub's settings with nRF Connect

Most setups need none of this: out of the box the receiver joins the strongest open Auracast broadcast and
plays it. Use a phone when you want to

- make the sub play a little later,
- choose one of several broadcasts, or
- join a broadcast that has a password.

The receiver has no app of its own. Its settings are plain Bluetooth values that any Bluetooth LE tool can
write. These steps use **nRF Connect for Mobile** by Nordic Semiconductor (free, Android and iOS). They were
tried on Android (nRF Connect 4.29); the iOS app has the same functions under slightly different buttons.

## Connect

1. Stand near the sub with the sub switched on. With firmware from before 0.1.0 the receiver's signal for
   phones is much weaker: hold the phone right next to it.
2. Open nRF Connect, go to **Scanner** and scan. Tap **Connect** next to **AuracastSub**. Android then
   asks whether to pair: accept within half a minute, otherwise the connection drops.
3. In the list of services open the one whose number starts with **`5ab70001`** (nRF Connect calls it
   "Unknown Service"). It holds three values, each with a short description:

| Starts with | Description shown | What it is |
|---|---|---|
| `5ab70002` | Added delay ms: set, automatic | extra delay |
| `5ab70003` | Broadcasts: read list, write number | which broadcast to play |
| `5ab70004` | Password (text, 4-16) | password for encrypted broadcasts |

In nRF Connect the **down arrow** next to a value reads it and the **up arrow** writes it.

## Make the sub play later

The receiver plays as early as it can. If the bass arrives before the sound from your speakers, add delay.

1. Tap the up arrow on **`5ab70002`**.
2. Leave the type on **BYTE ARRAY** (hexadecimal) and enter one byte: the delay in milliseconds, 0 to 45.

   | Delay | Enter |
   |---|---|
   | none | `00` |
   | 5 ms | `05` |
   | 10 ms | `0A` |
   | 15 ms | `0F` |
   | 20 ms | `14` |
   | 30 ms | `1E` |
   | 40 ms | `28` |
   | 45 ms (most) | `2D` |

3. Tap **Send**. The sub goes quiet for about half a second and comes back at the new delay. The value is
   kept when the power goes off. Anything above `2D` is refused.

Reading the value gives two bytes: the delay you set, then the delay the receiver has added by itself
because the source's packets came late.

## Choose a broadcast

1. To get a complete list, first tap the up arrow on **`5ab70003`** and send `00`. The receiver forgets its
   saved broadcast and listens for 3 seconds.
2. Tap the down arrow. The answer is text, for example

   `1 -62 Living room TV (chosen) | 2 -80 Kitchen (password)`

   That is: number, signal strength in dBm (nearer 0 is stronger), name. "(password)" marks an encrypted
   broadcast, "(chosen)" the saved one. Up to six are listed.
3. Tap the up arrow and send the number as one byte: `01` for the first, `02` for the second, up to `06`.
   The receiver joins it and remembers its name. A number that is not in the list is refused.

After step 1, if you send nothing more, the receiver picks the strongest open broadcast by itself.

## Join a broadcast with a password

1. Pair the phone with the receiver first: in the phone's Bluetooth settings choose **AuracastSub** under
   new devices, then connect in nRF Connect. Only this value needs pairing.
2. Tap the up arrow on **`5ab70004`**, change the type to **TEXT (UTF-8)** and send the broadcast's password
   (its "broadcast code"), 4 to 16 characters.
3. Choose the broadcast by its number as above. Encrypted broadcasts are never joined automatically.

The password is kept and used for every encrypted broadcast. Reading the value shows `01` when one is
stored and `00` when not, never the password itself. To delete it, send the single byte `00` as BYTE
ARRAY.

## When you are done

Disconnect in nRF Connect. The settings stay in the receiver.

## Start again from nothing

Switch the sub's power off and on three times in a row, leaving it on for less than 10 seconds the first
two times. That clears the saved broadcast, the password, the delay and the pairing, and the receiver joins
the strongest open broadcast again.

## If something does not work

- **AuracastSub is not in the scan.** Go nearer; make sure the sub is on. Another phone may still be
  connected to it.
- **The list says `none heard yet`.** The source is not broadcasting. On a TV, turn on its Auracast or
  "broadcast audio" sharing first.
- **A password write fails.** The phone is not paired. Pair, reconnect and write again.
- **Still silent on an encrypted broadcast.** The password is wrong. Write the right one; the receiver
  retries by itself.
