#include "cart_write.h"

#include "game_store.h"

#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <stdatomic.h>
#include <string.h>

enum {
    kTask_StackDepth = 4*1024,  // [bytes]
    kTask_Priority   = 3,

    kPiece      = 8,
    kPage       = 0x1000,
    kBlock      = 0x10000,
    kMaxPages   = 512,          // of 4 KB in 2 MB
    kEraseBlock = 0x30,
    kErasePage  = 0x50,
    kAnswer_ms  = 400,
    kFastAnswer_ms = 100,
    kErase_ms   = 6000,         // the game chip itself gives up after 4 s
    kTries      = 5,
    kStalls     = 20,
    kBlockTries = 2,

    kOp_Status = 0, kOp_Open = 1, kOp_Erase = 2, kOp_Seek = 3, kOp_Crc = 4, kOp_Close = 5, kOp_Speed = 6,

    // An older game chip answers kOp_Speed too, but without this mark
    kSpeedMark  = 0x53504400,
    kGameClock  = 8388608,      // the speeds below are clocks of this for each bit
    kNumSpeeds  = 4,
    kProofs     = 16,           // questions right after a switch
    kProofRetries = 2,          // more than this asked twice: the link is not clean
    kSpeedTries = 2,            // for one speed, before it counts as bad
    kSwitchAnswer_ms = 100,
    kOpenTries  = 3,
    kOpenPause_ms = 100,
    kShortMax   = 2,            // for one page
    kSlowBaud   = 115200,
    kSwitch_ms  = 20,           // the game chip switches 4 ms after its answer
    // It goes back by itself after 1 s of silence. And a switch in the middle of a byte can stop its transmitter until a
    // 24 bit counter comes round, 2 s later: together with the questions before this, that is over too.
    kGiveUp_ms  = 1900,
    kFlushLen   = 300,          // ends any message it is stuck in

    kFlag_Present = 0x80, kFlag_Dropped = 0x40, kFlag_Verify = 0x08, kFlag_Timeout = 0x04, kFlag_Busy = 0x02, kFlag_Open = 0x01,
};

typedef struct Answer {
    uint8_t Flags;
    uint8_t Tag;
    uint32_t Next;
    uint32_t Value;
} Answer_t;

typedef struct Chip {
    uint32_t ID;
    uint32_t Mask;
    uint32_t Size;
    bool HasPages;      // can erase 4 KB alone, with command 50h
} Chip_t;

// All of these erase 64 KB with command 30h.
static const Chip_t Chips[] = {
    { .ID = 0xBFC80000, .Mask = 0xFFFF0000, .Size = 0x200000, .HasPages = true },  // SST39VF1681
    { .ID = 0xBFC90000, .Mask = 0xFFFF0000, .Size = 0x200000, .HasPages = true },  // SST39VF1682
    { .ID = 0x9D9D7E7E, .Mask = 0xFFFFFFFF, .Size = 0x400000 },  // IS29GL032
};

// 4.5, 3, 2 and 1.5 times the normal speed
static const uint8_t Speeds[kNumSpeeds] = { 16, 24, 36, 48 };

static CartWriteLog_t Log;

static struct {
    _Atomic CartWriteState_t State;
    _Atomic CartWriteError_t Error;
    atomic_uint Percent;
    atomic_uint ChipID;
    _Atomic CartWriteChip_t GameChip;
    fnCartWriteSend_t fnSend;
    fnCartWriteSpeed_t fnSpeed;
    bool IsFast;
    bool IsOldChip;
    bool LastWasLost;
    uint32_t SpeedAt;           // the first of Speeds that did not fail since the last restart
    QueueHandle_t Answers;
    StaticQueue_t AnswersCtl;
    uint8_t AnswersBuf[2 * sizeof(Answer_t)];
    uint8_t Tag;
    uint32_t Size;
    uint32_t Done;              // what takes time: pages with something in them
    uint32_t ToDo;
    uint8_t Changed[kMaxPages / 8];
    uint8_t Blank[kMaxPages / 8];
    uint8_t Buf[1024];          // also how much goes out between two looks at how far the game chip got
} _Ctx;

