#include "bluetooth.h"

#include "bt_port.h"
#include "cart_write.h"
#include "console_name.h"
#include "game_store.h"
#include "lvgl.h"
#include "osd.h"
#include "osd_shared.h"

#include <string.h>

enum {
    kTextX_px  = 78,
    kTitleY_px = 45,
    kCodeY_px  = 59,
    kHelpY_px  = 80,
};

// What the page shows. Titles and help are constant texts, so comparing pointers is enough.
typedef struct View {
    const char* pTitle;
    const char* pHelp;
    char Big[8];
} View_t;

typedef struct Bluetooth {
    lv_obj_t* pTitleObj;
    lv_obj_t* pCodeObj;
    lv_obj_t* pHelpObj;
    View_t Shown;
} Bluetooth_t;

static Bluetooth_t _Ctx;

static const View_t RadioTexts[] = {
    [kBtPortState_Off]       = { "OFF",          "A: TURN ON" },
    [kBtPortState_Starting]  = { "STARTING...",  "" },
    [kBtPortState_Waiting]   = { "ON",           CONSOLE_LOOK_FOR "\nA: TURN OFF" },
    [kBtPortState_Linking]   = { "LINKING...",   "A: TURN OFF" },
    [kBtPortState_ShowCode]  = { "YOUR CODE:",   "TYPE IT ON\nTHE PC" },
    [kBtPortState_Connected] = { "CONNECTED",    "A: TURN OFF" },
    [kBtPortState_Stopping]  = { "STOPPING...",  "" },
    [kBtPortState_Failed]    = { "ERROR",        "A: TRY AGAIN" },
};

static const char* const WriteErrors[] = {
    [kCartWriteError_None]        = "",
    [kCartWriteError_NoWriter]    = "NEEDS THE\nNEW GAME CHIP\nA: RETRY B: OK",
    [kCartWriteError_NoCart]      = "NO CARTRIDGE\nA: RETRY B: OK",
    [kCartWriteError_UnknownCart] = "UNKNOWN\nCARTRIDGE\nA: RETRY B: OK",
    [kCartWriteError_Locked]      = "CARTRIDGE IS\nLOCKED\nA: RETRY B: OK",
    [kCartWriteError_TooBig]      = "GAME TOO BIG\nA: RETRY B: OK",
    [kCartWriteError_NoGame]      = "NO GAME\nA: RETRY B: OK",
    [kCartWriteError_Lost]        = "GAME CHIP\nSTOPPED\nA: RETRY B: OK",
    [kCartWriteError_Memory]      = "NOT ENOUGH\nMEMORY\nA: RETRY B: OK",
    [kCartWriteError_NoContact]   = "CLEAN THE\nCARTRIDGE\nA: RETRY B: OK",
    [kCartWriteError_Write]       = "CARTRIDGE\nERROR\nA: RETRY B: OK",
};

// Somebody new is connecting: their code matters more than a saved game.
static bool IsPairing(const BtPortState_t eState)
{
    return (eState == kBtPortState_Linking) || (eState == kBtPortState_ShowCode);
}

static View_t GetView(void)
{
    const BtPortState_t eState = BtPort_GetState();
    GameStoreStatus_t Game;
    GameStore_GetStatus(&Game);
    CartWriteStatus_t Write;
    CartWrite_GetStatus(&Write);

    View_t View = RadioTexts[eState];

    if (Write.State == kCartWriteState_Writing)
    {
        View = (View_t){ "WRITING", "DON'T TURN\nIT OFF" };
        lv_snprintf(View.Big, sizeof(View.Big), "%u%%", (unsigned)Write.Percent);
    }
    else if (IsPairing(eState))
    {
        if (eState == kBtPortState_ShowCode)
        {
            const uint32_t Code = BtPort_GetCode();
            lv_snprintf(View.Big, sizeof(View.Big), "%03u %03u", (unsigned)((Code / 1000) % 1000), (unsigned)(Code % 1000));
        }
    }
    else if (Write.State == kCartWriteState_Done)
    {
        View = (View_t){ "DONE!", "GAME IS ON\nTHE CARTRIDGE\nA: OK" };
    }
    else if (Write.State == kCartWriteState_Failed)
    {
        View = (View_t){ "FAILED", WriteErrors[Write.Error] };
    }
    else if (eState == kBtPortState_Connected)
    {
        if (Game.State == kGameStoreState_Receiving)
        {
            const uint32_t Percent = MIN(GameStore_GetPercent(), 100);
            View.pTitle = "RECEIVING";
            lv_snprintf(View.Big, sizeof(View.Big), "%u%%", (unsigned)Percent);
        }
        else if (Game.State == kGameStoreState_Checking)
        {
            View.pTitle = "CHECKING...";
        }
        else if (Game.State == kGameStoreState_Bad)
        {
            View.pTitle = "BAD GAME";
        }
    }

    return View;
}

