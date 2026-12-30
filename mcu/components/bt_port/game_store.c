#include "game_store.h"

#include "esp_flash.h"
#include "esp_ota_ops.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "miniz.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum {
    kStoreStart   = 0x200000,   // upper half of the 4 MB chip: outside every partition
    kStoreLen     = 0x200000,
    kSector       = 0x1000,
    kMinGame      = 0x8000,
    kHashLen      = 32,
    kBeginLen     = 1 + 4 + kHashLen,
    kDataHead     = 1 + 4,
    kPagesHead    = 1 + 2,
    kRecordHead   = 2 + 2,
    kMaxPages     = kStoreLen / kSector,
    kVersion      = 1,
    kHeaderStart  = 0x134,
    kHeaderSum    = 0x14D,
};

static struct {
    _Atomic GameStoreState_t State;
    _Atomic GameStoreError_t Error;
    _Atomic uint32_t Size;
    _Atomic uint32_t Received;
    atomic_bool Locked;
    uint8_t Hash[kHashLen];
    _Atomic uint32_t PagesKnown;        // checksums so far
    uint8_t Have[kMaxPages / 8];
    uint8_t Buf[512];
} _Ctx;

_Static_assert(sizeof(((GameStoreMap_t*)0)->Have) == sizeof(_Ctx.Have), "the map must hold every page");

// Only there while a packed game comes in.
typedef struct Unpack {
    uint32_t At;            // place in the stream
    uint32_t HeadLen;
    uint32_t PackedLen;     // of this page, once its head is in
    uint32_t Packed;        // so far
    uint8_t Head[kRecordHead];
    uint8_t In[kSector];
    uint8_t Out[kSector];
    tinfl_decompressor Inflate;
} Unpack_t;

static Unpack_t *pUnpack;

static void UnpackEnd(void)
{
    free(pUnpack);
    pUnpack = NULL;
}

static uint32_t U32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void Fail(const GameStoreError_t eError)
{
    UnpackEnd();
    _Ctx.Error = eError;
    _Ctx.State = kGameStoreState_Bad;
}

// The store must never overlap the running firmware or any partition, whatever layout the chip has.
static bool AreaIsFree(void)
{
    uint32_t ChipLen = 0;
    if ((esp_flash_get_size(NULL, &ChipLen) != ESP_OK) || (ChipLen < kStoreStart + kStoreLen))
    {
        return false;
    }

    bool Free = true;
    esp_partition_iterator_t It = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    while (It != NULL)
    {
        const esp_partition_t *const pPart = esp_partition_get(It);
        Free = Free && (pPart->address + pPart->size <= kStoreStart);
        It = esp_partition_next(It);
    }
    return Free;
}

static void Begin(const uint8_t *pMsg)
{
    const uint32_t Size = U32(pMsg + 1);
    const uint8_t *const pHash = pMsg + kDataHead;

    if ((_Ctx.State == kGameStoreState_Receiving) && (Size == _Ctx.Size) && (memcmp(pHash, _Ctx.Hash, kHashLen) == 0))
    {
        return; // the same game: carry on
    }

    UnpackEnd();
    _Ctx.Error = kGameStoreError_None;
    _Ctx.Received = 0;
    _Ctx.PagesKnown = 0;
    _Ctx.Size = Size;
    memcpy(_Ctx.Hash, pHash, kHashLen);

    // Games are 32 KB, 64 KB, 128 KB ... 2 MB
    if ((Size < kMinGame) || (Size > kStoreLen) || ((Size & (Size - 1)) != 0))
    {
        Fail(kGameStoreError_Size);
    }
    else if (!AreaIsFree())
    {
        Fail(kGameStoreError_Flash);
    }
    else
    {
        _Ctx.State = kGameStoreState_Receiving;
    }
}

static uint32_t CrcOf(const uint32_t Page, bool *pIsRead)
{
    uint32_t Crc = 0;
    *pIsRead = true;
    for (uint32_t At = 0; At < kSector; At += sizeof(_Ctx.Buf))
    {
        *pIsRead = *pIsRead && (esp_flash_read(NULL, _Ctx.Buf, kStoreStart + (Page * kSector) + At, sizeof(_Ctx.Buf)) == ESP_OK);
        Crc = esp_rom_crc32_le(Crc, _Ctx.Buf, sizeof(_Ctx.Buf));
    }
    return Crc;
}

