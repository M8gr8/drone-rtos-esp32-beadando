#include "imu_task.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/task.h"
#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "imu";

static TaskHandle_t  s_task;
static QueueHandle_t s_queue;
/*
 * Az utolsó timer megszakítás ideje (esp_timer µs, alsó 32 bit). ISR írja, az IMU taszk olvassa.
 * 32 bites atomi változó: az Xtensa 32 bites igazított írása/olvasása egyetlen utasítás, így nem
 * "szakadhat" (a korábbi 64 bites volatile két utasításból állt). A latenciához elég az alsó 32 bit:
 * az előjel nélküli különbség a ~71 percenkénti átfordulásnál is helyes.
 * (A notification értékébe azért nem tesszük, mert az a számláló szerepét venné el: abból számoljuk
 * az elveszett tickeket.)
 */
static _Atomic uint32_t s_isr_t32;

/* Közös statisztika a két mag között -> spinlock (portMUX), nem elég a taszk-szintű lock. */
static portMUX_TYPE  s_stats_lock = portMUX_INITIALIZER_UNLOCKED;
static imu_timing_t  s_stats_pub;
static bool          s_stats_new;
static imu_health_t  s_health; /* csak az IMU taszk írja; olvasás spinlockkal */

/*
 * gptimer alarm megszakítás: csak időbélyeget rögzít és felébreszti az IMU taszkot.
 * A visszatérési érték jelzi, hogy a megszakítás végén kell-e taszkváltás (portYIELD_FROM_ISR).
 */
static bool IRAM_ATTR on_alarm(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *ctx)
{
    BaseType_t hp_woken = pdFALSE;
    atomic_store_explicit(&s_isr_t32, (uint32_t)esp_timer_get_time(), memory_order_relaxed);
    vTaskNotifyGiveFromISR(s_task, &hp_woken);
    return hp_woken == pdTRUE;
}

/* A timert az IMU taszkból hozzuk létre -> a megszakítás is a taszk magján (Core 1) lesz. */
static esp_err_t timer_start(void)
{
    gptimer_handle_t timer;
    const gptimer_config_t cfg = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000, /* 1 tick = 1 us */
    };
    ESP_RETURN_ON_ERROR(gptimer_new_timer(&cfg, &timer), TAG, "gptimer_new_timer");

    const gptimer_alarm_config_t alarm = {
        .alarm_count = IMU_PERIOD_US,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    ESP_RETURN_ON_ERROR(gptimer_set_alarm_action(timer, &alarm), TAG, "set_alarm");

    const gptimer_event_callbacks_t cbs = { .on_alarm = on_alarm };
    ESP_RETURN_ON_ERROR(gptimer_register_event_callbacks(timer, &cbs, NULL), TAG, "callbacks");
    ESP_RETURN_ON_ERROR(gptimer_enable(timer), TAG, "enable");
    ESP_RETURN_ON_ERROR(gptimer_start(timer), TAG, "start");
    return ESP_OK;
}

/* Egy 1 s-os ablak gyűjtője (csak az IMU taszk használja). */
typedef struct {
    uint32_t n, n_late;
    int32_t  pmin, pmax, dmin, dmax, lmin, lmax, rmax;
    int64_t  psum, dsum_abs, lsum, rsum;
} window_t;

static void window_reset(window_t *w)
{
    memset(w, 0, sizeof(*w));
    w->pmin = INT32_MAX; w->pmax = INT32_MIN;
    w->dmin = INT32_MAX; w->dmax = INT32_MIN;
    w->lmin = INT32_MAX; w->lmax = INT32_MIN;
}

