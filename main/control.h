#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "attitude.h"
#include "motor.h"

/*
 * Szögszabályozás (roll/pitch) + quad-X keverő + vészleállítás.
 *
 * PID tengelyenként (alapjel most 0°, vízszintes lebegés):
 *   e = alapjel - szög
 *   u = Kp*e + Ki*∫e dt - Kd*ráta          (D-tag a mért szögsebességből: nincs alapjel-ugrás okozta kick,
 *                                            és nem kell a zajos szöget deriválni)
 *   integrátor: ±CTRL_I_LIMIT (anti-windup), kimenet: ±CTRL_OUT_LIMIT
 * Egység: u = kitöltés-különbség (0..1 skálán), Kp [1/°], Ki [1/(°·s)], Kd [1/(°/s)].
 * Az erősítések KIINDULÓ értékek, hangolás csak motorokkal (akku + propeller nélküli teszt) lehetséges.
 */
#define CTRL_KP            0.004f
#define CTRL_KI            0.002f
#define CTRL_KD            0.0008f
#define CTRL_I_LIMIT       0.05f
#define CTRL_OUT_LIMIT     0.20f

/* Száraz futásban a keverő ezzel az alap gázzal számol, hogy a motoronkénti különbség látható legyen. */
#define CTRL_DEMO_THROTTLE 0.30f

/* --- Vészleállítás --- */
#define CTRL_MAX_TILT_DEG  60.0f    /* |roll| vagy |pitch| fölötte -> ESTOP */
#define CTRL_STALE_US      20000    /* 20 ms (10 minta) nincs friss IMU adat -> ESTOP */

/*
 * Quad-X keverő. A test koordináta-rendszer az MPU tengelyei (x = "előre", y = "balra", z = fel).
 * Egy (x, y) helyen lévő motor F tolóereje τx = y·F és τy = −x·F nyomatékot ad, ezért:
 *   kitöltés_i = gáz + u_roll·sy_i − u_pitch·sx_i
 * A motorok helye AZONOSÍTVA (DEVLOG 25. lépés, impulzusos teszt; "elöl" = a NYÁK 机头 nyila):
 *   GPIO12 = hátul-bal, GPIO13 = hátul-jobb, GPIO14 = elöl-bal, GPIO15 = elöl-jobb (menuconfig: Motorok).
 * NYITOTT: hogy az MPU x tengelye valóban a 机头 felé néz-e (száraz ellenőrzés: ha a lapot jobbra (−y oldal le)
 * döntöd, a jobb oldali motorok parancsa nőjön a grafikonon).
 * Forgásirány (felülről): a TERVEZETT, quad-X-nek megfelelő irány (átlós párok azonosak). A mért irányok:
 * elöl-bal CCW, elöl-jobb CW, hátul-bal CCW (!), hátul-jobb CCW -> a hátul-bal motor fordítva forog, repülés előtt
 * a bekötését meg kell fordítani és ellenőrizni. A yaw (z tengely) szabályozás még nincs benne; a rot mező ahhoz kell.
 */
typedef struct {
    int8_t sx;  /* +1 elöl, −1 hátul */
    int8_t sy;  /* +1 bal, −1 jobb  */
    int8_t rot; /* tervezett forgásirány felülről: +1 CW, −1 CCW (a yaw-keveréshez, még nem használt) */
} ctrl_motor_pos_t;

#define CTRL_MOTOR_LAYOUT { \
    { +1, -1, +1 }, /* M1: elöl-jobb  = GPIO15, CW               */ \
    { -1, -1, -1 }, /* M2: hátul-jobb = GPIO13, CCW              */ \
    { -1, +1, +1 }, /* M3: hátul-bal  = GPIO12, CW (mérve: CCW!) */ \
    { +1, +1, -1 }, /* M4: elöl-bal   = GPIO14, CCW              */ \
}

typedef enum {
    CTRL_ESTOP_NONE = 0,
    CTRL_ESTOP_TILT,   /* dőlés > CTRL_MAX_TILT_DEG */
    CTRL_ESTOP_STALE,  /* nincs friss IMU adat */
} ctrl_estop_t;

typedef struct {
    float        u_roll;
    float        u_pitch;
    float        i_roll;            /* integrátor állapot (diagnosztika) */
    float        i_pitch;
    float        duty[MOTOR_COUNT]; /* kívánt kitöltés (ESTOP alatt 0) */
    ctrl_estop_t estop;             /* aktív vészleállítási feltétel */
    uint32_t     estop_count;       /* hányszor lépett be vészleállításba */
    uint32_t     pid_cycles;        /* utolsó PID+keverő számítás ideje CPU ciklusban */
} ctrl_state_t;

void ctrl_init(void);

/** Egy szabályozási lépés friss IMU mintára (500 Hz). Vészleállítás esetén motor_disarm + 0 kitöltés. */
void ctrl_step(const attitude_t *att, int64_t sample_t_us, int64_t now_us);

/** Hívandó, ha CTRL_STALE_US ideje nem jött IMU minta (a feldolgozó receive-timeoutjából). */
void ctrl_on_no_data(int64_t now_us, int64_t last_sample_t_us);

const ctrl_state_t *ctrl_state(void);

const char *ctrl_estop_name(ctrl_estop_t e);
