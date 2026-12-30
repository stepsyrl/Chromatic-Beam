# Chromatic Beam

Send your own Game Boy games to a ModRetro Chromatic **over Bluetooth**, straight onto the cartridge. No cable.

Only what changed is sent and written, so a small update takes seconds.

> Unofficial, not made by ModRetro, and experimental. It replaces the console's firmware, at your own risk.

## Install the firmware (once)

1. Download the ready-made package from [Releases](https://github.com/stepsyrl/Chromatic-Beam/releases) and unzip it.
2. Install [Python 3.9+](https://www.python.org) and [openFPGALoader](https://trabucayre.github.io/openFPGALoader/guide/install.html), then run
   `pip install bleak "esptool<5" pyserial`
3. Plug in the Chromatic by USB, switch it on, and run `python chromatic.py install`

It makes a backup first (about 10 minutes). `python chromatic.py restore` puts everything back. It refuses consoles whose original
versions it doesn't know: it needs menu firmware 0.13.8 and game chip 18.14.

**Up to date?** Compare **SYSTEM > VERSION** on the Chromatic with the newest [release](https://github.com/stepsyrl/Chromatic-Beam/releases).
No VERSION there means it's older than 0.3.0. To update, download the new package and run `install` again.

## Send a game

1. On the Chromatic: **SYSTEM > BLUETOOTH**, press **A**. The first time, pair it in your computer's Bluetooth settings.
2. `python chromatic.py send game.gbc`

This replaces the game on the cartridge. Only send games you made or may use.

## Good to know

- Tested on one console, from Windows. The script is written for macOS and Linux too, but nobody has tried it there yet.
- The package needs **no Gowin licence**. You only need one to change the game chip yourself: `python chromatic.py build`.
- The menu firmware is in `mcu` and builds with ESP-IDF 5.3.

## Credits

Built on ModRetro's [MCU](https://github.com/ModRetro/oss-chromatic-console-mcu) and
[FPGA](https://github.com/ModRetro/oss-chromatic-console-fpga) code. [GPL-3.0](LICENSE). Changes and other parts: [NOTICE](NOTICE.md).
