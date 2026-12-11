#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_err.h"
#include "mpu6500.h"

/* --- IMU mintavétel --- */
#define IMU_RATE_HZ     CONFIG_IMU_RATE_HZ  /* menuconfig: Drone RTOS */
#define IMU_PERIOD_US   (1000000 / IMU_RATE_HZ)

#define IMU_LATE_THRESH_US  2   /* ennél nagyobb |eltérés| számít "késésnek" a statisztikában */
#define IMU_FAULT_DEV_US    100 /* ennél nagyobb |eltérés| már hiba (LED); Wi-Fi mellett max ~23 us mérve */

#define IMU_TASK_CORE   1
#define IMU_TASK_PRIO   20   /* magas; esp_timer taszk = 22, IPC = 24 (configMAX_PRIORITIES = 25) */
#define IMU_TASK_STACK  4096

/** Egy minta a queue-ban: időbélyeg (esp_timer, us) + nyers adatok. */
typedef struct {
    int64_t   t_us;
    mpu_raw_t raw;
} imu_sample_t;

/** Időzítési statisztika egy 1 s-os ablakra (IMU_RATE_HZ mintára). */
typedef struct {
    uint32_t n;               /* periódusok száma az ablakban */
    uint32_t n_late;          /* ebből |period - IMU_PERIOD_US| > IMU_LATE_THRESH_US */
    int32_t  period_min_us;
    int32_t  period_max_us;
    float    period_avg_us;
    int32_t  dev_min_us;      /* min(period - IMU_PERIOD_US), előjeles */
    int32_t  dev_max_us;      /* max(period - IMU_PERIOD_US), előjeles */
    float    dev_avg_abs_us;  /* átlagos |period - IMU_PERIOD_US| */
    int32_t  lat_min_us;      /* timer ISR -> taszk ébredés késleltetés */
    int32_t  lat_max_us;
    float    lat_avg_us;
    int32_t  read_max_us;     /* SPI burst olvasás ideje */
    float    read_avg_us;
    int32_t  worst_abs_dev_us; /* indulás óta a legnagyobb |eltérés| */
    uint32_t missed_ticks;    /* indulás óta: elveszett timer tickek */
    uint32_t queue_drops;     /* indulás óta: tele queue miatt eldobott minták */
    uint32_t spi_errors;      /* indulás óta */
} imu_timing_t;

/** Indulás óta összesített számlálók (a LED / felügyelet számára). */
typedef struct {
    uint32_t samples;      /* sikeresen kiolvasott minták */
    uint32_t late;         /* |eltérés| > IMU_LATE_THRESH_US periódusok */
    uint32_t late_fault;   /* |eltérés| > IMU_FAULT_DEV_US periódusok (hiba) */
    uint32_t missed_ticks;
    uint32_t queue_drops;
    uint32_t spi_errors;
} imu_health_t;

/** Elindítja az IMU taszkot (Core 1), ami a mintákat az out_queue-ba küldi. */
esp_err_t imu_task_start(QueueHandle_t out_queue);

/** Ha van új (még ki nem olvasott) 1 s-os statisztika, kimásolja és true-t ad. */
bool imu_timing_get(imu_timing_t *out);

/** Az összesített számlálók pillanatnyi értéke (bármelyik taszkból hívható). */
void imu_health_get(imu_health_t *out);
