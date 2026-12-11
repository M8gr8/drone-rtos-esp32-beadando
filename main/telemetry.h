#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "imu_task.h"
#include "control.h"
#include "log_task.h"

#define TELEM_TASK_CORE      0
#define TELEM_TASK_PRIO      4     /* Core 0, a Wi-Fi/lwIP rendszertaszkok alatt; a feldolgozó a Core 1-en fut */
#define TELEM_TASK_STACK     5120  /* Wi-Fi init + snprintf float */
#define TELEM_CLIENT_TIMEOUT_US 3000000 /* ennyi HELLO nélküli idő után leállunk a küldéssel */

/**
 * Postaládák létrehozása (egyelemes queue-k). Az IMU/feldolgozó indítása ELŐTT kell hívni,
 * hogy a publish függvények már működjenek. Wi-Fi-t nem indít.
 */
esp_err_t telem_init(void);

/**
 * Telemetria taszk indítása (Core 0): SoftAP + UDP. A Wi-Fi a taszkban indul; ha nem sikerül,
 * a taszk naplóz és kilép, az IMU és a soros kiírás változatlanul fut tovább.
 * CONFIG_TELEM_ENABLE=n esetén nem csinál semmit.
 */
esp_err_t telem_start(void);

/** Legfrissebb dőlésszög (felülírja az előzőt, sosem blokkol). Bármilyen gyakran hívható. */
void telem_publish_attitude(int64_t t_us, float roll_deg, float pitch_deg);

/** 1 s-os állapot: IMU időzítés + szűrő/PID/ctrl_step idő + minta kora (felülírja az előzőt, sosem blokkol). */
void telem_publish_status(const log_status_t *st);

/** Szabályozó állapota (PID kimenetek, kívánt és kiadott kitöltések, ARMED, ESTOP); ~10 Hz-en hívjuk. */
void telem_publish_ctrl(int64_t t_us, const ctrl_state_t *cs, bool armed, const float out[MOTOR_COUNT]);
