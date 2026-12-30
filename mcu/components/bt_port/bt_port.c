// Bluetooth LE port. Off until the user turns it on in SYSTEM > BLUETOOTH, and off again after a restart.
// Only a computer paired with the 6-digit code shown on the screen can send or read anything.
#include "bt_port.h"

#include "cart_write.h"
#include "console_name.h"
#include "game_store.h"

#include "esp_bt.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include <stdatomic.h>
#include <string.h>

enum {
    kCtlTask_StackDepth = 4*1024,   // [bytes]
    kCtlTask_Priority   = 3,
    kCtlTick_ms         = 200,
    kPageFresh_ms       = 500,      // the page redraws about every 30 ms while it shows
    kUnproven_ms        = 60*1000,  // a connection that never proves itself is dropped
    kNobody_ms          = 5*60*1000,// nobody connected: turn off to save battery
    kRxQueueLen         = 8,
    kRoomSlice_ms       = 20,
    kRoomTries          = 50,       // about a second for one flash sector
    kDataLen            = 251,      // the longest packet Bluetooth 4.2 has
    kDataTime_us        = 2120,
    kMinKeySize         = 16,
};

typedef struct BtPortMsg {
    uint16_t Len;
    uint8_t Data[244];
} BtPortMsg_t;

void ble_store_config_init(void);

static _Atomic BtPortState_t State = kBtPortState_Off;
static atomic_bool IsActive;
static atomic_bool StopRequested;
static atomic_uint PairCode;
static atomic_uint PageSeen_ms;
static atomic_uint Conn = BLE_HS_CONN_HANDLE_NONE;

static QueueHandle_t RxQueue;
static StaticQueue_t RxQueueCtl;
static uint8_t RxQueueBuf[kRxQueueLen * sizeof(BtPortMsg_t)];
static uint8_t OwnAddrType;
static uint16_t StatHandle;
static uint16_t MapHandle;
static atomic_uint SumsWaiting;  // checksums in the queue: until they are compared, the map is an old one
static atomic_uint NextRead;     // 'M' or 'L': what the next status read gives in place of the status, once

static const ble_uuid128_t SvcId = BLE_UUID128_INIT(0x01,0x9a,0x5c,0x1e,0x77,0x42,0x4b,0x8f,0xa1,0x3d,0x6e,0x20,0x00,0x00,0x4d,0x43);
static const ble_uuid128_t RxId  = BLE_UUID128_INIT(0x01,0x9a,0x5c,0x1e,0x77,0x42,0x4b,0x8f,0xa1,0x3d,0x6e,0x20,0x01,0x00,0x4d,0x43);
static const ble_uuid128_t StId  = BLE_UUID128_INIT(0x01,0x9a,0x5c,0x1e,0x77,0x42,0x4b,0x8f,0xa1,0x3d,0x6e,0x20,0x02,0x00,0x4d,0x43);

static const ble_uuid128_t MapId = BLE_UUID128_INIT(0x01,0x9a,0x5c,0x1e,0x77,0x42,0x4b,0x8f,0xa1,0x3d,0x6e,0x20,0x03,0x00,0x4d,0x43);

static void Advertise(void);

static void GetMap(GameStoreMap_t *pMap)
{
    const bool IsOld = (SumsWaiting != 0);  // looked at first: they are counted off after the compare
    GameStore_GetMap(pMap);
    pMap->IsComplete = (pMap->IsComplete && !IsOld) ? 1 : 0;
}

static uint32_t Now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool PageShowing(void)
{
    return (Now_ms() - PageSeen_ms) < kPageFresh_ms;
}

