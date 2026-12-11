#include "demo.h"

#include <stdatomic.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_serial_output.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include "log_task.h"
#include "sysmon.h"
#include "tilt_demo.h"

static const char *TAG = "demo";

#if CONFIG_DEMO_MODE

static _Atomic int     s_mode;      /* demo_mode_t */
static _Atomic int64_t s_deadline;  /* esp_timer idő, amikor magától leáll */
static TaskHandle_t    s_task;

static void busy_us(int64_t us)
{
    const int64_t end = esp_timer_get_time() + us;
    while (esp_timer_get_time() < end) {
    }
}

/*
 * A stressz-taszk alapprioritása DEMO_PRIO_LOW. HIGH módban csak a 1,5 ms-os blokk idejére emeli magát
 * DEMO_PRIO_HIGH-ra; a blokk kezdete véletlen fázisú (0–2 ms várakozás az alacsony prioritáson), így a 2 ms-os
 * IMU mintákat különböző mértékben késlelteti, nem mindig ugyanazt a fázist.
 */
static void stress_task(void *arg)
{
    for (;;) {
        const int mode = atomic_load(&s_mode);
        if (mode == DEMO_OFF) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (esp_timer_get_time() >= atomic_load(&s_deadline)) {
            atomic_store(&s_mode, DEMO_OFF);
            log_postf(TAG, ESP_LOG_WARN, "STRESS %s: %d s letelt -> automatikus leállítás (OFF)",
                      mode == DEMO_HIGH ? "HIGH" : "LOW", DEMO_STRESS_MAX_S);
            continue;
        }
        if (mode == DEMO_LOW) {
            busy_us(9000);   /* ~90% terhelés prio 10-en: az IMU (20) és a feldolgozó (15) bármikor megelőzi */
            vTaskDelay(1);   /* az IDLE1 is fusson (task watchdog) */
        } else {
            vTaskDelay(1);
            busy_us(esp_random() % 2000);           /* véletlen fázis, még alacsony prioritáson */
            vTaskPrioritySet(NULL, DEMO_PRIO_HIGH);
            busy_us(DEMO_HIGH_BLOCK_US);            /* ezalatt az IMU taszk NEM futhat a Core 1-en */
            vTaskPrioritySet(NULL, DEMO_PRIO_LOW);
        }
    }
}

bool demo_command(const char *cmd)
{
    int mode;
    if (strncmp(cmd, "STRESS_LOW", 10) == 0) {
        mode = DEMO_LOW;
    } else if (strncmp(cmd, "STRESS_HIGH", 11) == 0) {
        mode = DEMO_HIGH;
    } else if (strncmp(cmd, "STRESS_OFF", 10) == 0) {
        mode = DEMO_OFF;
    } else {
        return false;
    }
    atomic_store(&s_deadline, esp_timer_get_time() + (int64_t)DEMO_STRESS_MAX_S * 1000000);
    atomic_store(&s_mode, mode);
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
    log_postf(TAG, ESP_LOG_WARN, "parancs: %s -> mód %s%s", cmd, demo_mode_name(),
              mode == DEMO_OFF ? "" : " (max. 10 s, utána magától leáll)");
    return true;
}

const char *demo_mode_name(void)
{
    switch (atomic_load(&s_mode)) {
    case DEMO_LOW:  return "LOW";
    case DEMO_HIGH: return "HIGH";
    default:        return "OFF";
    }
}

int demo_remaining_s(void)
{
    if (atomic_load(&s_mode) == DEMO_OFF) {
        return 0;
    }
    int64_t left = atomic_load(&s_deadline) - esp_timer_get_time();
    return left > 0 ? (int)((left + 999999) / 1000000) : 0;
}

/* Tartalék parancsút Wi-Fi nélkül: a soros konzolon begépelt sor (pl. "STRESS_HIGH" + Enter, vagy "STATS").
 * ROM-os, nem blokkoló FIFO-olvasás 50 ms-onként, UART driver nélkül (a kiírást nem érinti). */
static void serial_cmd_task(void *arg)
{
    char line[24];
    size_t n = 0;
    for (;;) {
        uint8_t c;
        while (esp_rom_output_rx_one_char(&c) == 0) {
            if (c == '\r' || c == '\n') {
                if (n) {
                    line[n] = '\0';
                    if (strncmp(line, "STATS", 5) == 0) {
                        sysmon_request();
                    } else if (strncmp(line, "TD_DISARM", 9) == 0) {
                        tilt_demo_command(line); /* soros porton csak a DISARM engedélyezett, élesítés nem */
                    } else {
                        demo_command(line);
                    }
                    n = 0;
                }
            } else if (n < sizeof(line) - 1) {
                line[n++] = (char)c;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

esp_err_t demo_start(void)
{
    BaseType_t ok = xTaskCreatePinnedToCore(stress_task, "stress", 2048, NULL, DEMO_PRIO_LOW, &s_task,
                                            DEMO_STRESS_CORE);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ok = xTaskCreatePinnedToCore(serial_cmd_task, "democmd", 2048, NULL, 1, NULL, 0);
    ESP_LOGW(TAG, "BEMUTATÓ MÓD: parancsok STRESS_LOW / STRESS_HIGH / STRESS_OFF / STATS (UDP vagy soros sor)");
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

#else /* !CONFIG_DEMO_MODE */

esp_err_t demo_start(void) { return ESP_OK; }
bool demo_command(const char *cmd) { (void)cmd; return false; }
const char *demo_mode_name(void) { return "-"; }
int demo_remaining_s(void) { return 0; }

#endif