static uint32_t EmptyCrc(void)
{
    uint32_t Crc = 0;
    memset(_Ctx.Buf, 0xFF, sizeof(_Ctx.Buf));
    for (uint32_t At = 0; At < kSector; At += sizeof(_Ctx.Buf))
    {
        Crc = esp_rom_crc32_le(Crc, _Ctx.Buf, sizeof(_Ctx.Buf));
    }
    return Crc;
}

// Moves Received past the pages that are already there.
static void SkipPages(void)
{
    uint32_t At = _Ctx.Received;
    while ((At < _Ctx.Size) && ((At % kSector) == 0) && ((_Ctx.Have[At / kSector / 8] >> (At / kSector % 8)) & 1))
    {
        At += kSector;
    }
    _Ctx.Received = At;
}

// A wrong match cannot get through: the fingerprint of the whole game is still checked at the end.
static void Pages(const uint8_t *pMsg, const size_t Len)
{
    const uint32_t First = (uint32_t)pMsg[1] | ((uint32_t)pMsg[2] << 8);
    const uint32_t Count = (Len - kPagesHead) / 4;
    const uint32_t All = _Ctx.Size / kSector;

    if ((_Ctx.State != kGameStoreState_Receiving) || (((Len - kPagesHead) % 4) != 0))
    {
        return;
    }
    if (First == 0)     // from the top, also after a lost connection
    {
        _Ctx.PagesKnown = 0;
        _Ctx.Received = 0;
        memset(_Ctx.Have, 0, sizeof(_Ctx.Have));
    }
    if ((First != _Ctx.PagesKnown) || (Count > All - First))
    {
        return;
    }

    const uint32_t Empty = EmptyCrc();
    for (uint32_t i = 0; i < Count; i++)
    {
        const uint32_t Page = First + i;
        const uint32_t Want = U32(&pMsg[kPagesHead + (i * 4)]);
        bool IsRead;
        bool Same = (CrcOf(Page, &IsRead) == Want) && IsRead;
        if (!Same && (Want == Empty))
        {
            if (esp_flash_erase_region(NULL, kStoreStart + (Page * kSector), kSector) != ESP_OK)
            {
                Fail(kGameStoreError_Flash);
                return;
            }
            Same = (CrcOf(Page, &IsRead) == Want) && IsRead;
            vTaskDelay(1);  // up to 60 erases in a row: let the others have a turn
        }
        if (Same)
        {
            _Ctx.Have[Page / 8] |= (uint8_t)(1u << (Page % 8));
        }
    }

    if (First + Count == All)
    {
        SkipPages();
    }
    _Ctx.PagesKnown = First + Count;    // last: from here on the map counts
}

static void Data(const uint8_t *pMsg, const size_t Len)
{
    const uint32_t Offset = U32(pMsg + 1);
    const uint8_t *pData = pMsg + kDataHead;
    uint32_t Left = Len - kDataHead;

    // Only the next piece counts. The sender reads the status and repeats what is missing.
    if ((_Ctx.State != kGameStoreState_Receiving) || (Offset != _Ctx.Received) || (Left > _Ctx.Size - Offset))
    {
        return;
    }

    const bool ByPage = (_Ctx.PagesKnown != 0);
    if (ByPage && ((_Ctx.PagesKnown != _Ctx.Size / kSector) || (Left > kSector - (Offset % kSector))))
    {
        return;
    }

    uint32_t At = kStoreStart + Offset;
    while (Left > 0)
    {
        if (((At % kSector) == 0) && (esp_flash_erase_region(NULL, At, kSector) != ESP_OK))
        {
            Fail(kGameStoreError_Flash);
            return;
        }

        const uint32_t Room = kSector - (At % kSector);
        const uint32_t Now = (Left < Room) ? Left : Room;
        if (esp_flash_write(NULL, pData, At, Now) != ESP_OK)
        {
            Fail(kGameStoreError_Flash);
            return;
        }
        At += Now;
        pData += Now;
        Left -= Now;
    }
    _Ctx.Received = At - kStoreStart;
    if (ByPage)
    {
        SkipPages();
    }
}