static int OnAccess(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *c, void *arg)
{
    (void)conn;
    (void)arg;

    if (attr == StatHandle)
    {
        // Works for computers that only remember the older list of characteristics too
        const uint32_t Want = atomic_exchange(&NextRead, 0);
        if (Want == 'M')
        {
            GameStoreMap_t Map;
            GetMap(&Map);
            return (os_mbuf_append(c->om, &Map, sizeof(Map)) == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        if (Want == 'L')
        {
            CartWriteLog_t Log;
            CartWrite_GetLog(&Log);
            return (os_mbuf_append(c->om, &Log, sizeof(Log)) == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }

        struct __attribute__((packed)) { GameStoreStatus_t Game; uint32_t FreeHeap; uint32_t MinFreeHeap; uint8_t Cart[4]; } Status;
        GameStore_GetStatus(&Status.Game);
        Status.FreeHeap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        Status.MinFreeHeap = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        CartWriteStatus_t Write;
        CartWrite_GetStatus(&Write);
        Status.Cart[0] = (uint8_t)Write.State;
        Status.Cart[1] = (uint8_t)Write.Error;
        Status.Cart[2] = (uint8_t)Write.Percent;
        Status.Cart[3] = 1;     // this firmware writes a finished game by itself
        return (os_mbuf_append(c->om, &Status, sizeof(Status)) == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }

    if (attr == MapHandle)
    {
        GameStoreMap_t Map;
        GetMap(&Map);
        return (os_mbuf_append(c->om, &Map, sizeof(Map)) == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }

    BtPortMsg_t Msg;
    if (ble_hs_mbuf_to_flat(c->om, Msg.Data, sizeof(Msg.Data), &Msg.Len) != 0)
    {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    if ((Msg.Len == 1) && ((Msg.Data[0] == 'M') || (Msg.Data[0] == 'L')))
    {
        NextRead = Msg.Data[0];
        return 0;
    }

    const bool IsSums = (Msg.Len > 0) && (Msg.Data[0] == 'P');
    if (IsSums)
    {
        SumsWaiting++;
    }

    // Waiting here is what slows a fast sender down: the radio takes no more until this returns.
    for (int32_t Try = 0; (Try < kRoomTries) && !StopRequested; Try++)
    {
        if (xQueueSend(RxQueue, &Msg, pdMS_TO_TICKS(kRoomSlice_ms)) == pdTRUE)
        {
            return 0;
        }
    }
    if (IsSums)
    {
        SumsWaiting--;
    }
    return BLE_ATT_ERR_INSUFFICIENT_RES;
}

static const struct ble_gatt_svc_def Services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &SvcId.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &RxId.u,
                .access_cb = OnAccess,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN,
                .min_key_size = kMinKeySize,
            },
            {
                .uuid = &StId.u,
                .access_cb = OnAccess,
                .val_handle = &StatHandle,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN,
                .min_key_size = kMinKeySize,
            },
            {
                .uuid = &MapId.u,
                .access_cb = OnAccess,
                .val_handle = &MapHandle,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN,
                .min_key_size = kMinKeySize,
            },
            { 0 }
        },
    },
    { 0 }
};

static void Drop(const uint16_t Handle)
{
    (void)ble_gap_terminate(Handle, BLE_ERR_REM_USER_CONN_TERM);
}

static int OnGap(struct ble_gap_event *e, void *arg)
{
    (void)arg;
    struct ble_gap_conn_desc Desc;

    switch (e->type)
    {
        case BLE_GAP_EVENT_CONNECT:
            if (e->connect.status != 0)
            {
                Advertise();
                break;
            }
            Conn = e->connect.conn_handle;
            State = kBtPortState_Linking;
            (void)ble_gap_security_initiate(e->connect.conn_handle);
            break;

        case BLE_GAP_EVENT_DISCONNECT:
            Conn = BLE_HS_CONN_HANDLE_NONE;
            PairCode = 0;
            if (!StopRequested)
            {
                Advertise();
            }
            break;

        case BLE_GAP_EVENT_ENC_CHANGE:
            PairCode = 0;
            if ((e->enc_change.status == 0) &&
                (ble_gap_conn_find(e->enc_change.conn_handle, &Desc) == 0) &&
                Desc.sec_state.encrypted && Desc.sec_state.authenticated)
            {
                State = kBtPortState_Connected;
                (void)ble_gap_set_data_len(e->enc_change.conn_handle, kDataLen, kDataTime_us);  // only faster, so it may fail
            }
            else
            {
                Drop(e->enc_change.conn_handle);
            }
            break;

        case BLE_GAP_EVENT_PASSKEY_ACTION:
            // Someone new. Without the page open nobody can read the code, so nobody can be meant.
            if ((e->passkey.params.action == BLE_SM_IOACT_DISP) && PageShowing())
            {
                struct ble_sm_io Io = { .action = BLE_SM_IOACT_DISP, .passkey = esp_random() % 1000000 };
                PairCode = Io.passkey;
                State = kBtPortState_ShowCode;
                if (ble_sm_inject_io(e->passkey.conn_handle, &Io) == 0)
                {
                    break;
                }
            }
            Drop(e->passkey.conn_handle);
            break;

        case BLE_GAP_EVENT_REPEAT_PAIRING:
            // The computer forgot us. It may pair again, but it needs a new code like anyone else.
            if (PageShowing() && (ble_gap_conn_find(e->repeat_pairing.conn_handle, &Desc) == 0))
            {
                (void)ble_store_util_delete_peer(&Desc.peer_id_addr);
                return BLE_GAP_REPEAT_PAIRING_RETRY;
            }
            return BLE_GAP_REPEAT_PAIRING_IGNORE;

        default:
            break;
    }
    return 0;
}

static void Advertise(void)
{
    const char *const pName = ble_svc_gap_device_name();
    const struct ble_hs_adv_fields Adv = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .uuids128 = &SvcId, .num_uuids128 = 1, .uuids128_is_complete = 1,
    };
    const struct ble_hs_adv_fields Rsp = {
        .name = (const uint8_t*)pName, .name_len = strlen(pName), .name_is_complete = 1,
    };
    const struct ble_gap_adv_params Params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN,
    };

    const bool Ok = (ble_gap_adv_set_fields(&Adv) == 0) &&
                    (ble_gap_adv_rsp_set_fields(&Rsp) == 0) &&
                    (ble_gap_adv_start(OwnAddrType, NULL, BLE_HS_FOREVER, &Params, OnGap, NULL) == 0);
    State = Ok ? kBtPortState_Waiting : kBtPortState_Failed;
}