static void imu_task(void *arg)
{
    /* Előbb logolunk, csak utána indul a timer: a soros kiírás ms-okig tarthat, és az első
     * mintát késleltetné (az első mérésben ez 1578 us-os hamis "jittert" okozott). */
    ESP_LOGI(TAG, "IMU taszk fut: core %d, prio %d, %d Hz (%d us)",
             xPortGetCoreID(), IMU_TASK_PRIO, IMU_RATE_HZ, IMU_PERIOD_US);
    ESP_ERROR_CHECK(timer_start());

    window_t w;
    window_reset(&w);
    int64_t  prev_t = 0;
    int32_t  worst_abs_dev = 0;
    uint32_t missed = 0, drops = 0, spi_err = 0;

    for (;;) {
        /* Várakozás a timer megszakításra. A visszaadott szám > 1, ha közben tickek vesztek el. */
        uint32_t ticks = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        int64_t now = esp_timer_get_time();
        if (ticks == 0) {
            ESP_LOGW(TAG, "Nincs timer tick 100 ms óta!");
            continue;
        }
        missed += ticks - 1;
        int32_t latency = (int32_t)((uint32_t)now - atomic_load_explicit(&s_isr_t32, memory_order_relaxed));

        imu_sample_t s = { .t_us = now };
        esp_err_t err = mpu6500_read_raw(MPU_SPI_FAST, &s.raw);
        int32_t read_us = (int32_t)(esp_timer_get_time() - now);

        if (err != ESP_OK) {
            spi_err++;
        } else if (xQueueSend(s_queue, &s, 0) != pdTRUE) {
            drops++; /* a feldolgozó nem győzi -> eldobjuk, az IMU taszk nem blokkolhat */
        }
        uint32_t late_now = 0, fault_now = 0;

        if (prev_t == 0) { /* az első mintának nincs periódusa */
            prev_t = now;
            continue;
        }
        int32_t period = (int32_t)(now - prev_t);
        int32_t dev = period - IMU_PERIOD_US;
        prev_t = now;

        w.n++;
        w.psum += period;     w.dsum_abs += abs(dev); w.lsum += latency; w.rsum += read_us;
        if (period < w.pmin) w.pmin = period;
        if (period > w.pmax) w.pmax = period;
        if (dev < w.dmin) w.dmin = dev;
        if (dev > w.dmax) w.dmax = dev;
        if (latency < w.lmin) w.lmin = latency;
        if (latency > w.lmax) w.lmax = latency;
        if (read_us > w.rmax) w.rmax = read_us;
        if (abs(dev) > IMU_LATE_THRESH_US) { w.n_late++; late_now = 1; }
        if (abs(dev) > IMU_FAULT_DEV_US) { fault_now = 1; }
        if (abs(dev) > worst_abs_dev) worst_abs_dev = abs(dev);

        if (w.n >= IMU_RATE_HZ) { /* 1 s-os ablak vége -> publikálás */
            imu_timing_t t = {
                .n = w.n, .n_late = w.n_late,
                .period_min_us = w.pmin, .period_max_us = w.pmax,
                .period_avg_us = (float)w.psum / w.n,
                .dev_min_us = w.dmin, .dev_max_us = w.dmax,
                .dev_avg_abs_us = (float)w.dsum_abs / w.n,
                .lat_min_us = w.lmin, .lat_max_us = w.lmax,
                .lat_avg_us = (float)w.lsum / w.n,
                .read_max_us = w.rmax, .read_avg_us = (float)w.rsum / w.n,
                .worst_abs_dev_us = worst_abs_dev,
                .missed_ticks = missed, .queue_drops = drops, .spi_errors = spi_err,
            };
            taskENTER_CRITICAL(&s_stats_lock);
            s_stats_pub = t;
            s_stats_new = true;
            taskEXIT_CRITICAL(&s_stats_lock);
            window_reset(&w);
        }

        /* Összesített számlálók frissítése (a spinlock itt ~1 us alatti, a cross-core olvasás miatt kell) */
        taskENTER_CRITICAL(&s_stats_lock);
        s_health.samples += (err == ESP_OK);
        s_health.late += late_now;
        s_health.late_fault += fault_now;
        s_health.missed_ticks = missed;
        s_health.queue_drops = drops;
        s_health.spi_errors = spi_err;
        taskEXIT_CRITICAL(&s_stats_lock);
    }
}

esp_err_t imu_task_start(QueueHandle_t out_queue)
{
    s_queue = out_queue;
    BaseType_t ok = xTaskCreatePinnedToCore(imu_task, "imu", IMU_TASK_STACK, NULL,
                                            IMU_TASK_PRIO, &s_task, IMU_TASK_CORE);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

bool imu_timing_get(imu_timing_t *out)
{
    bool fresh;
    taskENTER_CRITICAL(&s_stats_lock);
    fresh = s_stats_new;
    if (fresh) {
        *out = s_stats_pub;
        s_stats_new = false;
    }
    taskEXIT_CRITICAL(&s_stats_lock);
    return fresh;
}

void imu_health_get(imu_health_t *out)
{
    taskENTER_CRITICAL(&s_stats_lock);
    *out = s_health;
    taskEXIT_CRITICAL(&s_stats_lock);
}
