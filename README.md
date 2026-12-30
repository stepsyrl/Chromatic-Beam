# chromatic-beam

**Beam your own Game Boy games to a ModRetro Chromatic cartridge over Bluetooth. Unofficial.**

Send your own Game Boy and Game Boy Color games from a Windows PC to a cartridge in the Chromatic, with no cable.

> **Unofficial and experimental.** This project is not made, checked or supported by ModRetro. It replaces the firmware of
> two chips in your console. A mistake or a bug can leave the console unable to start until it is repaired over USB, and
> may affect your warranty. You use it at your own risk.

## What it does

- Adds a **BLUETOOTH** page to the Chromatic's SYSTEM menu.
- Receives a game over Bluetooth LE, checks it completely, then writes it to the cartridge by itself.
- Sends and writes **only what changed** since the last time.

| Sending a 256 KB game | Time |
|---|---|
| First working version | 4 to 5 minutes |
| Now, all of it | 42 s |
| Now, small update (2 of 64 parts changed) | 36 s, on a write that did not use the faster link |
| Now, the same game again | 3 s (compared, nothing written) |

Measured on one console with one cartridge. Yours may differ. The first send of a big game still takes minutes.

## How it got faster

1. **A faster connection.** Windows talks to a Bluetooth LE device every 60 ms by default. Asking for 15 ms made each
   message almost 4 times quicker.
2. **Only what changed.** The PC sends a checksum for every 4 KB. The console keeps the parts it already has.
3. **Less rewriting.** The cartridge is compared first. Parts, or whole 64 KB blocks, that are the same are left alone.
4. **Packing.** Each 4 KB part is compressed, and unpacked by the decompressor in the ESP32's ROM. *New, tested only in a
   simulator.*
5. **A faster link between the two chips** while the cartridge is written. *On the one real console it was tried on, it worked
   sometimes and fell back to the normal speed at other times. The cause is not known yet.*

## Is it safe for the cartridge?

- The whole game is checked with SHA-256 before the cartridge is touched.
- The start of the game is erased first and written last, so a half-written game does not look complete.
- Every byte is compared as it is written, and every 4 KB part again afterwards.
- Cartridge save memory is never selected by the writer. A different game may still overwrite old saves when you play it.

Bluetooth is off until you turn it on, and off again after a restart. Sending needs a pairing with the 6-digit code on the
console's screen.

## Quick start

You need a Windows 10 or 11 PC, [Python 3.12 or newer](https://www.python.org/downloads/), a USB data cable, about 6 GB of free
space, and a Chromatic with **exactly** these original versions: Bluetooth chip firmware 0.13.8 and game chip version 18.14.
The tool refuses every other version.

> **There is no release yet.** The ready-made ESP32 firmware comes with the first release, after a test on a real console.
> Until then you can build, but `install` needs a firmware you built yourself (see below).

1. Download the ZIP from the newest release and unpack it.
2. Double-click `chromatic-bt.bat`. It asks before it downloads Gowin's software, then asks for your licence file. If you
   don't have one, leave it empty and it shows how to get one for free.
3. It builds the game chip file on your PC. This can take 10 minutes or more.
4. In a command window: `chromatic-bt check`, then `chromatic-bt install`.

| Command | What it does |
|---|---|
| `chromatic-bt` | Guided start |
| `chromatic-bt check` | Looks at your console, changes nothing |
| `chromatic-bt backup` | Copies both chips to your PC, changes nothing |
| `chromatic-bt install` | Makes the backup if there is none, then installs |
| `chromatic-bt restore` | Puts your own versions back |
| `chromatic-bt send game.gbc` | Sends a game over Bluetooth |

**What has been tested:** the tool's install, refusals and repairs were tested on simulated chips. The firmware has run on very
few real consoles. The tool itself has not yet installed anything on a real console.

### Why do I need a Gowin licence?

The game chip's design contains parts that belong to Gowin. We don't know if we may share a ready-made file, so everybody
builds their own. Those parts are not in this repository: the tool gets them from ModRetro's own GitHub.

## What is in here

| Folder | Content |
|---|---|
| `tool` | The program above, one Python file |
| `mcu` | Full source of the ESP32 firmware: ModRetro's, with our changes |
| `fpga` | Full source of the game chip: ModRetro's, with our changes, without the locked Gowin files |
| `pc` | The Windows sender, one C# file |
| `test/fpga` | Test benches for the cartridge writer (Icarus Verilog) |
| `docs/PROTOCOL.md` | The messages, for anyone who wants to write another sender |

What we changed is listed in [NOTICE.md](NOTICE.md).

### Building the ESP32 firmware yourself

ESP-IDF v5.3. In `mcu`: `idf.py "-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.bt" set-target esp32`, then `idf.py build`.
Put `build/mcu_fw.bin` in `tool` as `bluetooth-firmware.bin`, with its SHA-256 in `bluetooth-firmware.sha256`.

**Both chips are needed.** With ModRetro's game chip version, a game arrives but cannot be written to the cartridge.

## Using it

1. Chromatic: SYSTEM > BLUETOOTH, press A, stay on that page.
2. PC, first time only: add "Chromatic" in Windows' Bluetooth settings and type the code from the console.
3. Drag a `.gbc` or `.gb` file onto `pc/Send over Bluetooth.bat`. **It replaces the game on the cartridge without asking.**

Only send games you made or have the right to use.

## Licence and credits

GPL-3.0, like the code it builds on. See [LICENSE](LICENSE) and [NOTICE.md](NOTICE.md).
Written with the help of Claude Code.