static uint32_t Big(const uint8_t *p, size_t Len)
{
    uint32_t v = 0;
    while (Len-- > 0)
    {
        v = (v << 8) | *p++;
    }
    return v;
}

void CartWrite_RegisterSender(const fnCartWriteSend_t fnSend)
{
    _Ctx.fnSend = fnSend;
}

void CartWrite_RegisterSpeed(const fnCartWriteSpeed_t fnSpeed)
{
    _Ctx.fnSpeed = fnSpeed;
}

void CartWrite_OnAnswer(const uint8_t *pAnswer, const size_t Len)
{
    if ((Len == kCartWrite_AnswerLen) && CartWrite_IsBusy() && ((pAnswer[0] & kFlag_Present) != 0))
    {
        const Answer_t A = { .Flags = pAnswer[0], .Tag = pAnswer[1], .Next = Big(&pAnswer[2], 3), .Value = Big(&pAnswer[6], 4) };
        (void)xQueueSend(_Ctx.Answers, &A, 0);
    }
}

// Sends one command and waits for its own answer. Commands are repeated if either gets lost, which is safe for all of them.
static bool AskTimes(const int32_t Tries, const uint8_t Op, const uint32_t Addr, const uint8_t Arg, const uint32_t Wait_ms, Answer_t *pAnswer)
{
    for (int32_t Try = 0; Try < Tries; Try++)
    {
        Log.Retries += (Try > 0) ? 1 : 0;
        const uint8_t Tag = ++_Ctx.Tag;
        const uint8_t Cmd[8] = { Op, Tag, (uint8_t)(Addr >> 16), (uint8_t)(Addr >> 8), (uint8_t)Addr, Arg, 'C', 'W' };
        (void)xQueueReset(_Ctx.Answers);
        _Ctx.fnSend(kCartWrite_AddrCmd, Cmd, sizeof(Cmd));

        const TickType_t Start = xTaskGetTickCount();
        const TickType_t Limit = pdMS_TO_TICKS(Wait_ms);
        TickType_t Used = 0;
        while ((Used < Limit) && (xQueueReceive(_Ctx.Answers, pAnswer, Limit - Used) == pdTRUE))
        {
            if ((pAnswer->Tag == Tag) && ((pAnswer->Flags & kFlag_Busy) == 0))
            {
                Log.LastFlags = pAnswer->Flags;
                return true;
            }
            if (pAnswer->Tag == Tag)
            {
                break;  // it was still busy: ask again
            }
            Used = xTaskGetTickCount() - Start;
        }
    }
    if ((Tries > 1) && (Log.Unanswered++ == 0))    // a single try is only for answers that may get lost
    {
        Log.TroubleAt = ((uint32_t)Op << 24) | Addr;
    }
    return false;
}

static bool Ask(const uint8_t Op, const uint32_t Addr, const uint8_t Arg, const uint32_t Wait_ms, Answer_t *pAnswer)
{
    return AskTimes(kTries, Op, Addr, Arg, Wait_ms, pAnswer);
}

static uint32_t Now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void GoSlow(void)
{
    _Ctx.fnSpeed(kSlowBaud);
    _Ctx.IsFast = false;
}

// The fast link did not work out. The game chip notices by itself; wait for that and start clean.
static void LeaveFast(void)
{
    static const uint8_t Zero[8] = {0};
    GoSlow();
    vTaskDelay(pdMS_TO_TICKS(kGiveUp_ms));
    for (int32_t i = 0; i < kFlushLen; i += sizeof(Zero))
    {
        _Ctx.fnSend(kCartWrite_AddrNobody, Zero, sizeof(Zero));
    }
}

static void SpeedFailed(const CartWriteSpeed_t eWhy)
{
    if (_Ctx.SpeedAt < kNumSpeeds)
    {
        Log.Result[_Ctx.SpeedAt++] = eWhy;
    }
}

static bool Command(const uint8_t Op, const uint32_t Addr, const uint8_t Arg, const uint32_t Wait_ms, Answer_t *pAnswer)
{
    if (Ask(Op, Addr, Arg, Wait_ms, pAnswer))
    {
        return true;
    }
    if (!_Ctx.IsFast)
    {
        return false;
    }
    SpeedFailed(kCartWriteSpeed_Broke);
    LeaveFast();
    return Ask(Op, Addr, Arg, Wait_ms, pAnswer);
}

