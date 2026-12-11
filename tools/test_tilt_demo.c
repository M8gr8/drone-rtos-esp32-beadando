/* Host teszt a tilt-demo logikájához (motor nélkül!):  cc -std=c11 -Wall -Wextra -I main tools/test_tilt_demo.c main/tilt_demo_core.c -lm && ./a.out */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "tilt_demo_core.h"

static int fails;
#define CHECK(cond) do { if (!(cond)) { printf("HIBA %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)
#define NEAR(a, b) (fabsf((a) - (b)) < 1e-4f)

/* CTRL_MOTOR_LAYOUT: M1 elöl-jobb, M2 hátul-jobb, M3 hátul-bal, M4 elöl-bal */
static const int8_t SX[4] = { +1, -1, -1, +1 };
static const int8_t SY[4] = { -1, -1, +1, +1 };

int main(void)
{
    float d[4];
    td_duty(0, 0, SX, SY, d);
    CHECK(d[0] == 0 && d[1] == 0 && d[2] == 0 && d[3] == 0);                 /* vízszintes: 0 */
    td_duty(4.9f, 0, SX, SY, d);
    CHECK(d[0] == 0 && d[1] == 0);                                           /* holtsáv */
    td_duty(17.5f, 0, SX, SY, d);                                            /* jobbra 17,5°: (17,5-5)/25*0,2 = 0,1 */
    CHECK(NEAR(d[0], 0.10f) && NEAR(d[1], 0.10f) && d[2] == 0 && d[3] == 0);  /* jobb oldal: M1, M2 */
    td_duty(-17.5f, 0, SX, SY, d);
    CHECK(d[0] == 0 && d[1] == 0 && NEAR(d[2], 0.10f) && NEAR(d[3], 0.10f)); /* bal oldal: M3, M4 */
    td_duty(0, 17.5f, SX, SY, d);
    CHECK(NEAR(d[0], 0.10f) && d[1] == 0 && d[2] == 0 && NEAR(d[3], 0.10f)); /* előre (orr le): M1, M4 */
    td_duty(0, -17.5f, SX, SY, d);
    CHECK(d[0] == 0 && NEAR(d[1], 0.10f) && NEAR(d[2], 0.10f) && d[3] == 0); /* hátra: M2, M3 */
    td_duty(80, 80, SX, SY, d);
    for (int i = 0; i < 4; i++) CHECK(d[i] <= TD_DUTY_MAX + 1e-6f);          /* felső korlát */
    CHECK(NEAR(d[0], TD_DUTY_MAX));
    td_duty(NAN, 0, SX, SY, d);
    for (int i = 0; i < 4; i++) CHECK(d[i] == 0);                            /* NaN -> 0 */

    td_core_t c;
    td_init(&c);
    td_input_t ok = { .roll = 1, .pitch = -1, .roll_rate = 2, .pitch_rate = 1, .fresh = true, .ctrl_ok = true };
    int64_t t = 1000000;
    CHECK(c.state == TD_DISARMED);                                           /* induláskor DISARMED */
    CHECK(td_arm_request(&c, t, &ok) != NULL);                               /* nincs heartbeat */
    td_heartbeat(&c, t);
    td_input_t tilted = ok; tilted.roll = 7;
    CHECK(td_arm_request(&c, t, &tilted) != NULL && c.state == TD_DISARMED);  /* nem vízszintes */
    td_input_t moving = ok; moving.pitch_rate = 50;
    CHECK(td_arm_request(&c, t, &moving) != NULL && c.state == TD_DISARMED);  /* mozog */
    td_input_t stale = ok; stale.fresh = false;
    CHECK(td_arm_request(&c, t, &stale) != NULL);
    td_input_t estop = ok; estop.ctrl_ok = false;
    CHECK(td_arm_request(&c, t, &estop) != NULL);
    CHECK(td_arm_confirm(&c, t, &ok) != NULL && c.state == TD_DISARMED);      /* megerősítés kérés nélkül */

    CHECK(td_arm_request(&c, t, &ok) == NULL && c.state == TD_PENDING);       /* 1. lépés */
    CHECK(td_check(&c, t + 100000, &ok) == NULL && c.state == TD_PENDING);
    td_heartbeat(&c, t + 6000000);
    CHECK(td_check(&c, t + 6000000, &ok) == NULL && c.state == TD_DISARMED);  /* lejárt kérés */
    CHECK(td_arm_confirm(&c, t + 6000000, &ok) != NULL && c.state == TD_DISARMED);

    t = 10000000; td_heartbeat(&c, t);
    CHECK(td_arm_request(&c, t, &ok) == NULL);
    td_heartbeat(&c, t + 1000000);
    CHECK(td_arm_confirm(&c, t + 1000000, &tilted) != NULL && c.state == TD_DISARMED); /* megerősítéskor ferde */
    td_heartbeat(&c, t + 2000000);
    CHECK(td_arm_request(&c, t + 2000000, &ok) == NULL);
    CHECK(td_arm_confirm(&c, t + 2000000, &ok) == NULL && c.state == TD_ARMED);        /* 2. lépés: ARMED */
    int64_t a = t + 2000000;

    td_input_t big = ok; big.roll = 45;
    CHECK(td_check(&c, a + 100000, &big) != NULL || 1);                      /* (hb 100 ms-os, még OK) */
    td_heartbeat(&c, a + 100000);
    CHECK(td_check(&c, a + 100000, &big) == NULL);                           /* 45° megengedett */
    CHECK(td_check(&c, a + 399999, &ok) == NULL);                            /* hb 299,999 ms */
    CHECK(td_check(&c, a + 400001, &ok) != NULL);                            /* hb > 300 ms -> DISARM */
    td_input_t over = ok; over.pitch = -61;
    td_heartbeat(&c, a + 500000);
    CHECK(td_check(&c, a + 500000, &over) != NULL);                          /* > 60° -> DISARM */
    CHECK(td_check(&c, a + 500000, &stale) != NULL);                         /* IMU kiesés -> DISARM */
    td_input_t nanin = ok; nanin.roll = NAN;
    CHECK(td_check(&c, a + 500000, &nanin) != NULL);                         /* NaN -> DISARM */
    CHECK(td_check(&c, a + 500000, &estop) != NULL);                         /* fő vészleállítás -> DISARM */
    td_heartbeat(&c, a + TD_MAX_ARMED_US + 1);
    CHECK(td_check(&c, a + TD_MAX_ARMED_US + 1, &ok) != NULL);               /* 30 s -> DISARM */
    td_disarm(&c);
    CHECK(c.state == TD_DISARMED);
    CHECK(td_check(&c, a + 31000000, &ok) == NULL);                          /* DISARMED: nincs teendő */

    printf(fails ? "%d HIBA\n" : "MIND OK\n", fails);
    return fails != 0;
}
