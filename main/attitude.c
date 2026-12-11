#include "attitude.h"

#include <math.h>
#include <string.h>

/*
 * Csak float (f-es) függvények és konstansok: az ESP32 FPU-ja egyszeres pontosságú,
 * a double műveletek szoftveresen futnának (sokszoros idő).
 */
#define RAD2DEG 57.2957795f

void gyro_cal_reset(gyro_cal_acc_t *acc)
{
    memset(acc, 0, sizeof(*acc));
}

void gyro_cal_add(gyro_cal_acc_t *acc, const mpu_raw_t *raw)
{
    for (int i = 0; i < 3; i++) {
        int32_t g = raw->gyro[i];
        acc->sum[i] += g;
        acc->sumsq[i] += (int64_t)g * g;
    }
    acc->n++;
}

void gyro_cal_finish(const gyro_cal_acc_t *acc, gyro_cal_t *out)
{
    out->still = acc->n > 0;
    for (int i = 0; i < 3; i++) {
        /* átlag és szórás egészekből (int64), hogy 1000 mintánál se legyen float kerekítési gond */
        double mean = (double)acc->sum[i] / acc->n;
        double var = (double)acc->sumsq[i] / acc->n - mean * mean;
        out->bias_dps[i] = (float)(mean / MPU_GYRO_LSB_PER_DPS);
        out->std_dps[i] = (float)(sqrt(var > 0 ? var : 0) / MPU_GYRO_LSB_PER_DPS);
        if (out->std_dps[i] > GYRO_CAL_MAX_STD_DPS) {
            out->still = false;
        }
    }
}

void attitude_reset(attitude_t *att)
{
    memset(att, 0, sizeof(*att));
}

void attitude_update(attitude_t *att, const mpu_raw_t *raw, const gyro_cal_t *cal, int64_t t_us)
{
    const float ax = raw->acc[0] / MPU_ACCEL_LSB_PER_G;
    const float ay = raw->acc[1] / MPU_ACCEL_LSB_PER_G;
    const float az = raw->acc[2] / MPU_ACCEL_LSB_PER_G;
    const float gx = raw->gyro[0] / MPU_GYRO_LSB_PER_DPS - cal->bias_dps[0];
    const float gy = raw->gyro[1] / MPU_GYRO_LSB_PER_DPS - cal->bias_dps[1];

    att->roll_rate_dps = gx;
    att->pitch_rate_dps = gy;
    att->roll_acc_deg = atan2f(ay, az) * RAD2DEG;
    att->pitch_acc_deg = atan2f(-ax, sqrtf(ay * ay + az * az)) * RAD2DEG;

    int64_t dt_us = t_us - att->last_t_us;
    att->last_t_us = t_us;

    if (!att->valid || dt_us <= 0 || dt_us > ATT_MAX_DT_US) {
        /* első minta vagy túl nagy rés: a giroszkóp-integrálás nem megbízható, gyorsulásból indulunk */
        att->roll_deg = att->roll_acc_deg;
        att->pitch_deg = att->pitch_acc_deg;
        att->valid = true;
        return;
    }

    const float dt = dt_us * 1e-6f;
    att->roll_deg = ATT_ALPHA * (att->roll_deg + gx * dt) + (1.0f - ATT_ALPHA) * att->roll_acc_deg;
    att->pitch_deg = ATT_ALPHA * (att->pitch_deg + gy * dt) + (1.0f - ATT_ALPHA) * att->pitch_acc_deg;
}