static void OnSync(void)
{
    if ((ble_hs_util_ensure_addr(0) == 0) && (ble_hs_id_infer_auto(0, &OwnAddrType) == 0))
    {
        Advertise();
    }
    else
    {
        State = kBtPortState_Failed;
    }
}

static void HostTask(void *arg)
{
    (void)arg;
    nimble_port_run();  // returns after nimble_port_stop
    nimble_port_freertos_deinit();
}

static bool Start(void)
{
    static bool ClassicReleased;
    if (!ClassicReleased)
    {
        // Classic Bluetooth is never used. This gives its memory back, once and for good.
        ClassicReleased = true;
        (void)esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);
    }

    if (nimble_port_init() != ESP_OK)
    {
        return false;
    }

    ble_hs_cfg.sync_cb = OnSync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    if ((ble_gatts_count_cfg(Services) != 0) || (ble_gatts_add_svcs(Services) != 0) ||
        (ble_svc_gap_device_name_set(CONSOLE_NAME) != 0))
    {
        (void)nimble_port_deinit();
        return false;
    }
    ble_store_config_init();
    nimble_port_freertos_init(HostTask);
    return true;
}

// Lives only while Bluetooth is on. Starts and stops the radio away from the menu's task.
static void CtlTask(void *arg)
{
    (void)arg;

    bool Stopped = true;
    if (Start())
    {
        uint32_t Since_ms = Now_ms();
        BtPortState_t Last = State;

        while (!StopRequested)
        {
            // Saving to flash happens here, away from the radio's own task.
            static BtPortMsg_t Msg;
            if (xQueueReceive(RxQueue, &Msg, pdMS_TO_TICKS(kCtlTick_ms)) == pdTRUE)
            {
                CartWrite_OnGameMessage(Msg.Data, Msg.Len);
                if ((Msg.Len > 0) && (Msg.Data[0] == 'P'))
                {
                    SumsWaiting--;
                }
            }

            const BtPortState_t Curr = State;
            const bool Unproven = (Curr == kBtPortState_Linking) || (Curr == kBtPortState_ShowCode);
            const bool WasUnproven = (Last == kBtPortState_Linking) || (Last == kBtPortState_ShowCode);
            if ((Curr != Last) && !(Unproven && WasUnproven))
            {
                Since_ms = Now_ms();
            }
            Last = Curr;

            const uint32_t Age_ms = Now_ms() - Since_ms;
            const uint16_t Handle = Conn;
            if (Unproven && (Age_ms > kUnproven_ms) && (Handle != BLE_HS_CONN_HANDLE_NONE))
            {
                Drop(Handle);
            }
            else if ((Curr == kBtPortState_Failed) ||
                     (((Curr == kBtPortState_Waiting) || (Curr == kBtPortState_Starting)) && (Age_ms > kNobody_ms)))
            {
                break;
            }
        }

        const bool Failed = (State == kBtPortState_Failed);
        StopRequested = true;
        State = kBtPortState_Stopping;
        Stopped = (nimble_port_stop() == 0) && (nimble_port_deinit() == ESP_OK);
        State = (Failed || !Stopped) ? kBtPortState_Failed : kBtPortState_Off;
    }
    else
    {
        State = kBtPortState_Failed;
    }

    PairCode = 0;
    NextRead = 0;
    SumsWaiting = 0;
    Conn = BLE_HS_CONN_HANDLE_NONE;
    (void)xQueueReset(RxQueue);

    // If the radio would not stop, stay "active": sleeping with it running is not safe. A restart clears it.
    if (Stopped)
    {
        IsActive = false;
    }
    vTaskDelete(NULL);
}

void BtPort_TurnOn(void)
{
    if (IsActive)
    {
        return;
    }

    if (RxQueue == NULL)
    {
        RxQueue = xQueueCreateStatic(kRxQueueLen, sizeof(BtPortMsg_t), RxQueueBuf, &RxQueueCtl);
    }

    StopRequested = false;
    State = kBtPortState_Starting;
    IsActive = true;
    if (xTaskCreate(CtlTask, "bt_ctl", kCtlTask_StackDepth, NULL, kCtlTask_Priority, NULL) != pdPASS)
    {
        State = kBtPortState_Failed;
        IsActive = false;
    }
}

void BtPort_TurnOff(void)
{
    StopRequested = true;
}

bool BtPort_IsActive(void)
{
    return IsActive;
}

BtPortState_t BtPort_GetState(void)
{
    return State;
}

uint32_t BtPort_GetCode(void)
{
    return PairCode;
}

void BtPort_PageIsShowing(void)
{
    PageSeen_ms = Now_ms();
}
