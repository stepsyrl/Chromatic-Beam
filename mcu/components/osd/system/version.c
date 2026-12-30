#include "version.h"

#include "cart_write.h"
#include "console_name.h"
#include "lvgl.h"
#include "osd.h"
#include "osd_shared.h"

enum {
    kTextX_px    = 78,
    kTitleY_px   = 45,
    kNumberY_px  = 59,
    kDetailsY_px = 80,
};

typedef struct Version {
    lv_obj_t* pTitleObj;
    lv_obj_t* pNumberObj;
    lv_obj_t* pDetailsObj;
    CartWriteChip_t Shown;
} Version_t;

static Version_t _Ctx;

// The game chip only tells while a cartridge is open, and opening one restarts the game. So it is known after a write.
static const char* const ChipTexts[] = {
    [kCartWriteChip_Unknown] = "GAME CHIP: ?",
    [kCartWriteChip_Old]     = "GAME CHIP: OLD",
    [kCartWriteChip_New]     = "GAME CHIP: NEW",
};

static lv_obj_t* NewLabel(lv_obj_t *const pScreen, lv_style_t *const pStyle, const lv_coord_t Y_px)
{
    lv_obj_t *const pLabel = lv_label_create(pScreen);
    lv_obj_add_style(pLabel, pStyle, 0);
    lv_obj_align(pLabel, LV_ALIGN_TOP_LEFT, kTextX_px, Y_px);
    return pLabel;
}

static void SetDetails(const CartWriteChip_t eChip)
{
    lv_label_set_text_fmt(_Ctx.pDetailsObj, "%s\n%s", MOD_DATE, ChipTexts[eChip]);
    _Ctx.Shown = eChip;
}

OSD_Result_t Version_Draw(void* arg)
{
    if (arg == NULL)
    {
        return kOSD_Result_Err_NullDataPtr;
    }

    lv_obj_t *const pScreen = (lv_obj_t *const) arg;
    const CartWriteChip_t eChip = CartWrite_GetChip();

    if (_Ctx.pTitleObj == NULL)
    {
        _Ctx.pTitleObj   = NewLabel(pScreen, OSD_GetStyleTextWhite(), kTitleY_px);
        _Ctx.pNumberObj  = NewLabel(pScreen, OSD_GetStyleTextWhite_L(), kNumberY_px);
        _Ctx.pDetailsObj = NewLabel(pScreen, OSD_GetStyleTextGrey(), kDetailsY_px);
        lv_label_set_text_static(_Ctx.pTitleObj, "BLUETOOTH MOD");
        lv_label_set_text_static(_Ctx.pNumberObj, MOD_VERSION);
        SetDetails(eChip);
    }
    else if (eChip != _Ctx.Shown)
    {
        SetDetails(eChip);
    }

    lv_obj_move_foreground(_Ctx.pTitleObj);
    lv_obj_move_foreground(_Ctx.pNumberObj);
    lv_obj_move_foreground(_Ctx.pDetailsObj);

    return kOSD_Result_Ok;
}

OSD_Result_t Version_OnTransition(void* arg)
{
    (void)arg;

    lv_obj_t** ToDelete[] = { &_Ctx.pTitleObj, &_Ctx.pNumberObj, &_Ctx.pDetailsObj };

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
