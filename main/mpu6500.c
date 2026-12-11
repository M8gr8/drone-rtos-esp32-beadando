#include "mpu6500.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "mpu6500";

esp_err_t mpu6500_init(uint8_t *who_am_i)
{
    /* Teljes reset (H_RESET), utána az eszköznek ~100 ms kell. */
    ESP_RETURN_ON_ERROR(mpu_write_reg(MPU_REG_PWR_MGMT_1, 0x80), TAG, "reset");
    vTaskDelay(pdMS_TO_TICKS(100));

    /* I2C interfész tiltása, hogy a chip biztosan SPI módban maradjon. */
    ESP_RETURN_ON_ERROR(mpu_write_reg(MPU_REG_USER_CTRL, 0x10), TAG, "I2C_IF_DIS");

    uint8_t who = 0;
    ESP_RETURN_ON_ERROR(mpu_read_reg(MPU_REG_WHO_AM_I, &who), TAG, "WHO_AM_I");
    if (who_am_i) {
        *who_am_i = who;
    }
    if (who != 0x70 && who != 0x71 && who != 0x73) {
        ESP_LOGE(TAG, "Váratlan WHO_AM_I: 0x%02X", who);
        return ESP_ERR_NOT_FOUND;
    }

    /*
     * Ébresztés: reset után SLEEP=1, ilyenkor az adatregiszterek 0-k.
     * CLKSEL=1: PLL a giroszkóp oszcillátorról, ha elérhető (pontosabb, mint a belső 20 MHz RC).
     */
    ESP_RETURN_ON_ERROR(mpu_write_reg(MPU_REG_PWR_MGMT_1, 0x01), TAG, "wake");
    vTaskDelay(pdMS_TO_TICKS(10));

    /* DLPF_CFG=3: gyro BW 41 Hz, belső mintavétel 1 kHz; SMPLRT_DIV=0 -> 1 kHz adatfrissítés. */
    ESP_RETURN_ON_ERROR(mpu_write_reg(MPU_REG_CONFIG, 0x03), TAG, "CONFIG");
    ESP_RETURN_ON_ERROR(mpu_write_reg(MPU_REG_SMPLRT_DIV, 0x00), TAG, "SMPLRT_DIV");
    ESP_RETURN_ON_ERROR(mpu_write_reg(MPU_REG_GYRO_CONFIG, 2 << 3), TAG, "GYRO_CONFIG");   /* ±1000 °/s */
    ESP_RETURN_ON_ERROR(mpu_write_reg(MPU_REG_ACCEL_CONFIG, 1 << 3), TAG, "ACCEL_CONFIG"); /* ±4 g */
    ESP_RETURN_ON_ERROR(mpu_write_reg(MPU_REG_ACCEL_CONFIG2, 0x03), TAG, "ACCEL_CONFIG2"); /* acc BW 41 Hz */
    vTaskDelay(pdMS_TO_TICKS(50)); /* szűrők beállása */

    ESP_LOGI(TAG, "Kész: WHO_AM_I=0x%02X, 1 kHz, DLPF 41 Hz, ±4 g, ±1000 dps", who);
    return ESP_OK;
}

static inline int16_t be16(const uint8_t *p)
{
    return (int16_t)((p[0] << 8) | p[1]);
}

esp_err_t mpu6500_read_raw(mpu_spi_speed_t speed, mpu_raw_t *out)
{
    uint8_t b[MPU_DATA_LEN];
    esp_err_t err = mpu_read_burst(speed, MPU_REG_ACCEL_XOUT_H, b, sizeof(b));
    if (err != ESP_OK) {
        return err;
    }
    out->acc[0]  = be16(&b[0]);
    out->acc[1]  = be16(&b[2]);
    out->acc[2]  = be16(&b[4]);
    out->temp    = be16(&b[6]);
    out->gyro[0] = be16(&b[8]);
    out->gyro[1] = be16(&b[10]);
    out->gyro[2] = be16(&b[12]);
    return ESP_OK;
}
