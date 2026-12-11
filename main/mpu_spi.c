#include "mpu_spi.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "mpu_spi";

static spi_device_handle_t s_dev[2]; /* [MPU_SPI_SLOW], [MPU_SPI_FAST] */

/*
 * Miért szoftveres CS?
 * Ha két spi device ugyanazt a CS GPIO-t kapja, a második spi_bus_add_device a GPIO mátrixban
 * a saját CS jelére köti át a lábat, és az első device CS-e többé nem jut ki a lábra.
 * Ezért mindkét device spics_io_num = -1, a CS-t mi húzzuk le/fel a tranzakció körül.
 */
static inline void cs_low(void)  { gpio_set_level(MPU_PIN_CS, 0); }
static inline void cs_high(void) { gpio_set_level(MPU_PIN_CS, 1); }

static esp_err_t add_device(int clock_hz, spi_device_handle_t *out)
{
    const spi_device_interface_config_t dev = {
        .mode = 3,               /* CPOL=1, CPHA=1 */
        .clock_speed_hz = clock_hz,
        .spics_io_num = -1,      /* szoftveres CS, lásd fent */
        .queue_size = 1,
    };
    return spi_bus_add_device(SPI3_HOST, &dev, out);
}

esp_err_t mpu_spi_init(void)
{
    /* CS láb: kimenet, alapból magas (inaktív) */
    const gpio_config_t cs = {
        .pin_bit_mask = 1ULL << MPU_PIN_CS,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&cs), TAG, "CS gpio_config");
    cs_high();

    const spi_bus_config_t bus = {
        .sclk_io_num = MPU_PIN_SCLK,
        .mosi_io_num = MPU_PIN_MOSI,
        .miso_io_num = MPU_PIN_MISO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 32,
    };
    /* Kis (2-15 bájtos) tranzakciók, DMA nem kell; így a pufferek is bárhol lehetnek. */
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_DISABLED), TAG, "spi_bus_initialize");
    ESP_RETURN_ON_ERROR(add_device(MPU_SPI_SLOW_HZ, &s_dev[MPU_SPI_SLOW]), TAG, "add slow");
    ESP_RETURN_ON_ERROR(add_device(MPU_SPI_FAST_HZ, &s_dev[MPU_SPI_FAST]), TAG, "add fast");

    /*
     * Dummy tranzakció CS=magas mellett: a perifériát mode 3-ra állítja, így az SCLK
     * nyugalmi szintje már magas lesz, mielőtt először lehúzzuk a CS-t (különben az első
     * valódi tranzakció elején egy hamis felfutó él jöhetne).
     */
    spi_transaction_t dummy = { .flags = SPI_TRANS_USE_TXDATA, .length = 8 };
    ESP_RETURN_ON_ERROR(spi_device_polling_transmit(s_dev[MPU_SPI_SLOW], &dummy), TAG, "dummy");

    ESP_LOGI(TAG, "SPI3 kész: SCLK=%d MOSI=%d MISO=%d CS=%d (szoftveres), slow=%d kHz, fast=%d kHz, mode 3",
             MPU_PIN_SCLK, MPU_PIN_MOSI, MPU_PIN_MISO, MPU_PIN_CS,
             MPU_SPI_SLOW_HZ / 1000, MPU_SPI_FAST_HZ / 1000);
    return ESP_OK;
}

static esp_err_t xfer(spi_device_handle_t dev, const uint8_t *tx, uint8_t *rx, size_t len)
{
    spi_transaction_t t = {
        .length = len * 8,
        .tx_buffer = tx,
        .rx_buffer = rx,
    };
    cs_low();
    esp_err_t err = spi_device_polling_transmit(dev, &t);
    cs_high();
    return err;
}

esp_err_t mpu_read_burst(mpu_spi_speed_t speed, uint8_t reg, uint8_t *buf, size_t len)
{
    if (len == 0 || len > MPU_SPI_MAX_BURST) {
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t tx[MPU_SPI_MAX_BURST + 1] = { reg | MPU_SPI_READ_BIT }; /* a többi 0 (dummy) */
    uint8_t rx[MPU_SPI_MAX_BURST + 1];

    esp_err_t err = xfer(s_dev[speed], tx, rx, len + 1);
    if (err == ESP_OK) {
        memcpy(buf, &rx[1], len); /* rx[0] a címbájt alatt jött, nem adat */
    }
    return err;
}

esp_err_t mpu_read_reg(uint8_t reg, uint8_t *value)
{
    return mpu_read_burst(MPU_SPI_SLOW, reg, value, 1);
}

esp_err_t mpu_write_reg(uint8_t reg, uint8_t value)
{
    const uint8_t tx[2] = { reg & ~MPU_SPI_READ_BIT, value };
    uint8_t rx[2];
    return xfer(s_dev[MPU_SPI_SLOW], tx, rx, 2);
}
