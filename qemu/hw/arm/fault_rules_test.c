/*
 * The faults' arithmetic (fault_rules.h), apart from the emulator:
 *     cc -o t fault_rules_test.c -lm && ./t
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "fault_rules.h"

static int checks, failed;
#define CHECK(ok, ...) do { checks++; if (!(ok)) { failed++; printf("FAILED "); } else { printf("ok     "); } printf(__VA_ARGS__); printf("\n"); } while (0)

#define MS 1000000LL
#define S  1000000000LL

int main(void)
{
    FaultRule r;
    char why[200] = "";
    int64_t t;
    int i, on, flips;

    /* the words */
    CHECK(fault_parse("kind=thermistor_short,part=0", &r, 5 * S, why, sizeof(why)) && r.kind == FK_THERM_SHORT && r.part == 0 &&
          r.from == 5 * S && r.until == 0, "short now, until cleared");
    CHECK(fault_parse("kind=heater_weak,part=1,a=0.4,delay_ms=30000,for_ms=10000,id=3", &r, 5 * S, why, sizeof(why)) &&
          r.from == 35 * S && r.until == 45 * S && r.id == 3 && r.a == 0.4, "weak in 30 s for 10 s");
    CHECK(!fault_parse("kind=heater_weak,part=1,a=1.5", &r, 0, why, sizeof(why)) && strstr(why, "share"), "weak above 1 refused: %s", why);
    CHECK(!fault_parse("kind=melted,part=0", &r, 0, why, sizeof(why)) && strstr(why, "not a kind"), "unknown kind refused: %s", why);
    CHECK(!fault_parse("kind=thermistor_open", &r, 0, why, sizeof(why)), "a part is needed: %s", why);
    CHECK(!fault_parse("kind=thermistor_open,part=0,colour=red", &r, 0, why, sizeof(why)) && strstr(why, "colour"), "unknown key refused: %s", why);
    CHECK(!fault_parse("kind=motor_skip,part=0", &r, 0, why, sizeof(why)), "skip needs its mm: %s", why);
    CHECK(!fault_parse("kind=thermistor_open,part=0,on_ms=50", &r, 0, why, sizeof(why)) || r.every_ms == 0, "on_ms alone: all the time");
    CHECK(!fault_parse("kind=thermistor_open,part=0,every_ms=500", &r, 0, why, sizeof(why)), "every_ms needs on_ms: %s", why);

    /* in force: from, until */
    fault_parse("kind=thermistor_open,part=0,delay_ms=1000,for_ms=2000", &r, 0, why, sizeof(why));
    CHECK(!fault_on(&r, 999 * MS) && fault_on(&r, 1000 * MS) && fault_on(&r, 2999 * MS) && !fault_on(&r, 3000 * MS),
          "on from 1 s to 3 s, exactly");

    /* comes and goes: on 200 ms of every 1000, at seeded places, the same each time */
    fault_parse("kind=thermistor_open,part=0,on_ms=200,every_ms=1000,seed=7", &r, 0, why, sizeof(why));
    on = flips = 0;
    for (t = 0; t < 100 * S; t += MS) {
        bool now = fault_on(&r, t), before = t ? fault_on(&r, t - MS) : false;

        on += now;
        flips += now != before;
    }
    CHECK(on == 100 * 200, "on 200 ms of each second (%d ms in 100 s)", on);
    CHECK(flips >= 190 && flips <= 200, "a burst a period (%d edges in 100 periods)", flips);
    {
        FaultRule r2;
        bool same = true, differ = false;

        fault_parse("kind=thermistor_open,part=0,on_ms=200,every_ms=1000,seed=7", &r2, 0, why, sizeof(why));
        for (t = 0; t < 20 * S; t += 3 * MS) {
            same = same && fault_on(&r, t) == fault_on(&r2, t);
        }
        fault_parse("kind=thermistor_open,part=0,on_ms=200,every_ms=1000,seed=8", &r2, 0, why, sizeof(why));
        for (t = 0; t < 20 * S; t += 3 * MS) {
            differ = differ || fault_on(&r, t) != fault_on(&r2, t);
        }
        CHECK(same && differ, "the same seed repeats; another seed gives other places");
    }

    /* armed for a height: fires when the nozzle first rises past it, not when it starts above */
    fault_parse("kind=motor_skip,part=0,a=2,z=2.4,for_ms=5000", &r, 0, why, sizeof(why));
    CHECK(fault_armed(&r) && !fault_on(&r, 10 * S), "armed: not on");
    CHECK(!fault_z_passed(&r, 20, 1 * S), "starts above: nothing");
    CHECK(!fault_z_passed(&r, 0.2, 2 * S) && !fault_z_passed(&r, 2.2, 3 * S), "below: nothing");
    CHECK(fault_z_passed(&r, 2.4, 4 * S) && r.fired_at == 4 * S && fault_on(&r, 4 * S) && r.until == 9 * S, "rises past 2.4: on, for 5 s");
    CHECK(!fault_z_passed(&r, 0.2, 5 * S) && !fault_z_passed(&r, 2.6, 6 * S) && r.fired_at == 4 * S, "fires once");

    /* the readings */
    fault_parse("kind=thermistor_open,part=0", &r, 0, why, sizeof(why));
    CHECK(fault_reading(&r, 1234) == FAULT_ADC_FULL, "open: full scale");
    fault_parse("kind=thermistor_short,part=0", &r, 0, why, sizeof(why));
    CHECK(fault_reading(&r, 1234) == 0, "short: 0");
    fault_parse("kind=thermistor_stuck,part=0", &r, 0, why, sizeof(why));
    CHECK(fault_reading(&r, 1234) == 1234 && fault_reading(&r, 600) == 1234, "stuck: holds the first reading");

    /* off the block: lags the block, stays cooler */
    {
        double sensor = 25, block = 25;

        for (i = 0; i < 600; i++) {             /* the block heats to 250 over 60 s, readings every 100 ms */
            block = fmin(250, block + 225.0 / 600 * 1);
            sensor = fault_sensor_temp(sensor, block, 25, 0.6, 30, 0.1);
        }
        CHECK(sensor < 25 + 0.6 * 225 && sensor > 60, "off the block: %.1f C behind a block at %.0f", sensor, block);
        for (i = 0; i < 6000; i++) {
            sensor = fault_sensor_temp(sensor, block, 25, 0.6, 30, 0.1);
        }
        CHECK(fabs(sensor - (25 + 0.6 * 225)) < 0.5, "... settles at the share of the rise: %.1f C", sensor);
    }

    /* heaters */
    CHECK(fault_heater_share(FK_HEATER_DEAD, 0, true) == 0 && fault_heater_share(FK_HEATER_WEAK, 0.4, true) == 0.4 &&
          fault_heater_share(FK_HEATER_WEAK, 0.4, false) == 0 && fault_heater_share(FK_HEATER_STUCK_ON, 0, false) == 1 &&
          fault_heater_share(FK_NONE, 0, true) == 1, "heater shares: dead 0, weak a, stuck on 1 with the pin off");

    /* the belt slips above its acceleration only */
    {
        FaultSlip f = { 0 };
        double spm = 80, v = 0, x = 0, acc = 20000;
        int64_t lost = 0, steps = 0, ns = 0;

        fault_parse("kind=motor_slip,part=0,a=0.05,b=8000", &r, 0, why, sizeof(why));
        /* constant 200 mm/s: no acceleration, nothing lost */
        for (i = 0; i < 20000; i++) {
            ns += (int64_t)(1e9 / (200 * spm));
            lost += fault_slip_step(&f, &r, ns, true, spm);
        }
        CHECK(lost == 0, "at a steady speed nothing slips");
        /* speeding up at 20000 mm/s^2 for 300 mm */
        memset(&f, 0, sizeof(f));
        v = 5;
        for (steps = 0; x < 300; steps++) {
            double dt = 1 / (v * spm);

            x += 1 / spm;
            v = sqrt(v * v + 2 * acc / spm);
            ns += (int64_t)(dt * 1e9);
            lost += fault_slip_step(&f, &r, ns, true, spm);
        }
        CHECK(lost > 0 && lost % (int64_t)(FAULT_TOOTH_MM * spm) == 0 && fabs(lost - 0.05 * steps) <= FAULT_TOOTH_MM * spm,
              "at 20000 mm/s^2 about 5 %% lost in whole teeth (%lld of %lld)", (long long)lost, (long long)steps);
    }

    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
