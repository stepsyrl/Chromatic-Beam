# Notice

This project changes and extends these works, all published by ModRetro under the GNU General Public License, version 3:

| Work | Version used |
|---|---|
| [oss-chromatic-console-mcu](https://github.com/ModRetro/oss-chromatic-console-mcu) | commit `63ed3b62b16768ad2415c9e3b865b438ca40fcc6` |
| [oss-chromatic-console-fpga](https://github.com/ModRetro/oss-chromatic-console-fpga) | commit `a01aa375147943cbcd4a41f41585220d55e0c28a` |

Both contain work by others, credited in their own repositories, including the MiSTer Game Boy core and
[uart-for-fpga](https://github.com/jakubcabal/uart-for-fpga) by Jakub Cabal (MIT License).
`test/fpga/uart_models.v` is a Verilog version of that project's receiver and transmitter as found in ModRetro's repository,
made for simulation only.

The files in `fpga/esp32t/src/Gameboy_MiSTer` come from [Gameboy_MiSTer](https://github.com/MiSTer-devel/Gameboy_MiSTer),
commit `44f43d5797cf6e67480c156b47974d6f1ca9ce4a`, unchanged. ModRetro uses them as a Git submodule.

The ready-made ESP32 firmware (`firmware/menu-chip.bin`) also contains [ESP-IDF](https://github.com/espressif/esp-idf) v5.3, Apache NimBLE,
Espressif's Bluetooth controller library, which Espressif publishes only in compiled form, and [LVGL](https://lvgl.io). Their licences are in
`third-party-licenses`.

## Changes

Made in December 2026.

`firmware/game-chip.bin` is built from `fpga` plus those six locked Gowin files, taken from ModRetro's repository, with Gowin EDA V1.9.12.04.

**`mcu`** - new: `components/bt_port`, `components/osd/system/bluetooth.*`, `sdkconfig.bt`. Changed: `components/osd/CMakeLists.txt`,
`components/osd/osd_default.c`, `main/CMakeLists.txt`, `main/fpga_rx.c`, `main/fpga_tx.c`, `main/fpga_tx.h`, `main/main.c`,
`main/pwrmgr.c`.

**`fpga`** - new: `esp32t/src/rtl/BSP/cart_writer.v`. Changed: `esp32t/evt1_x2.gprj`, `esp32t/src/top.v`,
`esp32t/src/rtl/BSP/system_monitor.sv`, `esp32t/src/rtl/BSP/uart/uart.v`. Left out: the six locked Gowin files listed in
`fpga/locked_files.json`.

`chromatic.py` and `test` are new.

## Names

"ModRetro" and "Chromatic" are used only to say which console this is for. This project is not affiliated with ModRetro.
"Game Boy" is a trademark of Nintendo, which has nothing to do with this project either.
