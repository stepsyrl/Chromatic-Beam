**Experimental and unofficial. Not made or supported by ModRetro. You use this at your own risk.**

Beam your own Game Boy games to a ModRetro Chromatic cartridge over Bluetooth, with no cable.

**Download `chromatic-beam-0.1.0.zip` below**, unpack it, and double-click `chromatic-bt.bat`. It guides you through the rest.

- **You need:** Windows 10 or 11, Python 3.12 or newer, a USB data cable, about 6 GB of space, and your own free Gowin licence. The tool shows how to get it.
- **Only for** consoles with the original versions 0.13.8 (Bluetooth chip) and 18.14 (game chip). Everything else is refused.
- Your PC builds the game chip file itself. That can take 10 minutes or more.
- `install` copies both chips to your PC first. `restore` puts them back.

**Tested on one real console**, from the original versions: check, backup, install, restore and sending games. If something goes wrong, the console may not start until it is repaired over USB.

The full source of the ready-made ESP32 firmware is in the `mcu` folder of this same version.
