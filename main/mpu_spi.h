#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/* --- Lábkiosztás (VSPI / SPI3_HOST natív IO_MUX lábai) --- */
#define MPU_PIN_SCLK 18
#define MPU_PIN_MOSI 23
#define MPU_PIN_MISO 19
#define MPU_PIN_CS   5

/*
 * Két device handle ugyanarra a chipre:
 *  - SLOW: 1 MHz – az MPU a konfigurációs regisztereket max. 1 MHz-cel kezeli.
 *  - FAST: 10 MHz – a szenzor-adat és interrupt regiszterek max. 20 MHz-cel olvashatók.
 */
#define MPU_SPI_SLOW_HZ (1 * 1000 * 1000)
#define MPU_SPI_FAST_HZ (10 * 1000 * 1000)

#define MPU_SPI_READ_BIT  0x80 /* olvasásnál a címbájt MSB-je 1 */
#define MPU_SPI_MAX_BURST 16   /* max. olvasható bájtok száma egy burstben */

typedef enum {
    MPU_SPI_SLOW = 0,
    MPU_SPI_FAST = 1,
} mpu_spi_speed_t;

/** SPI busz + két device (slow/fast) inicializálása, CS lábbal együtt. */
esp_err_t mpu_spi_init(void);

/** Egy regiszter olvasása (mindig SLOW). */
esp_err_t mpu_read_reg(uint8_t reg, uint8_t *value);

/** Egy regiszter írása (mindig SLOW). */
esp_err_t mpu_write_reg(uint8_t reg, uint8_t value);

/**
 * Burst olvasás: reg, reg+1, ... reg+len-1 (az MPU automatikusan lépteti a címet).
 * len <= MPU_SPI_MAX_BURST.
 *
 * NEM szálbiztos: a CS-t szoftveresen kezeljük, így egyszerre csak egy taszk
 * használhatja (init után kizárólag az IMU taszk).
 */
esp_err_t mpu_read_burst(mpu_spi_speed_t speed, uint8_t reg, uint8_t *buf, size_t len);
