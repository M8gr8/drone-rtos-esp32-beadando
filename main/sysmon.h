#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

/*
 * CPU-statisztika: taszkonkénti CPU-terhelés (%), szabad stack (high water mark), magonkénti terhelés.
 *
 * Óvatosság: az ESP-IDF SMP FreeRTOS-ában az uxTaskGetSystemState() a GLOBÁLIS kernel spinlockot
 * (xKernelLock) fogja, miközben minden taszk stackjét átvizsgálja; ezalatt a Core 1 IMU ISR-je erre a zárra
 * vár (mérve: 300–1410 µs késés, DEVLOG 19. lépés). Ezért a "LIGHT" módszert használjuk:
 *  - név szerinti taszklista, taszkonként rövid zár (vTaskGetInfo stack-vizsgálat nélkül),
 *    a stack-vizsgálat zár nélkül (uxTaskGetStackHighWaterMark2) -> mérve: ≤ ±15 µs hatás az IMU-ra;
 *  - ritkán fut (CONFIG_SYSMON_PERIOD_S, 0 = csak kérésre), a legalacsonyabb prioritású saját taszkból;
 *  - kérésre is indítható (telemetria "STATS" parancs).
 */
#define SYSMON_TASK_CORE   0
#define SYSMON_TASK_PRIO   1
#define SYSMON_TASK_STACK  4096
#define SYSMON_MAX_TASKS   24

typedef struct {
    char     name[configMAX_TASK_NAME_LEN];
    int8_t   core;        /* 0, 1, vagy -1 = nincs rögzítve */
    uint8_t  prio;
    float    cpu_pct;     /* egy mag %-ában, az előző lekérdezés óta */
    uint32_t stack_free;  /* legkisebb szabad stack indulás óta [bájt] */
} sysmon_task_t;

typedef struct {
    uint32_t        seq;
    int64_t         t_us;
    float           window_s;    /* az előző lekérdezés óta eltelt idő */
    uint32_t        query_us;    /* maga a lekérdezés (zárolt szakasz(ok)) ideje */
    float           core_load[2];/* 100 − IDLEx % */
    uint8_t         n;
    sysmon_task_t   t[SYSMON_MAX_TASKS];
} sysmon_report_t;

/** Taszk indítása (CONFIG_SYSMON_ENABLE=n esetén nem csinál semmit). */
esp_err_t sysmon_start(void);

/** Egy azonnali lekérdezés kérése (pl. telemetria-parancsra). Bármely taszkból hívható. */
void sysmon_request(void);

/** A legutóbbi jelentés (telemetriához); false, ha még nincs. */
bool sysmon_last(sysmon_report_t *out);
