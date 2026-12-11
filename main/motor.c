#include "motor.h"

#include <stdatomic.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "soc/soc_caps.h"
#include "log_task.h"

static const char *TAG = "motor";

#if SOC_LEDC_SUPPORT_HS_MODE
#define MOTOR_SPEED_MODE LEDC_HIGH_SPEED_MODE
#else
#define MOTOR_SPEED_MODE LEDC_LOW_SPEED_MODE
#endif
#define MOTOR_TIMER      LEDC_TIMER_0
#define MOTOR_RES        LEDC_TIMER_10_BIT
#define MOTOR_DUTY_MAX   ((1 << 10) - 1)

#if CONFIG_MOTOR_ALLOW_ARM
#define ARM_NOTE ""
#else
#define ARM_NOTE " (élesítés letiltva: MOTOR_ALLOW_ARM=n)"
#endif

static const int s_pins[MOTOR_COUNT] = {
    CONFIG_MOTOR_GPIO_1, CONFIG_MOTOR_GPIO_2, CONFIG_MOTOR_GPIO_3, CONFIG_MOTOR_GPIO_4,
};

static motor_mode_t      s_mode = MOTOR_MODE_DRY;
static atomic_bool       s_armed = false;
static SemaphoreHandle_t s_lock;
#if CONFIG_TILT_DEMO
/* Külön élesítés a tilt-demóhoz (NEM a PID útja: a MOTOR_ALLOW_ARM=n továbbra is tiltja a motor_arm()-ot). */
static atomic_bool       s_demo_armed = false;
#define DEMO_DRIVER_CAP  0.20f   /* hardveres-közeli felső korlát a driverben, a tilt-demo saját korlátjától függetlenül */
#endif
static float             s_cmd[MOTOR_COUNT];
static float             s_out[MOTOR_COUNT];

/* Más funkcióhoz használt vagy motorhoz alkalmatlan lábak. */
static bool pin_forbidden(int pin)
{
    switch (pin) {
    case 0:                         /* boot strapping (letöltő mód) */
    case 1: case 3:                 /* UART0 konzol */
    case 2:                         /* heartbeat LED */
    case 5: case 18: case 19: case 23: /* IMU SPI */
        return true;
    default:
        return (pin >= 6 && pin <= 11)   /* SPI flash */
            || (pin >= 34);              /* csak bemenet */
    }
}

static bool pins_valid(void)
{
    for (int i = 0; i < MOTOR_COUNT; i++) {
        if (s_pins[i] < 0) {
            return false; /* nincs hozzárendelve: nem hiba, csak száraz mód */
        }
        if (pin_forbidden(s_pins[i])) {
            ESP_LOGE(TAG, "M%d: a GPIO%d nem használható motorhoz -> száraz mód", i + 1, s_pins[i]);
            return false;
        }
        for (int j = 0; j < i; j++) {
            if (s_pins[j] == s_pins[i]) {
                ESP_LOGE(TAG, "M%d és M%d ugyanaz a GPIO%d -> száraz mód", j + 1, i + 1, s_pins[i]);
                return false;
            }
        }
    }
    return true;
}

/* Hívója tartja a lockot (vagy init alatt fut). */
static void write_outputs(const float duty[MOTOR_COUNT], bool force)
{
    for (int i = 0; i < MOTOR_COUNT; i++) {
        if (s_out[i] == duty[i] && !force) {
            continue; /* nincs változás: nem terheljük a LEDC-t (ARMED nélkül mindig 0) */
        }
        s_out[i] = duty[i];
        if (s_mode == MOTOR_MODE_PWM) {
            uint32_t d = (uint32_t)(duty[i] * MOTOR_DUTY_MAX + 0.5f);
            ledc_set_duty(MOTOR_SPEED_MODE, (ledc_channel_t)i, d);
            ledc_update_duty(MOTOR_SPEED_MODE, (ledc_channel_t)i);
        }
    }
}

esp_err_t motor_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock, ESP_ERR_NO_MEM, TAG, "mutex");
    atomic_store(&s_armed, false);
#if CONFIG_TILT_DEMO
    atomic_store(&s_demo_armed, false); /* indításkor és újraindításkor mindig DISARM */
#endif

    if (!pins_valid()) {
        s_mode = MOTOR_MODE_DRY;
        ESP_LOGW(TAG, "SZÁRAZ mód: motorlábak nincsenek megadva (menuconfig: Drone RTOS -> Motorok), "
                      "egyetlen GPIO sincs konfigurálva, a PID csak számol");
        return ESP_OK;
    }

    const ledc_timer_config_t tcfg = {
        .speed_mode = MOTOR_SPEED_MODE,
        .duty_resolution = MOTOR_RES,
        .timer_num = MOTOR_TIMER,
        .freq_hz = CONFIG_MOTOR_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&tcfg), TAG, "ledc_timer_config");

    for (int i = 0; i < MOTOR_COUNT; i++) {
        const ledc_channel_config_t ccfg = {
            .gpio_num = s_pins[i],
            .speed_mode = MOTOR_SPEED_MODE,
            .channel = (ledc_channel_t)i,
            .timer_sel = MOTOR_TIMER,
            .duty = 0,          /* induláskor 0 */
            .hpoint = 0,
        };
        ESP_RETURN_ON_ERROR(ledc_channel_config(&ccfg), TAG, "ledc_channel_config M%d", i + 1);
    }
    s_mode = MOTOR_MODE_PWM;
    ESP_LOGI(TAG, "PWM mód: M1..M4 = GPIO%d/%d/%d/%d, %d Hz, 10 bit, minden kitöltés 0, ARMED KI%s",
             s_pins[0], s_pins[1], s_pins[2], s_pins[3], CONFIG_MOTOR_PWM_FREQ_HZ, ARM_NOTE);
    return ESP_OK;
}

