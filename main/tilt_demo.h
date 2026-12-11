#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "attitude.h"

/*
 * Tilt-demo mód (CONFIG_TILT_DEMO, alapból KI): bemutató, NEM szabályozás. Vízszintesben minden motor 0; 5°-os
 * holtsáv fölött a lesüllyedő sarok motorjai a dőléssel arányosan pörögnek fel, felső korlát 20%.
 * Élesítés kétlépcsős paranccsal a laptopról (TD_ARM_REQ, majd TD_ARM_CONFIRM), csak nyugalomban, vízszintesen.
 * DISARM: TD_DISARM (bármely billentyű), 300 ms-nál régebbi laptop-parancs, dőlés > 60°, 30 s, IMU-kiesés,
 * a fő szabályozó vészleállítása, újraindítás. Egy független esp_timer őr (20 ms) is ellenőrzi.
 * A fő PID/keverő/vészleállítás (control.c) változatlanul fut mellette.
 */

typedef struct {
    const char *state;      /* "OFF" (lefordítva sincs), "DISARMED", "PENDING", "ARMED" */
    int         left_s;     /* ARMED: hátralévő s; PENDING: a megerősítésre hátralévő s */
    float       duty[4];    /* a dőlésből számolt kitöltés (DISARMED-ben is, kijelzéshez) */
    const char *msg;        /* utolsó esemény / elutasítás oka */
} tilt_demo_status_t;

#if CONFIG_TILT_DEMO
void tilt_demo_init(void);
/** A feldolgozó hívja minden minta után (a ctrl_step után). ctrl_ok: a fő szabályozó nincs vészleállításban. */
void tilt_demo_step(const attitude_t *att, int64_t now, bool ctrl_ok);
/** "TD_HB", "TD_ARM_REQ", "TD_ARM_CONFIRM", "TD_DISARM". true, ha TD_ parancs volt. */
bool tilt_demo_command(const char *cmd);
#else
static inline void tilt_demo_init(void) {}
static inline void tilt_demo_step(const attitude_t *att, int64_t now, bool ctrl_ok) { (void)att; (void)now; (void)ctrl_ok; }
static inline bool tilt_demo_command(const char *cmd) { (void)cmd; return false; }
#endif
void tilt_demo_status(tilt_demo_status_t *st);
