#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_log.h"
#include "attitude.h"
#include "control.h"
#include "imu_task.h"
#include "motor.h"

/*
 * Soros naplózó taszk. A konzol 115200 baud-on SZINKRON (a ROM/VFS kiírás a 128 B-os UART FIFO-ra vár):
 * egy 200 karakteres sor ~17 ms. Ha ezt a feldolgozó taszk írná ki, a szabályozó hurok ennyit állna,
 * és a vészleállítás "nincs friss IMU adat" feltétele (20 ms) folyamatosan teljesülne.
 * Ezért a feldolgozó/szabályozó csak üzenetet tesz egy sorba (nem blokkol, tele sor esetén eldob),
 * a kiírást ez az alacsony prioritású taszk végzi; a várakozás közben bármelyik fontosabb taszk megelőzi.
 */
#define LOG_TASK_CORE   0
#define LOG_TASK_PRIO   2      /* a Core 0-n a telemetria (4) alatt, a LED (1) fölött */
#define LOG_TASK_STACK  4096   /* float printf */
#define LOG_QUEUE_LEN   16
#define LOG_EVENT_LEN   96

typedef struct {
    int64_t      t_us;
    float        roll, pitch, roll_acc, pitch_acc;
    ctrl_state_t cs;
    float        out[MOTOR_COUNT];
    bool         armed;
} log_snapshot_t;

typedef struct {
    imu_timing_t tm;
    uint32_t     proc_n;
    float        proc_avg_us, proc_max_us;
    uint32_t     pid_n;
    float        pid_min_us, pid_avg_us, pid_max_us;
    float        ctrl_step_max_us;
    float        age_max_us;   /* a minta kora a ctrl_step hívásakor (max) = tartalék a STALE-határig */
    ctrl_estop_t estop;
    uint32_t     estop_count;
} log_status_t;

esp_err_t log_task_start(void);

/** 10 Hz-es állapotsor (roll/pitch, PID, motorok). Nem blokkol. */
void log_post_snapshot(const log_snapshot_t *s);

/** 1 Hz-es időzítési/terhelési sor. Nem blokkol. */
void log_post_status(const log_status_t *s);

/** Esemény (pl. vészleállítás) figyelmeztetésként ("ctrl" tag). A szöveg a hívóban formázódik; nem blokkol. */
void log_eventf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/**
 * Általános szövegsor tetszőleges taggel és szinttel, a naplózó taszkon át (nem blokkol).
 * Magas prioritású taszkokból (pl. a Wi-Fi esemény-handler a sys_evt-ben, prio 20) ezt kell használni
 * ESP_LOG helyett: a szinkron UART-kiírás ott ~10 ms-ig kiszorítaná a feldolgozót (DEVLOG 20. lépés).
 * A tag statikus sztring legyen (csak a mutató kerül a sorba).
 */
void log_postf(const char *tag, esp_log_level_t level, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

/** Tele sor miatt eldobott üzenetek száma (indulás óta). */
uint32_t log_dropped(void);
