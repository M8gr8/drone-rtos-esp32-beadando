#include "led_task.h"

#include <inttypes.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"

#include "imu_task.h"

static const char *TAG = "led";

#define STEP_MS 100 /* 10 lépés = 1 s; FREERTOS_HZ=100 mellett ez 10 tick, pontosan kifejezhető */
#define GRACE_S 2   /* az első 2 s-ot nem értékeljük: az IMU taszk első mintája a flash cache
                       feltöltése miatt mindig késik (~17 us), ez nem valódi hiba */

static void led_task(void *arg)
{
    imu_health_t prev, cur;
    imu_health_get(&prev);

    TickType_t wake = xTaskGetTickCount();
    uint32_t step = 0;
    int err_hold = 0;      /* hátralévő másodpercek gyors villogásból */
    bool in_error = false; /* az előző kiértékelés eredménye (csak a log átmenetekhez) */

    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(STEP_MS));
        step++;

        if (step == GRACE_S * 10) {
            imu_health_get(&prev); /* türelmi idő vége: innen számolunk */
        } else if (step > GRACE_S * 10 && step % 10 == 0) { /* másodpercenként kiértékelés */
            imu_health_get(&cur);
            uint32_t d_late  = cur.late_fault - prev.late_fault; /* csak > IMU_FAULT_DEV_US számít hibának */
            uint32_t d_drop  = cur.queue_drops - prev.queue_drops;
            uint32_t d_spi   = cur.spi_errors - prev.spi_errors;
            uint32_t d_miss  = cur.missed_ticks - prev.missed_ticks;
            uint32_t d_samp  = cur.samples - prev.samples;
            bool err = d_late || d_drop || d_spi || d_miss || d_samp == 0;
            prev = cur;

            if (err) {
                if (!in_error) {
                    ESP_LOGW(TAG, "HIBA -> gyors villogás (1 s alatt: eltérés>%dus +%" PRIu32 ", drops +%" PRIu32
                             ", spierr +%" PRIu32 ", missed +%" PRIu32 ", minták %" PRIu32 ")",
                             IMU_FAULT_DEV_US, d_late, d_drop, d_spi, d_miss, d_samp);
                }
                err_hold = LED_ERR_HOLD_S;
                in_error = true;
            } else if (err_hold > 0 && --err_hold == 0) {
                ESP_LOGI(TAG, "%d s hibamentes -> lassú villogás", LED_ERR_HOLD_S);
                in_error = false;
            }
        }

        int level = err_hold > 0 ? (step & 1)            /* 100 ms be / 100 ms ki = 5 Hz */
                                 : ((step % 10) < 5);    /* 500 ms be / 500 ms ki = 1 Hz */
        gpio_set_level(LED_PIN, level);
    }
}

esp_err_t led_task_start(void)
{
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << LED_PIN,
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        return err;
    }
    BaseType_t ok = xTaskCreatePinnedToCore(led_task, "led", LED_TASK_STACK, NULL,
                                            LED_TASK_PRIO, NULL, LED_TASK_CORE);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
