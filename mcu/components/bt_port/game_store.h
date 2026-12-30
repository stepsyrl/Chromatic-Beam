#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Receives one game in pieces and keeps it in the unused half of the ESP32's flash. It never touches the cartridge: cart_write does.
// Messages (numbers are little-endian):
//   'B' size:u32 sha256:32   start; the same game again carries on where it stopped
//   'D' offset:u32 bytes...  next piece
//   'E'                      all sent: check it
//   'X'                      forget it
// Only what changed (after 'B', in place of sending every piece):
//   'P' first:u16 crc32:u32...   the checksums of the game's 4 KB pages, in order. A page that is already stored is kept, and
//                                an empty one is made here. Then the pieces of the other pages follow, none crossing a page.
//   'S' offset:u32 bytes...      or, in place of pieces, one packed stream of the missing pages in order. For each page:
//                                page:u16 length:u16 and raw deflate data, or the 4096 bytes themselves. Offset 0 starts over.
typedef enum GameStoreState {
    kGameStoreState_Empty,
    kGameStoreState_Receiving,
    kGameStoreState_Checking,
    kGameStoreState_Ready,   // complete, read back and checked
    kGameStoreState_Bad,
} GameStoreState_t;

typedef enum GameStoreError {
    kGameStoreError_None,
    kGameStoreError_Size,       // not a size a Game Boy game can have, or too big
    kGameStoreError_Flash,
    kGameStoreError_Incomplete,
    kGameStoreError_Hash,
    kGameStoreError_Header,     // not a Game Boy game
    kGameStoreError_Memory,     // not enough to unpack: send it without 'S'
} GameStoreError_t;

typedef struct __attribute__((packed)) GameStoreStatus {
    uint8_t Version;
    uint8_t State;
    uint8_t Error;
    uint8_t KnowsPages;     // 1: understands 'P', 2: also 'S'
    uint32_t Size;
    uint32_t Received;
} GameStoreStatus_t;

typedef struct __attribute__((packed)) GameStoreMap {
    uint8_t IsComplete;     // all checksums are in: Have is final
    uint8_t Reserved;
    uint8_t Have[64];       // one bit for each page, lowest bit first
} GameStoreMap_t;

uint32_t GameStore_GetPercent(void);    // of what really has to be sent
void GameStore_GetMap(GameStoreMap_t *pMap);
void GameStore_Handle(const uint8_t *pMsg, size_t Len);
void GameStore_GetStatus(GameStoreStatus_t *pStatus);

// While locked, the finished game stays as it is and new messages are ignored. False if there is no finished game.
bool GameStore_Lock(uint32_t *pSize);
void GameStore_Unlock(void);
bool GameStore_Read(uint32_t Offset, uint8_t *pData, size_t Len);
