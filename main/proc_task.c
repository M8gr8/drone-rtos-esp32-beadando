#include "proc_task.h"

#include <inttypes.h>
#include <string.h>

#include "freertos/task.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"

#include "attitude.h"
#include "control.h"
#include "imu_task.h"
#include "log_task.h"
#include "motor.h"
#include "mpu6500.h"
#include "telemetry.h"
#include "tilt_demo.h"

static const char *TAG = "proc";

static QueueHandle_t s_queue;

/* Kalibráció alatt: hosszú várakozás + figyelmeztetés (a motorok ilyenkor még biztosan nem élesek). */
static bool receive(imu_sample_t *s)
{
    if (xQueueReceive(s_queue, s, pdMS_TO_TICKS(500)) != pdTRUE) {
        ESP_LOGW(TAG, "Nincs IMU adat 500 ms óta");
        return false;
    }
    return true;
}

/* Szabályozás alatt: CTRL_STALE_US-nál alig tovább várunk, hogy a vészleállítás időben lefusson.
 * A FreeRTOS tick 10 ms, egy N tickes várakozás a hívás fázisától függően (N-1)..N tick hosszú,
 * ezért +1 tick: a timeout 20..30 ms, így sosem jelez a 20 ms-os határ előtt. */
static bool receive_ctrl(imu_sample_t *s)
{
    return xQueueReceive(s_queue, s, pdMS_TO_TICKS(CTRL_STALE_US / 1000) + 1) == pdTRUE;
}

/*
 * Giroszkóp nullpont-kalibráció: GYRO_CAL_SAMPLES mintát átlagol (2 s @ 500 Hz).
 * Ha valamelyik tengely szórása túl nagy (mozgott a lap), újrapróbálja.
 */
static void calibrate_gyro(gyro_cal_t *cal)
{
    for (int attempt = 1; attempt <= GYRO_CAL_RETRIES; attempt++) {
        ESP_LOGI(TAG, "Giroszkóp kalibráció (%d/%d): tartsd mozdulatlanul a lapot %d mintán át...",
                 attempt, GYRO_CAL_RETRIES, GYRO_CAL_SAMPLES);
        gyro_cal_acc_t acc;
        gyro_cal_reset(&acc);
        while (acc.n < GYRO_CAL_SAMPLES) {
            imu_sample_t s;
            if (receive(&s)) {
                gyro_cal_add(&acc, &s.raw);
            }
        }
        gyro_cal_finish(&acc, cal);
        ESP_LOGI(TAG, "Gyro offset [dps]: x %+.3f  y %+.3f  z %+.3f | zaj szórás [dps]: %.3f %.3f %.3f",
                 cal->bias_dps[0], cal->bias_dps[1], cal->bias_dps[2],
                 cal->std_dps[0], cal->std_dps[1], cal->std_dps[2]);
        if (cal->still) {
            return;
        }
        ESP_LOGW(TAG, "Mozgás a kalibráció alatt (szórás > %.2f dps), újra...", GYRO_CAL_MAX_STD_DPS);
    }
    ESP_LOGW(TAG, "Kalibráció mozgás mellett elfogadva, a dőlésszög lassan sodródhat");
}

/*
 * Minden mintára: szűrő lépés (roll/pitch) + szabályozó (vészleállítás, PID, keverő).
 * 10 Hz-en állapot-, 1 Hz-en időzítési üzenetet küld a naplózó taszknak és a telemetriának.
 */
