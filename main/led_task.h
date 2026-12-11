#pragma once

#include "esp_err.h"

#define LED_PIN          2     /* DevKit kék LED (D2). Strapping láb, de boot után szabadon használható kimenet. */
#define LED_TASK_CORE    0
#define LED_TASK_PRIO    1     /* legalacsonyabb az IDLE (0) fölött */
#define LED_TASK_STACK   2560
#define LED_ERR_HOLD_S   3     /* ennyi ideig marad gyors villogás az utolsó hiba után */

/**
 * Heartbeat LED taszk:
 *  - lassú villogás (1 Hz)  = normál működés
 *  - gyors villogás (5 Hz)  = hiba az elmúlt LED_ERR_HOLD_S másodpercben
 *    (eldobott minta, SPI hiba, elveszett tick, |periódus eltérés| > IMU_FAULT_DEV_US = 100 us,
 *     vagy leállt az IMU taszk). A 2 us-os "late" számláló csak a statisztikában szerepel.
 */
esp_err_t led_task_start(void);
