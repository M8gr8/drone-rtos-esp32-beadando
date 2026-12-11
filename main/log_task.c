#include "log_task.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "proc"; /* a sorok tartalmilag a feldolgozóhoz tartoznak (szkriptek is erre szűrnek) */
static const char *TAG_EVT = "ctrl";

typedef enum { MSG_SNAPSHOT, MSG_STATUS, MSG_EVENT } msg_type_t;

typedef struct {
    const char      *tag;   /* statikus sztring */
    esp_log_level_t  level;
    char             text[LOG_EVENT_LEN];
} log_event_t;

typedef struct {
    msg_type_t type;
    union {
        log_snapshot_t snap;
        log_status_t   status;
        log_event_t    ev;
    };
} log_msg_t;

static QueueHandle_t s_q;
static atomic_uint   s_dropped;

static void post(const log_msg_t *m)
{
    if (!s_q || xQueueSend(s_q, m, 0) != pdTRUE) {
        atomic_fetch_add(&s_dropped, 1);
    }
}

void log_post_snapshot(const log_snapshot_t *s)
{
    log_msg_t m = { .type = MSG_SNAPSHOT, .snap = *s };
    post(&m);
}

void log_post_status(const log_status_t *s)
{
    log_msg_t m = { .type = MSG_STATUS, .status = *s };
    post(&m);
}

static void post_event(const char *tag, esp_log_level_t level, const char *fmt, va_list ap)
{
    log_msg_t m = { .type = MSG_EVENT, .ev = { .tag = tag, .level = level } };
    vsnprintf(m.ev.text, sizeof(m.ev.text), fmt, ap);
    post(&m);
}

void log_eventf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    post_event(TAG_EVT, ESP_LOG_WARN, fmt, ap);
    va_end(ap);
}

void log_postf(const char *tag, esp_log_level_t level, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    post_event(tag, level, fmt, ap);
    va_end(ap);
}

uint32_t log_dropped(void)
{
    return atomic_load(&s_dropped);
}

static void print_snapshot(const log_snapshot_t *s)
{
    const ctrl_state_t *cs = &s->cs;
    ESP_LOGI(TAG, "roll %+7.2f  pitch %+7.2f deg (acc %+7.2f %+7.2f) | PID u_r %+.3f u_p %+.3f"
             " | M %.3f %.3f %.3f %.3f -> PWM %.2f %.2f %.2f %.2f %s%s%s",
             s->roll, s->pitch, s->roll_acc, s->pitch_acc, cs->u_roll, cs->u_pitch,
             cs->duty[0], cs->duty[1], cs->duty[2], cs->duty[3],
             s->out[0], s->out[1], s->out[2], s->out[3], s->armed ? "ARMED" : "DISARMED",
             cs->estop ? " ESTOP:" : "", cs->estop ? ctrl_estop_name(cs->estop) : "");
}

static void print_status(const log_status_t *s)
{
    const imu_timing_t *tm = &s->tm;
    ESP_LOGI(TAG, "TIMING n=%" PRIu32 " late %" PRIu32 " | T avg %.2f min %" PRId32 " max %" PRId32
             " | dev min %+" PRId32 " max %+" PRId32 " avg|.| %.2f worst %" PRId32
             " | lat avg %.1f min %" PRId32 " max %" PRId32
             " | read avg %.1f max %" PRId32
             " | missed %" PRIu32 " drops %" PRIu32 " spierr %" PRIu32 " (us)",
             tm->n, tm->n_late, tm->period_avg_us, tm->period_min_us, tm->period_max_us,
             tm->dev_min_us, tm->dev_max_us, tm->dev_avg_abs_us, tm->worst_abs_dev_us,
             tm->lat_avg_us, tm->lat_min_us, tm->lat_max_us,
             tm->read_avg_us, tm->read_max_us,
             tm->missed_ticks, tm->queue_drops, tm->spi_errors);
    ESP_LOGI(TAG, "PROC n=%" PRIu32 " | szűrő idő avg %.2f max %.2f us | PID+keverő n=%" PRIu32
             " min %.2f avg %.2f max %.2f us | ctrl_step max %.2f us | minta kora max %.0f us"
             " | ESTOP %s (%" PRIu32 "x) | log drop %" PRIu32,
             s->proc_n, s->proc_avg_us, s->proc_max_us, s->pid_n, s->pid_min_us, s->pid_avg_us, s->pid_max_us,
             s->ctrl_step_max_us, s->age_max_us, ctrl_estop_name(s->estop), s->estop_count, log_dropped());
}

static void log_task(void *arg)
{
    log_msg_t m;
    for (;;) {
        if (xQueueReceive(s_q, &m, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        switch (m.type) {
        case MSG_SNAPSHOT: print_snapshot(&m.snap); break;
        case MSG_STATUS:   print_status(&m.status); break;
        case MSG_EVENT:    ESP_LOG_LEVEL(m.ev.level, m.ev.tag, "%s", m.ev.text); break;
        }
    }
}

esp_err_t log_task_start(void)
{
    s_q = xQueueCreate(LOG_QUEUE_LEN, sizeof(log_msg_t));
    if (!s_q) {
        return ESP_ERR_NO_MEM;
    }
    BaseType_t ok = xTaskCreatePinnedToCore(log_task, "log", LOG_TASK_STACK, NULL,
                                            LOG_TASK_PRIO, NULL, LOG_TASK_CORE);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
