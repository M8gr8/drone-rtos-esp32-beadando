#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_err.h"

/* Core 1, az IMU (20) alatt: a Wi-Fi (Core 0) nem szoríthatja ki. Core 0 / prio 5-tel összehasonlítva
 * (DEVLOG 22. lépés): kliens mellett ctrl_step max 15,4 ms -> 51 µs, minta kora max 130 µs. */
#define PROC_TASK_CORE      1
#define PROC_TASK_PRIO      15
#define PROC_TASK_STACK     4096
#define PROC_PRINT_PERIOD_US 100000 /* 10 Hz kiírás */

/** Elindítja a feldolgozó taszkot, ami az in_queue-ból olvassa az imu_sample_t mintákat. */
esp_err_t proc_task_start(QueueHandle_t in_queue);
