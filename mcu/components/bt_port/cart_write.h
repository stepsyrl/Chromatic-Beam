#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Copies the game kept by game_store onto the cartridge, through cart_writer.v in the game chip.
typedef enum CartWriteState {
    kCartWriteState_Idle,
    kCartWriteState_Writing,
    kCartWriteState_Done,
    kCartWriteState_Failed,
} CartWriteState_t;

typedef enum CartWriteError {
    kCartWriteError_None,
    kCartWriteError_NoWriter,    // this game chip has no cartridge writer. Nothing changed
    kCartWriteError_NoCart,      // Nothing changed
    kCartWriteError_UnknownCart, // not a flash chip we know. Nothing changed
    kCartWriteError_Locked,      // the cartridge refuses to be erased. Nothing changed
    kCartWriteError_TooBig,      // Nothing changed
    kCartWriteError_NoGame,      // Nothing changed
    kCartWriteError_Lost,        // the game chip stopped answering
    kCartWriteError_Write,       // the cartridge does not keep what is written
    kCartWriteError_Memory,      // could not start. Nothing changed
    kCartWriteError_NoContact,   // it is in, but does not answer. Nothing changed
} CartWriteError_t;

typedef struct CartWriteStatus {
    CartWriteState_t State;
    CartWriteError_t Error;
    uint32_t Percent;
    uint32_t ChipID;
} CartWriteStatus_t;

typedef void (*fnCartWriteSend_t)(uint8_t Addr, const uint8_t *pData, uint8_t Len);

enum {
    kCartWrite_AddrCmd    = 0x20,
    kCartWrite_AddrData   = 0x21,
    kCartWrite_AddrNobody = 0x7F,     // nothing listens there
    kCartWrite_AddrAnswer = 0x0A,
    kCartWrite_AnswerLen  = 10,
};

typedef void (*fnCartWriteSpeed_t)(uint32_t Baud);

void CartWrite_RegisterSender(fnCartWriteSend_t fnSend);
void CartWrite_RegisterSpeed(fnCartWriteSpeed_t fnSpeed);      // changes our side of the link once everything sent is out
void CartWrite_OnAnswer(const uint8_t *pAnswer, size_t Len);
void CartWrite_OnGameMessage(const uint8_t *pMsg, size_t Len);  // hands it to game_store; a finished game is written at once
bool CartWrite_Start(void);
void CartWrite_Clear(void);     // forget a finished result
bool CartWrite_IsBusy(void);
void CartWrite_GetStatus(CartWriteStatus_t *pStatus);

// What the last write went through, so a slow one can be understood afterwards. Times in milliseconds.
typedef struct CartWriteLog {
    uint32_t Version;           // 1
    uint32_t ChipID;
    uint8_t Clocks[4];          // the link speeds in the order they are tried
    uint8_t Result[4];          // CartWriteSpeed_t for each
    uint32_t ClocksUsed;        // at the end; 0 is the normal speed
    uint32_t Retries;           // questions asked again
    uint32_t Unanswered;        // questions given up
    uint32_t Dropped;           // times the game chip said that data came too early
    uint32_t Short;             // times it had less than was sent
    uint32_t Pieces;            // of 8 bytes, sent
    uint32_t Pages;             // written, not counting the ones that stay empty
    uint32_t Erases;
    uint32_t ByPage;            // 1: this cartridge erases 4 KB alone
    uint32_t LastFlags;
    uint32_t TroubleAt;         // question << 24 | address of the first one given up
    uint32_t Speed_ms;
    uint32_t Compare_ms;
    uint32_t Erase_ms;
    uint32_t Send_ms;
    uint32_t Verify_ms;
    uint32_t Total_ms;
} CartWriteLog_t;

typedef enum CartWriteSpeed {
    kCartWriteSpeed_NotTried,
    kCartWriteSpeed_Works,
    kCartWriteSpeed_OldChip,    // the game chip does not know other speeds
    kCartWriteSpeed_NoAnswer,   // did not come through clean right after the switch
    kCartWriteSpeed_TooFast,    // the cartridge could not store that quickly
    kCartWriteSpeed_Broke,      // stopped working later on
} CartWriteSpeed_t;

void CartWrite_GetLog(CartWriteLog_t *pLog);

// Which game chip version this is, as far as writing cartridges showed since the last restart.
typedef enum CartWriteChip {
    kCartWriteChip_Unknown,
    kCartWriteChip_Old,         // no other speeds, or no writer at all
    kCartWriteChip_New,
} CartWriteChip_t;

CartWriteChip_t CartWrite_GetChip(void);
