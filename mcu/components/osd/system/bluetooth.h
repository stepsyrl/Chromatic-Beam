#pragma once

#include "osd_shared.h"

OSD_Result_t Bluetooth_Draw(void* arg);
OSD_Result_t Bluetooth_OnButton(const Button_t Button, const ButtonState_t State, void *arg);
OSD_Result_t Bluetooth_OnTransition(void* arg);
