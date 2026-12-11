#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "mpu_spi.h"
#include "mpu6500.h"
#include "imu_task.h"
#include "proc_task.h"
#include "led_task.h"
#include "telemetry.h"
#include "motor.h"
#include "log_task.h"
#include "demo.h"
#include "tilt_demo.h"
#include "sysmon.h"

static const char *TAG = "main";

/*
 * 256 minta = 512 ms puffer 500 Hz-en. Akkor méreteztük így, amikor a feldolgozó még a Core 0-n futott, és a
 * Wi-Fi indítása (PHY kalibráció, NVS) ~260 ms-ra kiszorította (64 elemnél 68 eldobott minta). A Core 1-en ez a
 * tartalék a giroszkóp-kalibráció naplózását és a ritka kiugrásokat nyeli el.
 */
#define IMU_QUEUE_LEN 256

void app_main(void)
{
    /* Legelső lépés: a motor kimenetek (ha vannak) azonnal 0-ra, ARMED KI. */
    ESP_ERROR_CHECK(motor_init());

    ESP_ERROR_CHECK(mpu_spi_init());
    ESP_ERROR_CHECK(mpu6500_init(NULL));

    QueueHandle_t q = xQueueCreate(IMU_QUEUE_LEN, sizeof(imu_sample_t));
    configASSERT(q);

    ESP_ERROR_CHECK(log_task_start()); /* a feldolgozó/szabályozó csak ezen át ír a soros portra */
    ESP_ERROR_CHECK(telem_init()); /* postaládák: a feldolgozó már az első mintától publikál */
    tilt_demo_init();  /* CONFIG_TILT_DEMO: DISARMED állapot + független őr (a feldolgozó előtt) */
    ESP_ERROR_CHECK(proc_task_start(q));
    ESP_ERROR_CHECK(imu_task_start(q));
    ESP_ERROR_CHECK(led_task_start());

    /* Utoljára: a Wi-Fi a telemetria taszkban indul (Core 0). Ha nem sikerül, az IMU fut tovább. */
    if (telem_start() != ESP_OK) {
        ESP_LOGE(TAG, "Telemetria taszk nem indult, folytatás nélküle");
    }
    /* CPU-statisztika: legalacsonyabb prioritás, ritkán (vagy csak kérésre) fut. */
    if (sysmon_start() != ESP_OK) {
        ESP_LOGE(TAG, "sysmon taszk nem indult, folytatás nélküle");
    }
    /* Bemutató mód (CONFIG_DEMO_MODE): stressz-taszk a Core 1-en, csak parancsra terhel. */
    if (demo_start() != ESP_OK) {
        ESP_LOGE(TAG, "demo taszk nem indult, folytatás nélküle");
    }
    /* Init után az SPI-t kizárólag az IMU taszk használja (szoftveres CS, nem szálbiztos). */
}