// One whole page has arrived. False if it cannot be right; then the state says why.
static bool StorePacked(void)
{
    const uint8_t *pPage = pUnpack->In;
    if (pUnpack->PackedLen != kSector)
    {
        size_t InLen = pUnpack->PackedLen;
        size_t OutLen = kSector;
        tinfl_init(&pUnpack->Inflate);
        const tinfl_status Status = tinfl_decompress(&pUnpack->Inflate, pUnpack->In, &InLen, pUnpack->Out, pUnpack->Out, &OutLen,
                                                     TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        if ((Status != TINFL_STATUS_DONE) || (OutLen != kSector))
        {
            Fail(kGameStoreError_Hash);
            return false;
        }
        pPage = pUnpack->Out;
    }

    const uint32_t At = kStoreStart + _Ctx.Received;
    if ((esp_flash_erase_region(NULL, At, kSector) != ESP_OK) || (esp_flash_write(NULL, pPage, At, kSector) != ESP_OK))
    {
        Fail(kGameStoreError_Flash);
        return false;
    }
    _Ctx.Received += kSector;
    SkipPages();
    return true;
}

static void Stream(const uint8_t *pMsg, const size_t Len)
{
    const uint32_t Offset = U32(pMsg + 1);
    const uint8_t *p = pMsg + kDataHead;
    uint32_t Left = Len - kDataHead;

    if ((_Ctx.State != kGameStoreState_Receiving) || (_Ctx.PagesKnown == 0) || (_Ctx.PagesKnown != _Ctx.Size / kSector))
    {
        return;
    }
    if (Offset == 0)
    {
        if (pUnpack == NULL)
        {
            pUnpack = malloc(sizeof(*pUnpack));
            if (pUnpack == NULL)
            {
                Fail(kGameStoreError_Memory);
                return;
            }
        }
        pUnpack->At = pUnpack->HeadLen = pUnpack->PackedLen = pUnpack->Packed = 0;
    }
    if ((pUnpack == NULL) || (Offset != pUnpack->At))
    {
        return;     // a piece is missing: the sender sees that nothing moves and starts the stream again
    }

    pUnpack->At += Left;
    while (Left > 0)
    {
        if (pUnpack->HeadLen < kRecordHead)
        {
            pUnpack->Head[pUnpack->HeadLen++] = *p++;
            Left--;
            if (pUnpack->HeadLen == kRecordHead)
            {
                const uint32_t Page = (uint32_t)pUnpack->Head[0] | ((uint32_t)pUnpack->Head[1] << 8);
                pUnpack->PackedLen = (uint32_t)pUnpack->Head[2] | ((uint32_t)pUnpack->Head[3] << 8);
                pUnpack->Packed = 0;
                if ((_Ctx.Received >= _Ctx.Size) || (Page * kSector != _Ctx.Received) || (pUnpack->PackedLen == 0) ||
                    (pUnpack->PackedLen > kSector))
                {
                    Fail(kGameStoreError_Hash);
                    return;
                }
            }
            continue;
        }

        const uint32_t Want = pUnpack->PackedLen - pUnpack->Packed;
        const uint32_t Now = (Left < Want) ? Left : Want;
        memcpy(&pUnpack->In[pUnpack->Packed], p, Now);
        pUnpack->Packed += Now;
        p += Now;
        Left -= Now;
        if (pUnpack->Packed == pUnpack->PackedLen)
        {
            if (!StorePacked())
            {
                return;
            }
            pUnpack->HeadLen = 0;
        }
    }
}

static void Check(void)
{
    UnpackEnd();
    if (_Ctx.State != kGameStoreState_Receiving)
    {
        return;
    }
    if (_Ctx.Received != _Ctx.Size)
    {
        Fail(kGameStoreError_Incomplete);
        return;
    }
    _Ctx.State = kGameStoreState_Checking;

    // Everything is read back from the flash, so this also finds a piece that was stored wrong.
    uint8_t *const Buf = _Ctx.Buf;
    const size_t BufLen = sizeof(_Ctx.Buf);
    uint8_t Hash[kHashLen];
    uint8_t Sum = 0;
    uint8_t WantSum = 0;
    bool Ok = true;
    mbedtls_sha256_context Sha;
    mbedtls_sha256_init(&Sha);
    Ok = (mbedtls_sha256_starts(&Sha, 0) == 0);
    for (uint32_t At = 0; Ok && (At < _Ctx.Size); At += BufLen)
    {
        Ok = (esp_flash_read(NULL, Buf, kStoreStart + At, BufLen) == ESP_OK) &&
             (mbedtls_sha256_update(&Sha, Buf, BufLen) == 0);
        if (At == 0)
        {
            for (size_t i = kHeaderStart; i < kHeaderSum; i++)
            {
                Sum = Sum - Buf[i] - 1;
            }
            WantSum = Buf[kHeaderSum];
        }
    }
    Ok = Ok && (mbedtls_sha256_finish(&Sha, Hash) == 0);
    mbedtls_sha256_free(&Sha);

    if (!Ok)
    {
        Fail(kGameStoreError_Flash);
    }
    else if (memcmp(Hash, _Ctx.Hash, kHashLen) != 0)
    {
        Fail(kGameStoreError_Hash);
    }
    else if (Sum != WantSum)
    {
        Fail(kGameStoreError_Header);
    }
    else
    {
        _Ctx.State = kGameStoreState_Ready;
    }
}

void GameStore_Handle(const uint8_t *pMsg, const size_t Len)
{
    if ((Len == 0) || _Ctx.Locked)
    {
        return;
    }

    if ((pMsg[0] == 'B') && (Len == kBeginLen))
    {
        Begin(pMsg);
    }
    else if ((pMsg[0] == 'D') && (Len > kDataHead))
    {
        Data(pMsg, Len);
    }
    else if ((pMsg[0] == 'P') && (Len > kPagesHead))
    {
        Pages(pMsg, Len);
    }
    else if ((pMsg[0] == 'S') && (Len > kDataHead))
    {
        Stream(pMsg, Len);
    }
    else if ((pMsg[0] == 'E') && (Len == 1))
    {
        Check();
    }
    else if ((pMsg[0] == 'X') && (Len == 1))
    {
        UnpackEnd();
        _Ctx.State = kGameStoreState_Empty;
        _Ctx.Error = kGameStoreError_None;
        _Ctx.Size = 0;
        _Ctx.Received = 0;
    }
}

bool GameStore_Lock(uint32_t *pSize)
{
    _Ctx.Locked = true;
    *pSize = _Ctx.Size;
    if (_Ctx.State != kGameStoreState_Ready)
    {
        _Ctx.Locked = false;
        return false;
    }
    return true;
}

void GameStore_Unlock(void)
{
    _Ctx.Locked = false;
}

bool GameStore_Read(const uint32_t Offset, uint8_t *pData, const size_t Len)
{
    return (Offset <= kStoreLen) && (Len <= kStoreLen - Offset) &&
           (esp_flash_read(NULL, pData, kStoreStart + Offset, Len) == ESP_OK);
}

void GameStore_GetStatus(GameStoreStatus_t *pStatus)
{
    *pStatus = (GameStoreStatus_t) {
        .Version = kVersion, .State = _Ctx.State, .Error = _Ctx.Error, .Size = _Ctx.Size, .Received = _Ctx.Received,
        .KnowsPages = 2,
    };
}

uint32_t GameStore_GetPercent(void)
{
    const uint32_t All = _Ctx.Size / kSector;
    const uint32_t Received = _Ctx.Received;
    if (All == 0)
    {
        return 0;
    }
    if (_Ctx.PagesKnown == 0)
    {
        return Received / (_Ctx.Size / 100);
    }
    if (_Ctx.PagesKnown != All)
    {
        return 0;   // still comparing
    }

    uint32_t Need = 0;
    uint32_t Got = 0;
    for (uint32_t Page = 0; Page < All; Page++)
    {
        if (((_Ctx.Have[Page / 8] >> (Page % 8)) & 1) == 0)
        {
            const uint32_t Start = Page * kSector;
            Need += kSector;
            Got += (Received <= Start) ? 0 : (((Received - Start) < kSector) ? (Received - Start) : kSector);
        }
    }
    return (Need == 0) ? 100 : (Got / (Need / 100));
}

void GameStore_GetMap(GameStoreMap_t *pMap)
{
    const uint32_t Known = _Ctx.PagesKnown;
    memset(pMap, 0, sizeof(*pMap));
    pMap->IsComplete = (_Ctx.State == kGameStoreState_Receiving) && (Known != 0) && (Known == _Ctx.Size / kSector);
    memcpy(pMap->Have, _Ctx.Have, sizeof(pMap->Have));
}
