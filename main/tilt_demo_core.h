#pragma once

/*
 * Tilt-demo – tiszta logika (ESP-függőség nélkül, a host teszt is ezt fordítja: tools/test_tilt_demo.c).
 * NEM szabályozó: a lesüllyedő sarok motorja a dőléssel arányosan pörög fel, felső korlát 20%.
 * A valódi PID/keverő/vészleállítás (control.c) változatlanul mellette fut.
 */

#include <stdbool.h>
#include <stdint.h>

#define TD_DEADBAND_DEG     5.0f        /* ez alatt a sarok-dőlés alatt 0 */
#define TD_FULL_DEG         30.0f       /* ennél a sarok-dőlésnél éri el a TD_DUTY_MAX-ot */
#define TD_DUTY_MAX         0.20f       /* FELSŐ KORLÁT (a motor driver külön is levágja) */
#define TD_TILT_LIMIT_DEG   60.0f       /* e fölött DISARM */
#define TD_LEVEL_DEG        5.0f        /* élesítés csak |roll|,|pitch| < 5° mellett */
#define TD_STILL_DPS        20.0f       /* ... és |szögsebesség| < 20 °/s mellett (nyugalom) */
#define TD_HB_TIMEOUT_US    300000      /* a laptop utolsó parancsa ennél régebbi -> DISARM */
#define TD_MAX_ARMED_US     30000000    /* legfeljebb 30 s ARMED */
#define TD_PENDING_US       5000000     /* az élesítési kérés ennyi ideig várja a megerősítést */

typedef enum { TD_DISARMED = 0, TD_PENDING, TD_ARMED } td_state_t;

typedef struct {
    td_state_t state;
    int64_t    pend_t;   /* élesítési kérés ideje */
    int64_t    arm_t;    /* élesítés ideje */
    int64_t    last_hb;  /* a laptop utolsó parancsa (0 = még nem jött) */
} td_core_t;

typedef struct {
    float roll, pitch;          /* fok; roll > 0: jobb oldal le, pitch > 0: orr le (a control.h konvenciója) */
    float roll_rate, pitch_rate;/* °/s */
    bool  fresh;                /* van friss IMU minta */
    bool  ctrl_ok;              /* a fő szabályozó nincs vészleállításban */
} td_input_t;

void td_init(td_core_t *c);

/** Kitöltések (0..TD_DUTY_MAX) a dőlésből; sx/sy a CTRL_MOTOR_LAYOUT-ból (+1 elöl / +1 bal). */
void td_duty(float roll, float pitch, const int8_t sx[4], const int8_t sy[4], float out[4]);

/** A laptop parancsa (bármely TD_* parancs) – frissíti a heartbeatet. */
void td_heartbeat(td_core_t *c, int64_t now);

/** 1. lépés: élesítési kérés. NULL = elfogadva (PENDING), különben az elutasítás oka. */
const char *td_arm_request(td_core_t *c, int64_t now, const td_input_t *in);

/** 2. lépés: megerősítés. NULL = ARMED, különben az elutasítás oka (és DISARMED). */
const char *td_arm_confirm(td_core_t *c, int64_t now, const td_input_t *in);

/** Minden mintára: NULL, ha maradhat; különben a DISARM oka (a hívó DISARM-ol). PENDING lejáratát is kezeli. */
const char *td_check(td_core_t *c, int64_t now, const td_input_t *in);

/** Azonnali DISARM (billentyű, külső ok). */
void td_disarm(td_core_t *c);

const char *td_state_name(td_state_t s);
