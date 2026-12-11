#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "mpu6500.h"

/*
 * Dőlésszög-becslés (roll/pitch) komplementer szűrővel.
 *
 * Koordináta-rendszer: az MPU-6500 saját tengelyei; vízszintes helyzetben acc = (0, 0, +1 g).
 *   roll  (x tengely körül): gyorsulásból atan2(ay, az),                 giroszkóp: gx
 *   pitch (y tengely körül): gyorsulásból atan2(-ax, sqrt(ay^2 + az^2)), giroszkóp: gy
 *
 * Szűrő: szog = ALPHA * (szog + omega * dt) + (1 - ALPHA) * szog_gyorsulasbol
 * Időállandó: tau = ALPHA * dt / (1 - ALPHA)  ->  500 Hz-en (dt = 2 ms) ALPHA = 0.98 esetén tau ~ 0.1 s.
 *
 * Korlátok: kis szögekre közelítés (a giroszkóp-rátákat nem transzformáljuk Euler-szögsebességgé),
 * roll ±180°-nál nincs átfordulás-kezelés. Gimbal lock: a gyorsulásmérős roll érzékenysége a valódi
 * oldaldőlésre ~1/cos(pitch) (mért: 30° -> 1,2x, 81° -> 6,1x; DEVLOG 12-13. lépés), ezért |pitch| > ~60°
 * felett a roll megbízhatatlan. Repülésben (|szög| < 45°) elfogadható; a vészleállítás 60°-nál kapcsol.
 */
#define ATT_ALPHA       0.98f
#define ATT_MAX_DT_US   20000  /* ennél nagyobb rés a minták között -> újraindítás gyorsulásból */

/* --- Giroszkóp nullpont-kalibráció --- */
#define GYRO_CAL_SAMPLES     1000   /* 2 s @ 500 Hz */
#define GYRO_CAL_MAX_STD_DPS 0.5f   /* ennél zajosabb tengely = mozgott a kalibráció alatt */
#define GYRO_CAL_RETRIES     3

typedef struct {
    uint32_t n;
    int64_t  sum[3];
    int64_t  sumsq[3];
} gyro_cal_acc_t;

typedef struct {
    float bias_dps[3];   /* levonandó nullpont-hiba */
    float std_dps[3];    /* zaj szórása a kalibráció alatt */
    bool  still;         /* minden tengely szórása GYRO_CAL_MAX_STD_DPS alatt volt */
} gyro_cal_t;

void gyro_cal_reset(gyro_cal_acc_t *acc);
void gyro_cal_add(gyro_cal_acc_t *acc, const mpu_raw_t *raw);
void gyro_cal_finish(const gyro_cal_acc_t *acc, gyro_cal_t *out);

/* --- Komplementer szűrő --- */
typedef struct {
    float   roll_deg;
    float   pitch_deg;
    float   roll_rate_dps;  /* bias-korrigált giroszkóp ráta (gx), a PID D-tagjához */
    float   pitch_rate_dps; /* bias-korrigált giroszkóp ráta (gy) */
    float   roll_acc_deg;   /* csak gyorsulásból (összehasonlításhoz) */
    float   pitch_acc_deg;
    int64_t last_t_us;
    bool    valid;
} attitude_t;

void attitude_reset(attitude_t *att);

/** Egy minta feldolgozása: nyers adat -> fizikai mértékegység, bias levonás, szűrő lépés. */
void attitude_update(attitude_t *att, const mpu_raw_t *raw, const gyro_cal_t *cal, int64_t t_us);