// Asks for another speed at the present one and changes to it. 0 is the normal speed.
// The game chip switches 4 ms after it decided to answer. If it was still busy sending something else, its answer goes out
// too late, half at the new speed, and is lost. So no answer does not mean no: the caller finds out by using the new speed.
static bool Switch(const uint32_t Clocks)
{
    Answer_t A;
    if (AskTimes(1, kOp_Speed, 0, (uint8_t)Clocks, kSwitchAnswer_ms, &A))
    {
        if ((A.Flags & kFlag_Open) == 0)
        {
            return false;
        }
        if (A.Value != (kSpeedMark | Clocks))
        {
            _Ctx.IsOldChip = true;
            _Ctx.GameChip = kCartWriteChip_Old;
            return false;
        }
        _Ctx.GameChip = kCartWriteChip_New;
        vTaskDelay(pdMS_TO_TICKS(kSwitch_ms));
    }
    _Ctx.fnSpeed((Clocks == 0) ? kSlowBaud : (kGameClock / Clocks));
    _Ctx.IsFast = (Clocks != 0);
    return true;
}

// True if questions and answers get through at the present speed.
static bool IsClean(void)
{
    Answer_t A;
    const uint32_t Before = Log.Retries;
    for (int32_t i = 0; i < kProofs; i++)
    {
        if (!Ask(kOp_Status, 0, 0, kFastAnswer_ms, &A) || (Log.Retries - Before > kProofRetries))
        {
            return false;
        }
    }
    return true;
}

// Only faster: whatever goes wrong here, the write goes on at the normal speed.
static void TryFast(void)
{
    const uint32_t Start = Now_ms();
    int32_t Try = 0;
    while ((_Ctx.fnSpeed != NULL) && !_Ctx.IsFast && !_Ctx.IsOldChip && (_Ctx.SpeedAt < kNumSpeeds))
    {
        if (!Switch(Speeds[_Ctx.SpeedAt]))
        {
            Log.Result[_Ctx.SpeedAt] = _Ctx.IsOldChip ? kCartWriteSpeed_OldChip : kCartWriteSpeed_NotTried;
            break;
        }
        if (IsClean())
        {
            _Ctx.GameChip = kCartWriteChip_New;     // even if its answer got lost
            Log.Result[_Ctx.SpeedAt] = kCartWriteSpeed_Works;
            break;
        }
        LeaveFast();
        if (++Try >= kSpeedTries)   // the first time, the question itself may have been lost
        {
            SpeedFailed(kCartWriteSpeed_NoAnswer);
            Try = 0;
        }
    }
    Log.Speed_ms += Now_ms() - Start;
}

// The link works but the data does not get stored. The next speed is asked for at this one, without waiting.
static void StepDown(void)
{
    const uint32_t Start = Now_ms();
    SpeedFailed(kCartWriteSpeed_TooFast);
    const uint32_t Clocks = (_Ctx.SpeedAt < kNumSpeeds) ? Speeds[_Ctx.SpeedAt] : 0;
    if (!Switch(Clocks) || !IsClean())
    {
        LeaveFast();    // the next page tries again
    }
    else if (Clocks != 0)
    {
        Log.Result[_Ctx.SpeedAt] = kCartWriteSpeed_Works;
    }
    Log.Speed_ms += Now_ms() - Start;
}

static uint32_t StoredCrc(const uint32_t Page)
{
    uint32_t Crc = 0;
    for (uint32_t At = 0; At < kPage; At += sizeof(_Ctx.Buf))
    {
        if (!GameStore_Read(Page + At, _Ctx.Buf, sizeof(_Ctx.Buf)))
        {
            memset(_Ctx.Buf, 0, sizeof(_Ctx.Buf));
        }
        Crc = esp_rom_crc32_le(Crc, _Ctx.Buf, sizeof(_Ctx.Buf));
    }
    return Crc;
}

static uint32_t EmptyCrc(void)
{
    uint32_t Crc = 0;
    memset(_Ctx.Buf, 0xFF, sizeof(_Ctx.Buf));
    for (uint32_t At = 0; At < kPage; At += sizeof(_Ctx.Buf))
    {
        Crc = esp_rom_crc32_le(Crc, _Ctx.Buf, sizeof(_Ctx.Buf));
    }
    return Crc;
}

