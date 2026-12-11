#include "tilt_demo_core.h"

#include <math.h>
#include <stddef.h>

void td_init(td_core_t *c)
{
    c->state = TD_DISARMED;
    c->pend_t = c->arm_t = 0;
    c->last_hb = 0;
}

void td_duty(float roll, float pitch, const int8_t sx[4], const int8_t sy[4], float out[4])
{
    for (int i = 0; i < 4; i++) {
        /* a sarok "lesüllyedése" fokban: jobb oldal (sy = −1) roll > 0-nál, elöl (sx = +1) pitch > 0-nál süllyed */
        const float down = roll * (float)(-sy[i]) + pitch * (float)sx[i];
        float d = (down - TD_DEADBAND_DEG) / (TD_FULL_DEG - TD_DEADBAND_DEG) * TD_DUTY_MAX;
        if (!(d > 0.0f)) {          /* NaN-t is 0-ra viszi */
            d = 0.0f;
        }
        out[i] = d > TD_DUTY_MAX ? TD_DUTY_MAX : d;
    }
}

void td_heartbeat(td_core_t *c, int64_t now)
{
    c->last_hb = now;
}

static const char *preconditions(const td_core_t *c, int64_t now, const td_input_t *in)
{
    if (!in->fresh) {
        return "nincs friss IMU adat";
    }
    if (!in->ctrl_ok) {
        return "a fő szabályozó vészleállításban van";
    }
    if (c->last_hb == 0 || now - c->last_hb > TD_HB_TIMEOUT_US) {
        return "nincs friss parancs a laptopról";
    }
    if (!(fabsf(in->roll) < TD_LEVEL_DEG && fabsf(in->pitch) < TD_LEVEL_DEG)) {
        return "nem vízszintes (|roll|, |pitch| < 5° kell)";
    }
    if (!(fabsf(in->roll_rate) < TD_STILL_DPS && fabsf(in->pitch_rate) < TD_STILL_DPS)) {
        return "nincs nyugalomban (mozog)";
    }
    return NULL;
}

const char *td_arm_request(td_core_t *c, int64_t now, const td_input_t *in)
{
    if (c->state != TD_DISARMED) {
        return "már folyamatban van / ARMED";
    }
    const char *why = preconditions(c, now, in);
    if (why) {
        return why;
    }
    c->state = TD_PENDING;
    c->pend_t = now;
    return NULL;
}

const char *td_arm_confirm(td_core_t *c, int64_t now, const td_input_t *in)
{
    if (c->state != TD_PENDING) {
        return "nincs élesítési kérés (előbb T)";
    }
    if (now - c->pend_t > TD_PENDING_US) {
        c->state = TD_DISARMED;
        return "a megerősítés késve jött (5 s)";
    }
    const char *why = preconditions(c, now, in);
    if (why) {
        c->state = TD_DISARMED;
        return why;
    }
    c->state = TD_ARMED;
    c->arm_t = now;
    return NULL;
}

const char *td_check(td_core_t *c, int64_t now, const td_input_t *in)
{
    if (c->state == TD_PENDING && now - c->pend_t > TD_PENDING_US) {
        c->state = TD_DISARMED; /* lejárt kérés: csendben visszaáll */
        return NULL;
    }
    if (c->state != TD_ARMED) {
        return NULL;
    }
    if (now - c->last_hb > TD_HB_TIMEOUT_US) {
        return "a laptop parancsa 300 ms-nál régebbi (Wi-Fi?)";
    }
    if (now - c->arm_t > TD_MAX_ARMED_US) {
        return "30 s letelt";
    }
    if (!in->fresh) {
        return "nincs friss IMU adat";
    }
    if (!in->ctrl_ok) {
        return "a fő szabályozó vészleállítást jelzett";
    }
    if (!(fabsf(in->roll) <= TD_TILT_LIMIT_DEG && fabsf(in->pitch) <= TD_TILT_LIMIT_DEG)) {
        return "dőlés > 60°";
    }
    return NULL;
}

void td_disarm(td_core_t *c)
{
    c->state = TD_DISARMED;
}

const char *td_state_name(td_state_t s)
{
    switch (s) {
    case TD_PENDING: return "PENDING";
    case TD_ARMED:   return "ARMED";
    default:         return "DISARMED";
    }
}
