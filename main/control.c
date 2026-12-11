#include "control.h"

#include <math.h>
#include <string.h>

#include "esp_cpu.h"
#include "esp_log.h"
#include "log_task.h"

static const char *TAG = "ctrl";

/* A dőlés-vészleállítás csak CTRL_TILT_CLEAR_DEG alatt szűnik meg (hiszterézis: ne villogjon a határon). */
#define CTRL_TILT_CLEAR_DEG (CTRL_MAX_TILT_DEG - 5.0f)
/* Ennél nagyobb mintaköz esetén az I-tag nem integrál (pl. az előző minta óta adatkiesés volt). */
#define CTRL_MAX_DT_US      20000

typedef struct {
    float integ;
} pid_axis_t;

static const ctrl_motor_pos_t s_layout[MOTOR_COUNT] = CTRL_MOTOR_LAYOUT;

static ctrl_state_t s_st;  /* csak a feldolgozó taszk írja */
static pid_axis_t   s_roll, s_pitch;
static int64_t      s_last_t_us;

static inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* u = Kp*e + Ki*∫e - Kd*ráta, e = alapjel - szög */
static float pid_axis(pid_axis_t *p, float setpoint, float angle, float rate, float dt_s, float *i_out)
{
    const float e = setpoint - angle;
    if (dt_s > 0.0f) {
        p->integ = clampf(p->integ + CTRL_KI * e * dt_s, -CTRL_I_LIMIT, CTRL_I_LIMIT);
    }
    *i_out = p->integ;
    return clampf(CTRL_KP * e + p->integ - CTRL_KD * rate, -CTRL_OUT_LIMIT, CTRL_OUT_LIMIT);
}

void ctrl_init(void)
{
    memset(&s_st, 0, sizeof(s_st));
    memset(&s_roll, 0, sizeof(s_roll));
    memset(&s_pitch, 0, sizeof(s_pitch));
    s_last_t_us = 0;
    ESP_LOGI(TAG, "PID: Kp %.4f Ki %.4f Kd %.4f | I-limit %.2f, kimenet-limit %.2f | ESTOP: dőlés > %.0f°, "
             "IMU adat > %d ms", CTRL_KP, CTRL_KI, CTRL_KD, CTRL_I_LIMIT, CTRL_OUT_LIMIT,
             CTRL_MAX_TILT_DEG, CTRL_STALE_US / 1000);
}

const char *ctrl_estop_name(ctrl_estop_t e)
{
    switch (e) {
    case CTRL_ESTOP_NONE:  return "-";
    case CTRL_ESTOP_TILT:  return "TILT";
    case CTRL_ESTOP_STALE: return "STALE";
    default:               return "?";
    }
}

/* Vészleállítás: ARMED KI, minden kimenet és parancs 0, integrátorok törölve.
 * Minden lépésben meghívjuk, amíg a feltétel fennáll (idempotens). Csak belépéskor naplózunk,
 * a naplózó taszkon át (a szinkron UART-kiírás ~10 ms-ig blokkolná a hurkot), és a szöveget is csak
 * ekkor formázzuk: a float snprintf mintánként ~0,3 ms-ot vitt el (flash cache-kiszorítással együtt).
 * value: TILT esetén a dőlés [°], STALE esetén az adat kora [ms]. */
static void enter_estop(ctrl_estop_t why, float value)
{
    static const float zero[MOTOR_COUNT] = { 0 };
    motor_disarm(why == CTRL_ESTOP_TILT ? "ESTOP: dőlés" : "ESTOP: nincs friss IMU adat");
    motor_set(zero);
    s_roll.integ = s_pitch.integ = 0.0f;
    s_st.u_roll = s_st.u_pitch = s_st.i_roll = s_st.i_pitch = 0.0f;
    memset(s_st.duty, 0, sizeof(s_st.duty));
    if (s_st.estop != why) {
        if (s_st.estop == CTRL_ESTOP_NONE) {
            s_st.estop_count++;
        }
        if (why == CTRL_ESTOP_TILT) {
            log_eventf("VÉSZLEÁLLÍTÁS (TILT): dőlés %.1f° > %.0f° -> ARMED KI, minden motor 0",
                       value, CTRL_MAX_TILT_DEG);
        } else {
            log_eventf("VÉSZLEÁLLÍTÁS (STALE): nincs friss IMU adat, kor %.1f ms > %d ms -> ARMED KI, "
                       "minden motor 0", value, CTRL_STALE_US / 1000);
        }
        s_st.estop = why;
    }
}

static void leave_estop(void)
{
    if (s_st.estop != CTRL_ESTOP_NONE) {
        log_eventf("Vészleállítási feltétel (%s) megszűnt; ARMED KI marad, újraélesítés kell",
                   ctrl_estop_name(s_st.estop));
        s_st.estop = CTRL_ESTOP_NONE;
        s_last_t_us = 0; /* első lépés után ne integráljon a régi mintaközzel */
    }
}

void ctrl_on_no_data(int64_t now_us, int64_t last_sample_t_us)
{
    enter_estop(CTRL_ESTOP_STALE, (now_us - last_sample_t_us) / 1000.0f);
}

void ctrl_step(const attitude_t *att, int64_t sample_t_us, int64_t now_us)
{
    /* --- 1. Biztonsági feltételek (minden mintára, a PID előtt) --- */
    const int64_t age = now_us - sample_t_us;
    if (!att->valid || age > CTRL_STALE_US) {
        enter_estop(CTRL_ESTOP_STALE, age / 1000.0f);
        return;
    }
    const float tilt = fmaxf(fabsf(att->roll_deg), fabsf(att->pitch_deg));
    const float limit = (s_st.estop == CTRL_ESTOP_TILT) ? CTRL_TILT_CLEAR_DEG : CTRL_MAX_TILT_DEG;
    if (tilt > limit) {
        enter_estop(CTRL_ESTOP_TILT, tilt);
        return;
    }
    leave_estop();

    /* --- 2. PID + keverő (ez a mért "PID idő") --- */
    const uint32_t c0 = esp_cpu_get_cycle_count();

    const int64_t dt_us = s_last_t_us ? sample_t_us - s_last_t_us : 0;
    s_last_t_us = sample_t_us;
    const float dt_s = (dt_us > 0 && dt_us <= CTRL_MAX_DT_US) ? dt_us * 1e-6f : 0.0f;

    /* Alapjel: vízszintes (0°). Később a távirányítóból jöhet. */
    s_st.u_roll  = pid_axis(&s_roll,  0.0f, att->roll_deg,  att->roll_rate_dps,  dt_s, &s_st.i_roll);
    s_st.u_pitch = pid_axis(&s_pitch, 0.0f, att->pitch_deg, att->pitch_rate_dps, dt_s, &s_st.i_pitch);

    const float throttle = CTRL_DEMO_THROTTLE;
    for (int i = 0; i < MOTOR_COUNT; i++) {
        float d = throttle + s_st.u_roll * s_layout[i].sy - s_st.u_pitch * s_layout[i].sx;
        s_st.duty[i] = clampf(d, 0.0f, 1.0f);
    }

    s_st.pid_cycles = esp_cpu_get_cycle_count() - c0;

    /* --- 3. Kimenet: a driver ARMED nélkül csak eltárolja, a PWM 0 marad --- */
    motor_set(s_st.duty);
}

const ctrl_state_t *ctrl_state(void)
{
    return &s_st;
}