// 16 pages: two bytes of the map
static bool BlockChanged(const uint32_t Block)
{
    return (_Ctx.Changed[Block / kPage / 8] | _Ctx.Changed[(Block / kPage / 8) + 1]) != 0;
}

// Pages that stay empty are done as soon as they are erased, so they do not count for the percentage
static uint32_t Work(const uint32_t Page)
{
    return (((_Ctx.Blank[Page / kPage / 8] >> (Page / kPage % 8)) & 1) != 0) ? 0 : kPage;
}

static bool IsChanged(const uint32_t Page)
{
    return ((_Ctx.Changed[Page / kPage / 8] >> (Page / kPage % 8)) & 1) != 0;
}

static CartWriteError_t CheckEmpty(const uint32_t Page)
{
    Answer_t A;
    if (!Command(kOp_Crc, Page, 0, kAnswer_ms, &A))
    {
        return kCartWriteError_Lost;
    }
    return (A.Value == EmptyCrc()) ? kCartWriteError_None : kCartWriteError_Write;
}

// Only the first page is compared here. The game chip compares every byte it writes, and pages that stay empty are
// compared when their turn comes.
static CartWriteError_t Erase(const uint32_t Start, const uint32_t Len)
{
    Answer_t A;
    const uint32_t Since = Now_ms();
    const bool Answered = Command(kOp_Erase, Start, (Len == kBlock) ? kEraseBlock : kErasePage, kErase_ms, &A);
    Log.Erase_ms += Now_ms() - Since;
    Log.Erases++;
    if (!Answered)
    {
        return kCartWriteError_Lost;
    }
    if ((A.Flags & kFlag_Timeout) != 0)
    {
        return kCartWriteError_Write;
    }
    return CheckEmpty(Start);
}

// Writes one 4 KB page into erased flash and compares it with the stored game.
static CartWriteError_t WritePage(const uint32_t Page)
{
    Answer_t A;
    if (StoredCrc(Page) == EmptyCrc())
    {
        return CheckEmpty(Page);
    }
    if (!_Ctx.IsFast)
    {
        TryFast();
    }
    uint32_t Since = Now_ms();
    int32_t Short = 0;
    if (!Command(kOp_Seek, Page, 0, kAnswer_ms, &A) || (A.Next != Page))
    {
        return kCartWriteError_Lost;
    }

    uint32_t At = Page;
    int32_t Stalls = 0;
    while (At < Page + kPage)
    {
        // At is always a multiple of the piece length, but after a loss not of the buffer length
        const uint32_t Len = sizeof(_Ctx.Buf) - (At % sizeof(_Ctx.Buf));
        if (!GameStore_Read(At, _Ctx.Buf, Len))
        {
            return kCartWriteError_NoGame;
        }
        for (uint32_t i = 0; i < Len; i += kPiece)
        {
            uint8_t Piece[2 + kPiece] = { (uint8_t)((At + i) >> 11), (uint8_t)((At + i) >> 3) };
            memcpy(&Piece[2], &_Ctx.Buf[i], kPiece);
            _Ctx.fnSend(kCartWrite_AddrData, Piece, sizeof(Piece));
        }
        Log.Pieces += Len / kPiece;

        if (!Command(kOp_Status, 0, 0, kAnswer_ms, &A))
        {
            return kCartWriteError_Lost;
        }
        if ((A.Flags & kFlag_Open) == 0)
        {
            return kCartWriteError_Lost;
        }
        if ((A.Flags & (kFlag_Verify | kFlag_Timeout)) != 0)
        {
            return kCartWriteError_Write;
        }
        // It counts on past a lost piece only if we send that one again.
        if ((A.Next < At) || (A.Next > At + Len) || ((A.Next % kPiece) != 0))
        {
            return kCartWriteError_Lost;
        }
        Stalls = (A.Next == At) ? Stalls + 1 : 0;   // losing some is fine as long as it moves on
        if (Stalls > kStalls)
        {
            return kCartWriteError_Lost;
        }
        const bool IsShort = (A.Next < At + Len);
        const bool IsDropped = ((A.Flags & kFlag_Dropped) != 0);
        At = A.Next;
        Log.Short += IsShort ? 1 : 0;
        Log.Dropped += IsDropped ? 1 : 0;
        Short += IsShort ? 1 : 0;
        if (IsShort && _Ctx.IsFast && (IsDropped || (Short > kShortMax)))
        {
            StepDown();
            Short = 0;
        }
        if (IsDropped && (At < Page + kPage) && (!Command(kOp_Seek, At, 0, kAnswer_ms, &A) || (A.Next != At)))
        {
            return kCartWriteError_Lost;    // this also clears the mark
        }
    }
    Log.Send_ms += Now_ms() - Since;
    Log.Pages++;

    Since = Now_ms();
    if (!Command(kOp_Crc, Page, 0, kAnswer_ms, &A))
    {
        return kCartWriteError_Lost;
    }
    Log.Verify_ms += Now_ms() - Since;
    if (A.Value != StoredCrc(Page))
    {
        return kCartWriteError_Write;
    }

    _Ctx.Done += kPage;
    _Ctx.Percent = (_Ctx.Done >= _Ctx.ToDo) ? 99 : (_Ctx.Done * 100 / _Ctx.ToDo);
    return kCartWriteError_None;
}

