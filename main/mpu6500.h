#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "mpu_spi.h"

/* --- Regisztercímek (MPU-6500 register map) --- */
#define MPU_REG_SMPLRT_DIV    0x19
#define MPU_REG_CONFIG        0x1A
#define MPU_REG_GYRO_CONFIG   0x1B
#define MPU_REG_ACCEL_CONFIG  0x1C
#define MPU_REG_ACCEL_CONFIG2 0x1D
#define MPU_REG_ACCEL_XOUT_H  0x3B /* innen 14 bájt: acc(6) temp(2) gyro(6) */
#define MPU_REG_USER_CTRL     0x6A
#define MPU_REG_PWR_MGMT_1    0x6B
#define MPU_REG_WHO_AM_I      0x75

#define MPU_DATA_LEN 14

/* --- Méréshatárok és skálák --- */
#define MPU_ACCEL_LSB_PER_G   8192.0f /* ±4 g    (ACCEL_FS_SEL = 1) */
#define MPU_GYRO_LSB_PER_DPS  32.8f   /* ±1000 °/s (GYRO_FS_SEL = 2) */
#define MPU_TEMP_LSB_PER_C    333.87f
#define MPU_TEMP_OFFSET_C     21.0f

/** Egy nyers mérés (big-endian regiszterekből előjeles 16 bitre alakítva). */
typedef struct {
    int16_t acc[3];  /* x, y, z */
    int16_t temp;
    int16_t gyro[3]; /* x, y, z */
} mpu_raw_t;

/**
 * Reset, ébresztés, I2C tiltás, WHO_AM_I ellenőrzés, majd mérési beállítások:
 * 1 kHz belső mintavétel, DLPF ~41 Hz (gyro és acc), ±4 g, ±1000 °/s.
 * A WHO_AM_I értékét visszaadja (who_am_i lehet NULL).
 */
esp_err_t mpu6500_init(uint8_t *who_am_i);

/** 14 bájtos burst olvasás 0x3B-től a megadott SPI sebességgel. */
esp_err_t mpu6500_read_raw(mpu_spi_speed_t speed, mpu_raw_t *out);
