#include "sysmon.h"

#include <inttypes.h>
#include <string.h>

#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "sysmon";

#if CONFIG_SYSMON_ENABLE

/* A figyelt taszkok nevei (a rendszer összes taszkja, DEVLOG 19. lépés).
 * Ami nincs a listán, az nem jelenik meg taszkként, de a magonkénti terhelés (100 − IDLEx) ettől pontos marad. */
static const char *const s_names[] = {
    "imu", "proc", "telem", "log", "led", "sysmon",
    "IDLE0", "IDLE1", "ipc0", "ipc1", "esp_timer", "wifi", "tcpip", "sys_evt", "Tmr Svc", "stress", "democmd",
};

static TaskHandle_t       s_task;
static portMUX_TYPE       s_lock = portMUX_INITIALIZER_UNLOCKED; /* s_last védelme (több taszk olvashatja) */
static sysmon_report_t    s_last;
static bool               s_have_last;

/* Előző futásidő-számlálók (taszk-handle szerint) a %-számításhoz. */
typedef struct {
    TaskHandle_t h;
    uint32_t     rt;
} prev_t;
static prev_t   s_prev[SYSMON_MAX_TASKS];
static int      s_nprev;
static int64_t  s_prev_t;

static uint32_t prev_rt(TaskHandle_t h)
{
    for (int i = 0; i < s_nprev; i++) {
        if (s_prev[i].h == h) {
            return s_prev[i].rt;
        }
    }
    return 0; /* új taszk: indulás óta */
}

static TaskStatus_t s_st[SYSMON_MAX_TASKS]; /* statikus: ne a stacken legyen */

/* Taszkonként rövid zárak (LIGHT módszer). Visszaadja a taszkok számát. */
static int query(uint32_t *query_us)
{
    int n = 0;
    const int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < sizeof(s_names) / sizeof(s_names[0]) && n < SYSMON_MAX_TASKS; i++) {
        TaskHandle_t h = xTaskGetHandle(s_names[i]);  /* rövid zár: névkeresés */
        if (!h) {
            continue;
        }
        vTaskGetInfo(h, &s_st[n], pdFALSE, eReady);    /* rövid zár: TCB mezők másolása, stack-vizsgálat nélkül */
        s_st[n].usStackHighWaterMark = uxTaskGetStackHighWaterMark2(h); /* zár nélkül */
        n++;
    }
    *query_us = (uint32_t)(esp_timer_get_time() - t0);
    return n;
}

static void sample(void)
{
    sysmon_report_t r = { 0 };
    const int n = query(&r.query_us);
    const int64_t now = esp_timer_get_time();
    const int64_t win = now - s_prev_t; /* az első futásnál: indulás óta */
    r.t_us = now;
    r.window_s = win / 1e6f;
    r.core_load[0] = r.core_load[1] = -1.0f;

    prev_t next[SYSMON_MAX_TASKS];
    int nnext = 0;
    for (int i = 0; i < n && r.n < SYSMON_MAX_TASKS; i++) {
        const TaskStatus_t *s = &s_st[i];
        sysmon_task_t *o = &r.t[r.n++];
        strlcpy(o->name, s->pcTaskName, sizeof(o->name));
        BaseType_t core = xTaskGetCoreID(s->xHandle);
        o->core = (core == tskNO_AFFINITY) ? -1 : (int8_t)core;
        o->prio = (uint8_t)s->uxCurrentPriority;
        const uint32_t d = s->ulRunTimeCounter - prev_rt(s->xHandle); /* 32 bites átfordulás-biztos különbség */
        o->cpu_pct = win > 0 ? 100.0f * d / (float)win : 0.0f;
        o->stack_free = s->usStackHighWaterMark;
        next[nnext++] = (prev_t){ .h = s->xHandle, .rt = s->ulRunTimeCounter };
        if (strcmp(o->name, "IDLE0") == 0) {
            r.core_load[0] = 100.0f - o->cpu_pct;
        } else if (strcmp(o->name, "IDLE1") == 0) {
            r.core_load[1] = 100.0f - o->cpu_pct;
        }
    }
    memcpy(s_prev, next, sizeof(prev_t) * nnext);
    s_nprev = nnext;
    s_prev_t = now;

    /* Rendezés: mag, majd CPU % szerint csökkenő (csak a kiírás kedvéért). */
    for (int i = 1; i < r.n; i++) {
        for (int j = i; j > 0; j--) {
            sysmon_task_t *a = &r.t[j - 1], *b = &r.t[j];
            bool swap = (a->core > b->core) || (a->core == b->core && a->cpu_pct < b->cpu_pct);
            if (!swap) {
                break;
            }
            sysmon_task_t tmp = *a; *a = *b; *b = tmp;
        }
    }

    taskENTER_CRITICAL(&s_lock);
    r.seq = s_last.seq + 1;
    s_last = r;
    s_have_last = true;
    taskEXIT_CRITICAL(&s_lock);

    /* Kiírás: ez a legalacsonyabb prioritású saját taszk, a szinkron UART-várakozás csak saját magát fogja. */
    ESP_LOGI(TAG, "CPU LIGHT, ablak %.1f s, lekérdezés %" PRIu32 " us | Core0 %.1f%%  Core1 %.1f%% | %d taszk",
             r.window_s, r.query_us,
             r.core_load[0], r.core_load[1], r.n);
    for (int i = 0; i < r.n; i++) {
        const sysmon_task_t *t = &r.t[i];
        char core[4];
        snprintf(core, sizeof(core), "%c", t->core < 0 ? '-' : '0' + t->core);
        ESP_LOGI(TAG, "  %-10s core %s prio %2u  CPU %6.2f%%  stack szabad %5" PRIu32 " B",
                 t->name, core, t->prio, t->cpu_pct, t->stack_free);
    }
}

static void sysmon_task(void *arg)
{
    const TickType_t period = CONFIG_SYSMON_PERIOD_S > 0 ? pdMS_TO_TICKS(CONFIG_SYSMON_PERIOD_S * 1000)
                                                         : portMAX_DELAY;
    s_prev_t = 0;
    for (;;) {
        /* Periódus lejárta VAGY kérés (task notification) -> egy lekérdezés. */
        ulTaskNotifyTake(pdTRUE, period);
        sample();
    }
}

esp_err_t sysmon_start(void)
{
    ESP_LOGI(TAG, "CPU-statisztika: LIGHT mód, %s",
             CONFIG_SYSMON_PERIOD_S > 0 ? "periodikus + kérésre" : "csak kérésre (STATS parancs)");
    if (CONFIG_SYSMON_PERIOD_S > 0) {
        ESP_LOGI(TAG, "Periódus: %d s", CONFIG_SYSMON_PERIOD_S);
    }
    BaseType_t ok = xTaskCreatePinnedToCore(sysmon_task, "sysmon", SYSMON_TASK_STACK, NULL,
                                            SYSMON_TASK_PRIO, &s_task, SYSMON_TASK_CORE);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void sysmon_request(void)
{
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

bool sysmon_last(sysmon_report_t *out)
{
    taskENTER_CRITICAL(&s_lock);
    bool ok = s_have_last;
    if (ok) {
        *out = s_last;
    }
    taskEXIT_CRITICAL(&s_lock);
    return ok;
}

#else /* !CONFIG_SYSMON_ENABLE */

esp_err_t sysmon_start(void)
{
    ESP_LOGI(TAG, "CPU-statisztika kikapcsolva (CONFIG_SYSMON_ENABLE=n)");
    return ESP_OK;
}

void sysmon_request(void)
{
}

bool sysmon_last(sysmon_report_t *out)
{
    (void)out;
    return false;
}

#endif