// First is 0, or one page to leave the start of the game out.
static CartWriteError_t WriteBlock(const uint32_t Block, const uint32_t First, bool IsErased)
{
    CartWriteError_t eError = kCartWriteError_None;
    const uint32_t End = (Block + kBlock < _Ctx.Size) ? Block + kBlock : _Ctx.Size;
    const uint32_t DoneBefore = _Ctx.Done;

    for (int32_t Try = 0; Try < kBlockTries; Try++)
    {
        eError = IsErased ? kCartWriteError_None : Erase(Block, kBlock);
        IsErased = false;
        _Ctx.Done = DoneBefore;
        for (uint32_t Page = Block + First; (eError == kCartWriteError_None) && (Page < End); Page += kPage)
        {
            eError = WritePage(Page);
        }
        if (eError != kCartWriteError_Write)
        {
            break;  // fine, or something a new try cannot mend
        }
    }
    return eError;
}

// Erases one page, and writes it unless it stays empty.
static CartWriteError_t RenewPage(const uint32_t Page, bool IsErased)
{
    CartWriteError_t eError = kCartWriteError_None;
    for (int32_t Try = 0; Try < kBlockTries; Try++)
    {
        eError = IsErased ? kCartWriteError_None : Erase(Page, kPage);
        IsErased = false;
        if (eError == kCartWriteError_None)
        {
            eError = WritePage(Page);
        }
        if (eError != kCartWriteError_Write)
        {
            break;
        }
    }
    return eError;
}

// Compares the whole cartridge with the game first. Every page is compared, so nothing is assumed about what is on it.
static CartWriteError_t FindChanges(bool *pAny)
{
    Answer_t A;
    const uint32_t Empty = EmptyCrc();
    memset(_Ctx.Changed, 0, sizeof(_Ctx.Changed));
    memset(_Ctx.Blank, 0, sizeof(_Ctx.Blank));
    _Ctx.ToDo = 0;
    *pAny = false;
    for (uint32_t Page = 0; Page < _Ctx.Size; Page += kPage)
    {
        if (!Command(kOp_Crc, Page, 0, kAnswer_ms, &A))
        {
            return kCartWriteError_Lost;
        }
        const uint32_t Stored = StoredCrc(Page);
        if (Stored == Empty)
        {
            _Ctx.Blank[Page / kPage / 8] |= (uint8_t)(1u << (Page / kPage % 8));
        }
        if (A.Value != Stored)
        {
            *pAny = true;
            _Ctx.Changed[Page / kPage / 8] |= (uint8_t)(1u << (Page / kPage % 8));
            _Ctx.ToDo += Work(Page);
        }
    }
    return kCartWriteError_None;
}

