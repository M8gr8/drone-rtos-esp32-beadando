#include "tilt_demo.h"

#include <stdatomic.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "control.h"
#include "log_task.h"
#include "motor.h"
#include "tilt_demo_core.h"

#if CONFIG_TILT_DEMO

static const char *TAG = "tiltdemo";

static portMUX_TYPE       s_mux = portMUX_INITIALIZER_UNLOCKED;
static td_core_t          s_core;          /* s_mux védi */
static td_input_t         s_in;            /* utolsó bemenet a feldolgozótól (s_mux) */
static float              s_duty[4];       /* utolsó számolt kitöltés (s_mux) */
static _Atomic int64_t    s_last_step;     /* a feldolgozó utolsó hívása (az őrnek) */
static const char *volatile s_msg = "DISARMED (élesítés: T, majd Y)";
static int8_t             s_sx[4], s_sy[4];
static esp_timer_handle_t s_wd;
static bool               s_wd_ok;         /* a független őr fut; nélküle nincs élesítés */

static void do_disarm(const char *why)
{
    motor_disarm(why);   /* mindig: a 0 kiírása biztonságos, a tilt-demo és a PID flagjét is törli */
    s_msg = why;
    log_postf(TAG, ESP_LOG_WARN, "DISARM: %s", why);
}

/* Független őr (esp_timer taszk, Core 0, 20 ms): ha a feldolgozó megállna, vagy a laptop elhallgat. */
static void watchdog_cb(void *arg)
{
    const int64_t now = esp_timer_get_time();
    const char *why = NULL;
    portENTER_CRITICAL(&s_mux);
    const bool active = (s_core.state == TD_ARMED);
    if (active || motor_demo_is_armed()) {
        if (now - atomic_load(&s_last_step) > 50000) {
            why = "őr: a feldolgozó 50 ms óta nem futott";
        } else if (now - s_core.last_hb > TD_HB_TIMEOUT_US + 50000) {
            why = "őr: nincs laptop-parancs";
        } else if (active && now - s_core.arm_t > TD_MAX_ARMED_US + 50000) {
            why = "őr: 30 s letelt";
        }
        if (why) {
            td_disarm(&s_core);
        }
    }
    portEXIT_CRITICAL(&s_mux);
    if (why) {
        do_disarm(why);
    }
}

void tilt_demo_init(void)
{
    static const ctrl_motor_pos_t layout[4] = CTRL_MOTOR_LAYOUT; /* a fő keverő azonosított geometriája */
    for (int i = 0; i < 4; i++) {
        s_sx[i] = layout[i].sx;
        s_sy[i] = layout[i].sy;
    }
    td_init(&s_core);
    atomic_store(&s_last_step, 0);
    const esp_timer_create_args_t a = { .callback = watchdog_cb, .name = "td_wd" };
    s_wd_ok = esp_timer_create(&a, &s_wd) == ESP_OK && esp_timer_start_periodic(s_wd, 20000) == ESP_OK;
    if (!s_wd_ok) {
        ESP_LOGE(TAG, "A független őr nem indult -> a tilt-demo NEM élesíthető");
    }
    ESP_LOGW(TAG, "TILT-DEMO mód lefordítva: DISARMED. Élesítés a laptopról (T, majd Y), max. %.0f%%, holtsáv %.0f°, "
                  "DISARM: bármely billentyű / 300 ms parancs-kiesés / > 60° / 30 s", TD_DUTY_MAX * 100, TD_DEADBAND_DEG);
}

