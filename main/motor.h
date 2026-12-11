#pragma once

#include "sdkconfig.h"

#include <stdbool.h>
#include "esp_err.h"

#define MOTOR_COUNT 4

/*
 * Motor driver: 4 db LEDC PWM csatorna az AO3416 MOSFET-ek gate-jére.
 *
 * Biztonsági rétegek:
 *  1. Lábak menuconfigban, alapból -1: amíg nincs mind a 4 érvényes láb, "száraz" mód (GPIO-hoz nem nyúl).
 *  2. CONFIG_MOTOR_ALLOW_ARM=n (alapértelmezés): a motor_arm() mindig elutasít.
 *  3. ARMED flag alapból KI; ARMED nélkül minden kimenet 0, a motor_set() csak eltárolja a parancsot.
 *  4. motor_disarm() bármely taszkból hívható (mutex), utána biztosan minden kimenet 0.
 */

typedef enum {
    MOTOR_MODE_DRY = 0, /* nincs (érvényes) láb-hozzárendelés: semmilyen kimenet */
    MOTOR_MODE_PWM = 1, /* LEDC csatornák konfigurálva, kitöltés 0 */
} motor_mode_t;

/** Indításkor a LEGELSŐ lépés: LEDC timer + csatornák (ha vannak lábak), minden kitöltés 0, ARMED KI. */
esp_err_t motor_init(void);

motor_mode_t motor_mode(void);
bool motor_is_armed(void);

/** Élesítés. Elutasítja (ESP_ERR_NOT_ALLOWED), ha CONFIG_MOTOR_ALLOW_ARM=n vagy nincs PWM mód. */
esp_err_t motor_arm(void);

/** Azonnali leállítás: ARMED KI, minden kimenet 0. Bármely taszkból hívható, többször is. */
void motor_disarm(const char *reason);

/**
 * Kívánt kitöltések (0..1). Mindig eltárolja (telemetria), de a PWM-re CSAK ARMED állapotban adja ki;
 * különben a kimenet 0 marad. Nem blokkol: ha épp disarm fut, kihagyja ezt a lépést.
 */
void motor_set(const float duty[MOTOR_COUNT]);

/** Az utoljára parancsolt és a ténylegesen kiadott kitöltések (0..1). */
void motor_get(float cmd[MOTOR_COUNT], float out[MOTOR_COUNT]);

#if CONFIG_TILT_DEMO
/*
 * Tilt-demo kimeneti út (CONFIG_TILT_DEMO, alapból KI). Külön élesítés, a PID útjától (motor_arm) független.
 * Amíg él, a motor_set() nem ír a kimenetre. A motor_disarm() ezt is leállítja (vészleállítás, billentyű, stb.).
 * A driver a kitöltést 20%-nál levágja.
 */
esp_err_t motor_demo_arm(void);
bool motor_demo_is_armed(void);
void motor_demo_set(const float duty[MOTOR_COUNT]);
#endif