static CartWriteError_t WriteAll(bool *pIsOpen)
{
    Answer_t A;
    if (!Command(kOp_Status, 0, 0, kAnswer_ms, &A))
    {
        _Ctx.GameChip = kCartWriteChip_Old;
        return kCartWriteError_NoWriter;
    }
    // All ones or all zeros: nothing drives the bus, so the contacts are bad. It may only be for a moment.
    for (int32_t Try = 0; Try < kOpenTries; Try++)
    {
        if (!Command(kOp_Open, 0, 0, kAnswer_ms, &A) || ((A.Flags & kFlag_Open) == 0))
        {
            return kCartWriteError_NoCart;
        }
        *pIsOpen = true;
        if ((A.Value != 0xFFFFFFFF) && (A.Value != 0))
        {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(kOpenPause_ms));
    }
    _Ctx.ChipID = A.Value;

    const Chip_t *pChip = NULL;
    for (size_t i = 0; i < sizeof(Chips) / sizeof(Chips[0]); i++)
    {
        if ((A.Value & Chips[i].Mask) == Chips[i].ID)
        {
            pChip = &Chips[i];
        }
    }
    if (pChip == NULL)
    {
        return ((A.Value == 0xFFFFFFFF) || (A.Value == 0)) ? kCartWriteError_NoContact : kCartWriteError_UnknownCart;
    }
    if (_Ctx.Size > pChip->Size)
    {
        return kCartWriteError_TooBig;
    }

    TryFast();
    const uint32_t Since = Now_ms();
    bool IsAny = false;
    CartWriteError_t eError = FindChanges(&IsAny);
    Log.Compare_ms = Now_ms() - Since;
    if ((eError != kCartWriteError_None) || !IsAny)
    {
        return eError;      // it may hold exactly this game already
    }

    // The start of the game is erased first and written last, even if it did not change. Until then the cartridge holds
    // no game that looks complete.
    if (!IsChanged(0))
    {
        _Ctx.Changed[0] |= 1;
        _Ctx.ToDo += Work(0);
    }

    // Compare one page before and after the first erase: a locked cartridge is left as it was.
    if (!Command(kOp_Crc, 0, 0, kAnswer_ms, &A))
    {
        return kCartWriteError_Lost;
    }
    const uint32_t Before = A.Value;
    bool ByPage = pChip->HasPages;
    Log.ByPage = ByPage ? 1 : 0;
    if (ByPage)
    {
        eError = Erase(0, kPage);
        if ((eError == kCartWriteError_Write) && Command(kOp_Crc, 0, 0, kAnswer_ms, &A) && (A.Value == Before))
        {
            ByPage = false;     // locked, or it only knows blocks after all: the block way finds out
        }
    }
    if (!ByPage)
    {
        Log.ByPage = 0;
        _Ctx.ToDo = 0;
        for (uint32_t Page = 0; Page < _Ctx.Size; Page += kPage)
        {
            _Ctx.ToDo += BlockChanged(Page & ~(uint32_t)(kBlock - 1)) ? Work(Page) : 0;
        }
        eError = Erase(0, kBlock);
    }
    if (eError == kCartWriteError_Write)
    {
        return (Command(kOp_Crc, 0, 0, kAnswer_ms, &A) && (A.Value == Before)) ? kCartWriteError_Locked : eError;
    }

    if (ByPage)
    {
        for (uint32_t Page = kPage; (eError == kCartWriteError_None) && (Page < _Ctx.Size); Page += kPage)
        {
            if (IsChanged(Page))
            {
                eError = RenewPage(Page, false);
            }
        }
        return (eError == kCartWriteError_None) ? RenewPage(0, true) : eError;
    }

    if (eError == kCartWriteError_None)
    {
        eError = WriteBlock(0, kPage, true);
    }
    for (uint32_t Block = kBlock; (eError == kCartWriteError_None) && (Block < _Ctx.Size); Block += kBlock)
    {
        if (BlockChanged(Block))
        {
            eError = WriteBlock(Block, 0, false);
        }
    }
    if (eError == kCartWriteError_None)
    {
        eError = WritePage(0);
    }
    return eError;
}