void tilt_demo_step(const attitude_t *att, int64_t now, bool ctrl_ok)
{
    const td_input_t in = {
        .roll = att->roll_deg, .pitch = att->pitch_deg,
        .roll_rate = att->roll_rate_dps, .pitch_rate = att->pitch_rate_dps,
        .fresh = att->valid, .ctrl_ok = ctrl_ok,
    };
    float d[4];
    td_duty(in.roll, in.pitch, s_sx, s_sy, d);

    portENTER_CRITICAL(&s_mux);
    s_in = in;
    memcpy(s_duty, d, sizeof(d));
    const char *why = td_check(&s_core, now, &in);
    if (why) {
        td_disarm(&s_core);
    }
    const td_state_t st = s_core.state;
    const int64_t armed_for = now - s_core.arm_t;
    portEXIT_CRITICAL(&s_mux);
    atomic_store(&s_last_step, now);

    if (why) {
        do_disarm(why);
    } else if (st == TD_ARMED) {
        if (motor_demo_is_armed()) {
            motor_demo_set(d);
        } else if (armed_for > 100000) {
            /* a kimenetet más állította le (pl. motor_disarm a fő vészleállításból): a demó is DISARMED */
            portENTER_CRITICAL(&s_mux);
            td_disarm(&s_core);
            portEXIT_CRITICAL(&s_mux);
            do_disarm("a motor driver leállt (külső DISARM)");
        }
        /* (az első 100 ms-ban a megerősítés épp élesíti a drivert: ez a lépés kimarad) */
    } else if (motor_demo_is_armed()) {
        do_disarm("állapot-eltérés: a demó nem ARMED"); /* sosem maradhat élesítve DISARMED állapotban */
    }
}

bool tilt_demo_command(const char *cmd)
{
    if (strncmp(cmd, "TD_", 3) != 0) {
        return false;
    }
    const int64_t now = esp_timer_get_time();
    const char *why = NULL;
    portENTER_CRITICAL(&s_mux);
    td_heartbeat(&s_core, now);                 /* bármely TD_ parancs friss laptop-parancsnak számít */
    td_input_t in = s_in;
    in.fresh = in.fresh && (now - atomic_load(&s_last_step) < 50000);
    if (strncmp(cmd, "TD_HB", 5) == 0) {
        portEXIT_CRITICAL(&s_mux);
        return true;
    }
    if (strncmp(cmd, "TD_DISARM", 9) == 0) {
        td_disarm(&s_core);
        portEXIT_CRITICAL(&s_mux);
        do_disarm("billentyű (laptop)");
        return true;
    }
    if (strncmp(cmd, "TD_ARM_REQ", 10) == 0) {
        why = td_arm_request(&s_core, now, &in);
        portEXIT_CRITICAL(&s_mux);
        s_msg = why ? why : "PENDING: megerősítés Y-nal 5 s-on belül";
        log_postf(TAG, ESP_LOG_WARN, "élesítési kérés: %s", why ? why : "elfogadva, megerősítésre vár");
        return true;
    }
    if (strncmp(cmd, "TD_ARM_CONFIRM", 14) == 0) {
        why = s_wd_ok ? td_arm_confirm(&s_core, now, &in) : "a független őr nem fut";
        if (why) {
            td_disarm(&s_core);
        }
        portEXIT_CRITICAL(&s_mux);
        if (!why && motor_demo_arm() != ESP_OK) {
            portENTER_CRITICAL(&s_mux);
            td_disarm(&s_core);
            portEXIT_CRITICAL(&s_mux);
            why = "a motor driver elutasította";
        }
        if (why) {
            do_disarm(why);
        } else {
            s_msg = "ARMED: dönts! (bármely billentyű = STOP)";
            log_postf(TAG, ESP_LOG_WARN, "ARMED (max. 30 s, max. %.0f%%)", TD_DUTY_MAX * 100);
        }
        return true;
    }
    portEXIT_CRITICAL(&s_mux);
    do_disarm("ismeretlen TD_ parancs");  /* biztonságos irány */
    return true;
}

void tilt_demo_status(tilt_demo_status_t *st)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    const td_state_t s = s_core.state;
    int64_t left = 0;
    if (s == TD_ARMED) {
        left = TD_MAX_ARMED_US - (now - s_core.arm_t);
    } else if (s == TD_PENDING) {
        left = TD_PENDING_US - (now - s_core.pend_t);
    }
    memcpy(st->duty, s_duty, sizeof(s_duty));
    portEXIT_CRITICAL(&s_mux);
    st->state = td_state_name(s);
    st->left_s = left > 0 ? (int)((left + 999999) / 1000000) : 0;
    st->msg = s_msg;
}

#else

void tilt_demo_status(tilt_demo_status_t *st)
{
    memset(st, 0, sizeof(*st));
    st->state = "OFF";
    st->msg = "";
}

#endif