static void proc_task(void *arg)
{
    gyro_cal_t cal;
    calibrate_gyro(&cal);
    attitude_t att;
    attitude_reset(&att);
    ctrl_init();
    /* A kalibráció végi (szinkron) naplózás alatt felgyűlt, elavult mintákat eldobjuk:
     * a szabályozó friss adattal indul, nem egy induló STALE vészleállítással. */
    xQueueReset(s_queue);

    const uint32_t cyc_per_us = esp_rom_get_cpu_ticks_per_us();
    uint32_t pt_n = 0, pt_max = 0;
    uint64_t pt_sum = 0;
    uint32_t pid_n = 0, pid_max = 0, pid_min = UINT32_MAX;
    uint64_t pid_sum = 0;
    uint32_t cs_max = 0;           /* teljes ctrl_step (biztonsági ellenőrzés + PID + motor_set) */
    int64_t age_max = 0;           /* a minta kora a ctrl_step hívásakor; a STALE-határ CTRL_STALE_US */
    int64_t next_print = 0;
    int64_t last_sample_t = esp_timer_get_time();

    for (;;) {
        imu_sample_t s;
        if (!receive_ctrl(&s)) {
            ctrl_on_no_data(esp_timer_get_time(), last_sample_t); /* ESTOP: nincs friss IMU adat */
            continue;
        }
        last_sample_t = s.t_us;

        /* Feldolgozási idő: csak a szűrő (konverzió + bias + atan2f/sqrtf + szűrés), CPU ciklusban.
         * Ha közben megszakítás vagy magasabb prioritású taszk fut ezen a magon, az is beleszámít (max). */
        uint32_t c0 = esp_cpu_get_cycle_count();
        attitude_update(&att, &s.raw, &cal, s.t_us);
        uint32_t dc = esp_cpu_get_cycle_count() - c0;
        pt_sum += dc;
        pt_n++;
        if (dc > pt_max) {
            pt_max = dc;
        }
        telem_publish_attitude(s.t_us, att.roll_deg, att.pitch_deg); /* nem blokkol (overwrite) */

        /* Szabályozás: vészleállítás-ellenőrzés + PID + keverő; ARMED nélkül a PWM 0 marad. */
        const ctrl_state_t *cs = ctrl_state();
        const uint32_t estop_before = cs->estop_count;
        const int64_t now = esp_timer_get_time();
        if (now - s.t_us > age_max) {
            age_max = now - s.t_us;
        }
        c0 = esp_cpu_get_cycle_count();
        ctrl_step(&att, s.t_us, now);
        dc = esp_cpu_get_cycle_count() - c0;
        if (dc > cs_max) {
            cs_max = dc;
        }
        /* Tilt-demo (CONFIG_TILT_DEMO, külön mód): a PID/keverő/vészleállítás UTÁN, azokat nem módosítja. */
        tilt_demo_step(&att, esp_timer_get_time(), cs->estop == CTRL_ESTOP_NONE);
        if (cs->estop == CTRL_ESTOP_NONE && cs->estop_count == estop_before) { /* a PID tényleg lefutott */
            pid_sum += cs->pid_cycles;
            pid_n++;
            if (cs->pid_cycles > pid_max) {
                pid_max = cs->pid_cycles;
            }
            if (cs->pid_cycles < pid_min) {
                pid_min = cs->pid_cycles;
            }
        }

        /* Kiírás: csak üzenet a naplózó taszknak (nem blokkol), a szabályozó hurok sosem vár a UART-ra. */
        if (s.t_us >= next_print) {
            log_snapshot_t snap = {
                .t_us = s.t_us, .roll = att.roll_deg, .pitch = att.pitch_deg,
                .roll_acc = att.roll_acc_deg, .pitch_acc = att.pitch_acc_deg,
                .cs = *cs, .armed = motor_is_armed(),
            };
            float cmd[MOTOR_COUNT];
            motor_get(cmd, snap.out);
            log_post_snapshot(&snap);
            telem_publish_ctrl(s.t_us, cs, snap.armed, snap.out);
            next_print = s.t_us + PROC_PRINT_PERIOD_US;
        }

        imu_timing_t tm;
        if (imu_timing_get(&tm)) {
            log_status_t st = {
                .tm = tm,
                .proc_n = pt_n,
                .proc_avg_us = pt_n ? (float)pt_sum / pt_n / cyc_per_us : 0.0f,
                .proc_max_us = (float)pt_max / cyc_per_us,
                .pid_n = pid_n,
                .pid_min_us = pid_n ? (float)pid_min / cyc_per_us : 0.0f,
                .pid_avg_us = pid_n ? (float)pid_sum / pid_n / cyc_per_us : 0.0f,
                .pid_max_us = (float)pid_max / cyc_per_us,
                .ctrl_step_max_us = (float)cs_max / cyc_per_us,
                .age_max_us = (float)age_max,
                .estop = cs->estop,
                .estop_count = cs->estop_count,
            };
            log_post_status(&st);
            telem_publish_status(&st);
            pt_n = pt_max = 0;
            pt_sum = 0;
            pid_n = pid_max = cs_max = 0;
            age_max = 0;
            pid_min = UINT32_MAX;
            pid_sum = 0;
        }
    }
}

esp_err_t proc_task_start(QueueHandle_t in_queue)
{
    s_queue = in_queue;
    BaseType_t ok = xTaskCreatePinnedToCore(proc_task, "proc", PROC_TASK_STACK, NULL,
                                            PROC_TASK_PRIO, NULL, PROC_TASK_CORE);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