motor_mode_t motor_mode(void)
{
    return s_mode;
}

bool motor_is_armed(void)
{
    return atomic_load(&s_armed);
}

esp_err_t motor_arm(void)
{
#if !CONFIG_MOTOR_ALLOW_ARM
    ESP_LOGW(TAG, "Élesítés elutasítva: CONFIG_MOTOR_ALLOW_ARM=n");
    return ESP_ERR_NOT_ALLOWED;
#else
    if (s_mode != MOTOR_MODE_PWM) {
        ESP_LOGW(TAG, "Élesítés elutasítva: száraz mód (nincsenek motorlábak)");
        return ESP_ERR_NOT_ALLOWED;
    }
    atomic_store(&s_armed, true);
    ESP_LOGW(TAG, "ARMED BE");
    return ESP_OK;
#endif
}

void motor_disarm(const char *reason)
{
    static const float zero[MOTOR_COUNT] = { 0 };
    bool was_armed = atomic_exchange(&s_armed, false); /* előbb a flag: a motor_set innentől 0-t ad ki */
#if CONFIG_TILT_DEMO
    was_armed |= atomic_exchange(&s_demo_armed, false); /* minden disarm (vészleállítás is) a tilt-demót is leállítja */
#endif
    xSemaphoreTake(s_lock, portMAX_DELAY);             /* megvárjuk az esetleg épp futó motor_set-et */
    write_outputs(zero, true); /* disarmnál mindig kiírjuk a 0-t */
    xSemaphoreGive(s_lock);
    if (was_armed) {
        /* A disarm a szabályozó hurokból is jöhet (vészleállítás): naplózás nem blokkolva, a naplózó taszkon át. */
        log_postf(TAG, ESP_LOG_WARN, "ARMED KI, minden motor 0 (%s)", reason ? reason : "-");
    }
}

void motor_set(const float duty[MOTOR_COUNT])
{
    static const float zero[MOTOR_COUNT] = { 0 };
    if (xSemaphoreTake(s_lock, 0) != pdTRUE) {
        return; /* épp disarm fut: ez a lépés kimarad (2 ms múlva jön a következő) */
    }
    for (int i = 0; i < MOTOR_COUNT; i++) {
        float d = duty[i];
        s_cmd[i] = d < 0.0f ? 0.0f : (d > 1.0f ? 1.0f : d);
    }
#if CONFIG_TILT_DEMO
    if (atomic_load(&s_demo_armed)) {
        xSemaphoreGive(s_lock); /* a kimenet most a tilt-demóé; a PID kívánt értéke csak eltárolódik */
        return;
    }
#endif
    /* A flaget a lockon BELÜL olvassuk: a disarm a flag törlése után a lockra vár. */
    write_outputs(atomic_load(&s_armed) ? s_cmd : zero, false);
    xSemaphoreGive(s_lock);
}

#if CONFIG_TILT_DEMO
esp_err_t motor_demo_arm(void)
{
    if (s_mode != MOTOR_MODE_PWM) {
        log_postf(TAG, ESP_LOG_WARN, "Tilt-demo élesítés elutasítva: száraz mód (nincsenek motorlábak)");
        return ESP_ERR_NOT_ALLOWED;
    }
    atomic_store(&s_demo_armed, true);
    log_postf(TAG, ESP_LOG_WARN, "TILT-DEMO ARMED (kitöltés max. %.0f%%)", DEMO_DRIVER_CAP * 100.0f);
    return ESP_OK;
}

bool motor_demo_is_armed(void)
{
    return atomic_load(&s_demo_armed);
}

void motor_demo_set(const float duty[MOTOR_COUNT])
{
    static const float zero[MOTOR_COUNT] = { 0 };
    float d[MOTOR_COUNT];
    for (int i = 0; i < MOTOR_COUNT; i++) {
        const float x = duty[i];
        d[i] = (x > 0.0f) ? (x < DEMO_DRIVER_CAP ? x : DEMO_DRIVER_CAP) : 0.0f; /* NaN -> 0 */
    }
    if (xSemaphoreTake(s_lock, 0) != pdTRUE) {
        return; /* épp disarm fut */
    }
    write_outputs(atomic_load(&s_demo_armed) ? d : zero, false);
    xSemaphoreGive(s_lock);
}
#endif

void motor_get(float cmd[MOTOR_COUNT], float out[MOTOR_COUNT])
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(cmd, s_cmd, sizeof(s_cmd));
    memcpy(out, s_out, sizeof(s_out));
    xSemaphoreGive(s_lock);
}
