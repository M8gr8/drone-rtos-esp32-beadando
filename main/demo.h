#pragma once

#include <stdbool.h>
#include "esp_err.h"

/*
 * Bemutató mód (CONFIG_DEMO_MODE, alapból KI): CPU-terhelő "stressz" taszk a Core 1-en, parancsra.
 *   STRESS_LOW  : prio 10 (az IMU (20) és a feldolgozó (15) alatt), ~90% terhelés -> az IMU időzítése nem változik
 *   STRESS_HIGH : prio 21 (az IMU fölött), 1,5 ms-os blokkok véletlen fázissal -> az IMU késik, a LED gyorsan villog
 *   STRESS_OFF  : leállítás. Bármelyik mód DEMO_STRESS_MAX_S után magától leáll.
 * A vészleállítás közben is működik: a feldolgozó (prio 15) a blokkok között fut, egy blokk < 2 ms << 20 ms STALE.
 */

#define DEMO_STRESS_MAX_S    10
#define DEMO_STRESS_CORE     1
#define DEMO_PRIO_LOW        10
#define DEMO_PRIO_HIGH       21
#define DEMO_HIGH_BLOCK_US   1500

typedef enum { DEMO_OFF = 0, DEMO_LOW, DEMO_HIGH } demo_mode_t;

/** Stressz-taszk (és a soros parancsolvasó) indítása; CONFIG_DEMO_MODE=n esetén nem csinál semmit. */
esp_err_t demo_start(void);

/** Parancs feldolgozása ("STRESS_LOW", "STRESS_HIGH", "STRESS_OFF"). true, ha felismerte. Bármelyik taszkból hívható. */
bool demo_command(const char *cmd);

/** Aktuális mód neve ("OFF", "LOW", "HIGH"; ha a bemutató mód ki van kapcsolva: "-"). */
const char *demo_mode_name(void);

/** A mód hátralévő ideje másodpercben (0, ha OFF). */
int demo_remaining_s(void);
