# Protocol

Numbers are little-endian unless noted. The source is the reference: `bt_port.c`, `game_store.c`, `cart_write.c`, `cart_writer.v`.

## Bluetooth LE

Service `434d0000-206e-3da1-8f4b-42771e5c9a01`. Everything needs an encrypted, authenticated pairing.

| Characteristic | Use |
|---|---|
| `434d0001-…` | write, with or without response: messages to the console, up to 244 bytes |
| `434d0002-…` | read: status |
| `434d0003-…` | read: map of the stored parts |

### Messages

| Message | Meaning |
|---|---|
| `'B' size:u32 sha256:32` | Start. The same game again carries on where it stopped. |
| `'P' first:u16 crc32:u32…` | Checksums of the game's 4 KB parts, in order. First 0 starts the list again. Matching parts are kept, empty (FF) ones are made by the console. |
| `'S' offset:u32 bytes…` | One stream with the missing parts, in order. Per part: `page:u16 length:u16`, then raw deflate data, or the 4096 bytes themselves if length is 4096. Offset 0 starts the stream again. |
| `'D' offset:u32 bytes…` | A piece as it is. After `'P'` it must not cross a 4 KB border. |
| `'E'` | All sent: check it. A good game is then written to the cartridge **at once**. |
| `'X'` | Forget it. |
| `'M'` | The next status read gives the map instead, once. |
| `'L'` | The next status read gives the log of the last cartridge write instead, once. |

A piece at the wrong offset is ignored, so a sender reads the status and repeats what is missing.

### Status (24 bytes)

`version:u8 state:u8 error:u8 features:u8 size:u32 received:u32 freeHeap:u32 minFreeHeap:u32 cartState:u8 cartError:u8 cartPercent:u8 writesByItself:u8`

- **state:** 0 empty, 1 receiving, 2 checking, 3 ready, 4 bad
- **error:** 1 size, 2 flash, 3 incomplete, 4 checksum, 5 not a Game Boy game, 6 not enough memory to unpack
- **features:** 0 pieces only, 1 also `'P'`, 2 also `'S'`, `'M'` and `'L'`
- **cartState:** 0 idle, 1 writing, 2 done, 3 failed

`received` jumps over parts the console already has.

### Map (66 bytes)

`complete:u8 reserved:u8 have:64`: one bit for each 4 KB part, lowest bit first. Valid when `complete` is 1.

## Between the ESP32 and the game chip

ModRetro's serial link, 115200 baud: `8F address length data… crc8`. Two addresses are added, 0x20 for commands and 0x21 for
data. Answers come back on 0x0A. Numbers are big-endian here. The commands are described at the top of `cart_writer.v`.

The link can be faster while a cartridge is open. The ESP32 asks for a number of 8.388608 MHz clocks per bit (16, 24, 36 or 48),
the answer still comes at the old speed, and both sides switch. The normal speed returns when the cartridge is closed or
removed, or after 1 s without a valid message.