static lv_obj_t* NewLabel(lv_obj_t *const pScreen, lv_style_t *const pStyle, const lv_coord_t Y_px)
{
    lv_obj_t *const pLabel = lv_label_create(pScreen);
    lv_obj_add_style(pLabel, pStyle, 0);
    lv_obj_align(pLabel, LV_ALIGN_TOP_LEFT, kTextX_px, Y_px);
    return pLabel;
}

OSD_Result_t Bluetooth_Draw(void* arg)
{
    if (arg == NULL)
    {
        return kOSD_Result_Err_NullDataPtr;
    }

    // Pages are drawn even while the menu is closed. Only count this one when it can be seen.
    if (OSD_IsVisible())
    {
        BtPort_PageIsShowing();
    }

    lv_obj_t *const pScreen = (lv_obj_t *const) arg;

    const View_t View = GetView();
    const bool IsNew = (_Ctx.pTitleObj == NULL);

    if (IsNew)
    {
        _Ctx.pTitleObj = NewLabel(pScreen, OSD_GetStyleTextWhite(), kTitleY_px);
        _Ctx.pCodeObj  = NewLabel(pScreen, OSD_GetStyleTextWhite_L(), kCodeY_px);
        _Ctx.pHelpObj  = NewLabel(pScreen, OSD_GetStyleTextGrey(), kHelpY_px);
    }

    if (IsNew || (View.pTitle != _Ctx.Shown.pTitle) || (View.pHelp != _Ctx.Shown.pHelp) || (strcmp(View.Big, _Ctx.Shown.Big) != 0))
    {
        _Ctx.Shown = View;
        lv_label_set_text_static(_Ctx.pTitleObj, View.pTitle);
        lv_label_set_text_static(_Ctx.pHelpObj, View.pHelp);
        lv_label_set_text(_Ctx.pCodeObj, View.Big);
    }

    lv_obj_move_foreground(_Ctx.pTitleObj);
    lv_obj_move_foreground(_Ctx.pCodeObj);
    lv_obj_move_foreground(_Ctx.pHelpObj);

    return kOSD_Result_Ok;
}

OSD_Result_t Bluetooth_OnButton(const Button_t Button, const ButtonState_t State, void *arg)
{
    (void)arg;

    if ((State != kButtonState_Pressed) || ((Button != kButton_A) && (Button != kButton_B)))
    {
        return kOSD_Result_Ok;
    }
    const bool IsA = (Button == kButton_A);

    const BtPortState_t eState = BtPort_GetState();
    CartWriteStatus_t Write;
    CartWrite_GetStatus(&Write);

    // Same order as the page: a button only ever does what the screen says.
    if (Write.State == kCartWriteState_Writing)
    {
        return kOSD_Result_Ok;
    }
    else if (!IsPairing(eState) && (Write.State != kCartWriteState_Idle))
    {
        if (IsA && (Write.State == kCartWriteState_Failed))
        {
            (void)CartWrite_Start();
        }
        else
        {
            CartWrite_Clear();
        }
    }
    else if (IsA && (eState != kBtPortState_Starting) && (eState != kBtPortState_Stopping))
    {
        if (BtPort_IsActive())
        {
            BtPort_TurnOff();
        }
        else
        {
            BtPort_TurnOn();
        }
    }

    return kOSD_Result_Ok;
}

OSD_Result_t Bluetooth_OnTransition(void* arg)
{
    (void)arg;

    lv_obj_t** ToDelete[] = { &_Ctx.pTitleObj, &_Ctx.pCodeObj, &_Ctx.pHelpObj };

    for (size_t i = 0; i < ARRAY_SIZE(ToDelete); i++)
    {
        if (*ToDelete[i] != NULL)
        {
            lv_obj_del(*ToDelete[i]);
            *(ToDelete[i]) = NULL;
        }
    }

    return kOSD_Result_Ok;
}
