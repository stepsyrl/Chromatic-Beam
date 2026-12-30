#include "pwrmgr.h"

#include "board.h"
#include "bt_port.h"
#include "cart_write.h"
#include "button.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "fpga_common.h"
#include "fpga_rx.h"
#include "fpga_tx.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "osd.h"

#include <stdbool.h>

enum {
    kIdleTime_ms = 100,
    kBluetoothPoll_ms = 20,
    kBluetoothBusy_ms = 1000,
};

typedef enum LowPowerMode {
    kLowPowerMode_Inactive,
    kLowPowerMode_Active,
} LowPowerMode_t;

static const char *TAG = "PwrMgr";
static TaskHandle_t PwrMgrTaskHandle = NULL;
static TimerHandle_t IdleSystemTimer = NULL;
static StaticTimer_t IdleTimerBuffer;
static LowPowerMode_t LPM_Status;
static SemaphoreHandle_t xSemaphore;
static StaticSemaphore_t xMutexBuffer;

// The UART receive line is selected so the MCU wakes up any time the FPGA sends a message
static const gpio_config_t WakeUpPin = {
    .pin_bit_mask = BIT64(PIN_NUM_UART_FROM_FPGA),
    .mode = GPIO_MODE_INPUT,
    .pull_down_en = false,
    .pull_up_en = false,
    .intr_type = GPIO_INTR_DISABLE
};

static void IdleTimerCB( TimerHandle_t xTimer );

// Bluetooth can keep the chip busy long enough to look idle while the menu is still open. Going on would forget
// which buttons are held and see a long press as a second one. Only believe a silence that lasts.
static bool WasOnlyBusy(void)
{
    for (int32_t Waited_ms = 0; BtPort_IsActive() && (Waited_ms < kBluetoothBusy_ms); Waited_ms += kBluetoothPoll_ms)
    {
        vTaskDelay(pdMS_TO_TICKS(kBluetoothPoll_ms));

        // Receiving anything restarts the timer
        if (xTimerIsTimerActive(IdleSystemTimer) != pdFALSE)
        {
            return true;
        }
    }

    return false;
}

// Returns true once the FPGA has sent something or a cartridge is being written, false when Bluetooth is off and
// the chip may sleep.
static bool WaitWhileBluetoothIsOn(void)
{
    while (BtPort_IsActive())
    {
        vTaskDelay(pdMS_TO_TICKS(kBluetoothPoll_ms));

        // A game that arrives with the menu closed starts writing by itself: listen to the game chip again.
        if (CartWrite_IsBusy())
        {
            return true;
        }

        size_t Pending = 0;
        if ((uart_get_buffered_data_len(UART_NUM_1, &Pending) == ESP_OK) && (Pending > 0))
        {
            return true;
        }
    }

    return false;
}

void PwrMgr_Task(void *arg)
{
    (void)arg;

    PwrMgrTaskHandle = xTaskGetCurrentTaskHandle();

    IdleSystemTimer = xTimerCreateStatic("tmr-idle-sys", pdMS_TO_TICKS(kIdleTime_ms), pdFAIL, NULL, IdleTimerCB, &IdleTimerBuffer);
    if (xTimerStart(IdleSystemTimer, portMAX_DELAY) != pdPASS)
    {
        ESP_LOGE(TAG, "Failed to start idle timer");
    }

    xSemaphore = xSemaphoreCreateMutexStatic( &xMutexBuffer );
    if (xSemaphore == NULL)
    {
        ESP_LOGE(TAG, "Failed to create semaphore");
    }

    while(1)
    {
        if (ulTaskNotifyTake(pdTRUE, portMAX_DELAY))
        {
            if (CartWrite_IsBusy())
            {
                // Never sleep or stop listening to the game chip in the middle of a cartridge
                PwrMgr_IdleTimerPet();
                continue;
            }

            if (WasOnlyBusy())
            {
                continue;
            }

            // Pause both tasks to ensure that they finish up any work in progress. Since the Sleep task is of higher priority,
            // the delays below are taken advantage of to permit a context switch.
            FPGA_Tx_Pause();
            FPGA_Rx_Pause();

            // Clear out any pending data that the FPGA may have sent
            uart_flush(UART_NUM_1);
            Button_ResetAll();
            OSD_SetVisiblityState(false);

            // Sleeping would cut Bluetooth off. While it is on, wait here awake for the same wake up signal.
            if (WaitWhileBluetoothIsOn() == false)
            {
                // Configure the UART pin for wake up
                gpio_config(&WakeUpPin);
                gpio_wakeup_enable(PIN_NUM_UART_FROM_FPGA, GPIO_INTR_LOW_LEVEL);
                vTaskDelay(pdMS_TO_TICKS(10));
                esp_sleep_enable_gpio_wakeup();
                vTaskDelay(pdMS_TO_TICKS(10));

                // Tell the world we are sleeping and wait for the message to go out...
                ESP_LOGD(TAG, "Sleeping");
                uart_wait_tx_done(CONFIG_ESP_CONSOLE_UART_NUM, portMAX_DELAY);

                esp_light_sleep_start();
            }

            ESP_LOGD(TAG, "Awake");
            uart_wait_tx_done(CONFIG_ESP_CONSOLE_UART_NUM, portMAX_DELAY);

            // Update the brightness in the event hot-keys were used to adjust it.
            // The Rx task will resume the Tx task once it receives the brightness level
            FPGA_Rx_UseBrightnessReadback();
            FPGA_Rx_Resume();
        }
    }

    ESP_LOGE(TAG, "Sleep loop exited");
}

void PwrMgr_TriggerLightSleep(void)
{
    // Wait for the sleep task to start
    while(PwrMgrTaskHandle == NULL)
    {
        vTaskDelay(1);
    }

    (void) xTaskNotifyGive(PwrMgrTaskHandle);
}

void PwrMgr_IdleTimerPet(void)
{
    // Wait for the task to start
    if (IdleSystemTimer == NULL)
    {
        return;
    }

    (void) xTimerReset(IdleSystemTimer, portMAX_DELAY);
}

static void IdleTimerCB( TimerHandle_t xTimer )
{
    (void)xTimer;
    PwrMgr_TriggerLightSleep();
}

void PwrMgr_SetLPM(const bool Active)
{
    if ((xSemaphore != NULL) && xSemaphoreTake(xSemaphore, portMAX_DELAY))
    {
        LPM_Status = Active ? kLowPowerMode_Active : kLowPowerMode_Inactive;
        xSemaphoreGive(xSemaphore);
    }
}

bool PwrMgr_IsLPMActive(void)
{
    LowPowerMode_t Status = kLowPowerMode_Inactive;

    if ((xSemaphore != NULL) && xSemaphoreTake(xSemaphore, portMAX_DELAY))
    {
        Status = LPM_Status;
        xSemaphoreGive(xSemaphore);
    }

    return Status;
}
