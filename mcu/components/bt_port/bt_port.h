#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum BtPortState {
    kBtPortState_Off,
    kBtPortState_Starting,
    kBtPortState_Waiting,     // visible, nobody connected
    kBtPortState_Linking,     // connected, not proven yet
    kBtPortState_ShowCode,    // connected, the computer must type the code
    kBtPortState_Connected,   // encrypted and paired with a code
    kBtPortState_Stopping,
    kBtPortState_Failed,      // could not start
} BtPortState_t;

void BtPort_TurnOn(void);
void BtPort_TurnOff(void);

// True from TurnOn until the radio is fully shut down: the chip must not sleep meanwhile.
bool BtPort_IsActive(void);
BtPortState_t BtPort_GetState(void);
uint32_t BtPort_GetCode(void);

// The Bluetooth page calls this whenever it is drawn. New pairings are refused unless it is showing.
void BtPort_PageIsShowing(void);