// Restarts the game. If this gets lost, the game chip does it by itself after 16 s.
static void Close(void)
{
    Answer_t A;
    if (_Ctx.IsFast)
    {
        // Closing also ends the fast link, so this answer can get lost like the one in Switch
        (void)AskTimes(1, kOp_Close, 0, 0, kSwitchAnswer_ms, &A);
        vTaskDelay(pdMS_TO_TICKS(kSwitch_ms));
        GoSlow();
        if (Ask(kOp_Status, 0, 0, kAnswer_ms, &A) && ((A.Flags & kFlag_Open) == 0))
        {
            return;
        }
    }
    (void)Ask(kOp_Close, 0, 0, kAnswer_ms, &A);
}

static void Task(void *arg)
{
    (void)arg;

    const uint32_t Start = Now_ms();
    memset(&Log, 0, sizeof(Log));
    Log.Version = 1;
    memcpy(Log.Clocks, Speeds, sizeof(Log.Clocks));
    if (_Ctx.LastWasLost)
    {
        _Ctx.SpeedAt = 0;   // a cartridge pulled out makes every speed look bad
    }

    bool IsOpen = false;
    CartWriteError_t eError = WriteAll(&IsOpen);
    _Ctx.LastWasLost = (eError == kCartWriteError_Lost);
    Log.ChipID = _Ctx.ChipID;
    Log.ClocksUsed = _Ctx.IsFast ? Speeds[_Ctx.SpeedAt] : 0;
    if (IsOpen)
    {
        Close();
    }

    Log.Total_ms = Now_ms() - Start;
    GameStore_Unlock();
    _Ctx.Error = eError;
    if (eError == kCartWriteError_None)
    {
        _Ctx.Percent = 100;
    }
    _Ctx.State = (eError == kCartWriteError_None) ? kCartWriteState_Done : kCartWriteState_Failed;
    vTaskDelete(NULL);
}

bool CartWrite_Start(void)
{
    if (CartWrite_IsBusy() || (_Ctx.fnSend == NULL))
    {
        return false;
    }
    if (_Ctx.Answers == NULL)
    {
        _Ctx.Answers = xQueueCreateStatic(2, sizeof(Answer_t), _Ctx.AnswersBuf, &_Ctx.AnswersCtl);
    }

    _Ctx.Percent = 0;
    _Ctx.Done = 0;
    _Ctx.ChipID = 0;
    _Ctx.Error = kCartWriteError_None;
    if (!GameStore_Lock(&_Ctx.Size))
    {
        _Ctx.Error = kCartWriteError_NoGame;
        _Ctx.State = kCartWriteState_Failed;
        return false;
    }
    _Ctx.State = kCartWriteState_Writing;
    if (xTaskCreate(Task, "cart_write", kTask_StackDepth, NULL, kTask_Priority, NULL) != pdPASS)
    {
        GameStore_Unlock();
        _Ctx.Error = kCartWriteError_Memory;
        _Ctx.State = kCartWriteState_Failed;
        return false;
    }
    return true;
}

// Sending a game is the order to put it on the cartridge, so nothing is asked on the way.
void CartWrite_OnGameMessage(const uint8_t *pMsg, const size_t Len)
{
    GameStoreStatus_t Before;
    GameStoreStatus_t After;
    GameStore_GetStatus(&Before);
    GameStore_Handle(pMsg, Len);
    GameStore_GetStatus(&After);

    if (After.State == Before.State)
    {
        return;
    }
    if (After.State == kGameStoreState_Ready)
    {
        (void)CartWrite_Start();
    }
    else
    {
        CartWrite_Clear();  // a new game is coming: the last result is old news
    }
}

void CartWrite_Clear(void)
{
    if (!CartWrite_IsBusy())
    {
        _Ctx.State = kCartWriteState_Idle;
    }
}

bool CartWrite_IsBusy(void)
{
    return _Ctx.State == kCartWriteState_Writing;
}

void CartWrite_GetStatus(CartWriteStatus_t *pStatus)
{
    *pStatus = (CartWriteStatus_t) {
        .State = _Ctx.State, .Error = _Ctx.Error, .Percent = _Ctx.Percent, .ChipID = _Ctx.ChipID,
    };
}

CartWriteChip_t CartWrite_GetChip(void)
{
    return _Ctx.GameChip;
}

void CartWrite_GetLog(CartWriteLog_t *pLog)
{
    *pLog = Log;
}
