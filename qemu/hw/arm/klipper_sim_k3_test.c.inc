/*
 * The K3's mainboard chip (klipper_sim_k3.c.inc) in the engine's stand-alone test: the made-up
 * dictionary as a GD32H737's, with port J; a made-up board that says when an axis is held.
 * Included by klipper_sim_test.c.inc.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

static struct {
    bool blocked;                       /* the axis is held by the frame */
    double amps;                        /* what the board was told last */
    int amps_pin, blocked_asks;
} TK;

static bool tk_blocked(void *o, int step_pin)
{
    TK.blocked_asks++;
    return step_pin == 144 && TK.blocked;
}

static void tk_amps(void *o, int step_pin, double amps)
{
    TK.amps_pin = step_pin;
    TK.amps = amps;
}

/* a chip of the made-up dictionary named an H737, with ports D and J (PB4 is 20, PD15 63, PJ0 144) */
static void tk_new(const char *mcu)
{
    static const uint8_t blob[100] = { 1, 2, 3 };
    KsHw hw = { NULL, t_send, t_wake_at, t_pin_out, t_pin_input, t_pin_in, t_adc, t_tmc, t_spi, t_gauge, t_leds, t_restart, t_say };
    char *d = t_dictionary(false), *e = malloc(strlen(d) + 512), *more;
    const char *at = strstr(d, "\"MCU\":\"made-up\""), *pins = strstr(d, "\"ADC_TEMPERATURE\":254");
    int added;

    hw.motor_blocked = tk_blocked;
    hw.motor_amps = tk_amps;
    sprintf(e, "%.*s\"MCU\":\"%s\"%.*s\"PD0\":[48,16],\"PJ0\":[144,16],%s", (int)(at - d), d, mcu,
            (int)(pins - (at + strlen("\"MCU\":\"made-up\""))), at + strlen("\"MCU\":\"made-up\""), pins);
    ksim_free(T.k);
    memset(&T, 0, sizeof(T));
    memset(&TK, 0, sizeof(TK));
    memset(T.pin, -1, sizeof(T.pin));
    more = ks_dict_augment(e, strlen(e), "mcu", &added);
    T.k = ksim_new(&hw, "mcu", more ? more : e, strlen(more ? more : e), blob, sizeof(blob), 16);
    CHECK(T.k != NULL);
    ksim_restart(T.k, 0);
    free(d);
    free(e);
    free(more);
}

static int tk_flag(uint64_t now)
{
    CMD(now, "endstop_query_state", L(1));
    return (int)t_last(KR_ENDSTOP_STATE)->v[3];
}

#define TK_MCLIB    "config_mclib oid=%c stepper=%u rs=%u ls=%u km=%u bandwidth=%u sample_resitor=%u operational_amplifier_gain=%u pwm_freq_hz=%u"

/* motor 0 (step PJ0, dir PJ1, enable PJ2, stall flag PJ3) as Klipper configures the K3's */
static void tk_configure(void)
{
    t_configure(10);
    CMD(110, "config_stepper", L(0), L(144), L(145), L(0), L(0));
    CMD(111, "config_endstop", L(1), L(147), L(0));
    CMD(112, "config_trsync", L(2));
    CMD(113, TK_MCLIB, L(3), L(0), L(1180), L(1500), L(169700), L(1000), L(50), L(7500), L(20000));
    CMD(114, "mclib_config_microstep", L(3), L(1), L(5));
    CMD(115, "mclib_set_current", L(3), L(2000), L(1400));
    CMD(116, "mclib_config_stalldetect", L(3), L(1700));
    CMD(117, "mclib_config_stallthrs_add", L(3), L(0));
    CMD(118, "mclib_set_resonance_damp", L(3), L(1), L(0), L(0), L(0));
    CMD(119, "mclib_identify_motor", L(3), L(0), L(0));
    CMD(120, "config_digital_out", L(4), L(146), L(1), L(1), L(0));
    CMD(121, "config_stepper", L(5), L(148), L(149), L(0), L(0));
    CMD(122, "config_eddy_xy", L(6), L(15));
    CMD(130, "finalize_config", L(1));
}

static void test_k3(void)
{
    TMsg *m;

    /* told by its dictionary: not a chip of another name */
    tk_new("made-up");
    CHECK(!ks_k3_chip(T.k)->k3);
    tk_new("gd32h737xg");
    CHECK(ks_k3_chip(T.k)->k3 && ks_k3_chip(T.k)->pj0 == 144);
    tk_configure();
    CHECK(!T.k->shutdown && TK.amps == 2.0 && TK.amps_pin == 144);
    CHECK(ks_mclib(ks_k3_chip(T.k)->m[0].mc)->mstep == 5 && ks_mclib(ks_k3_chip(T.k)->m[0].mc)->stallthrs == 1700);
    /* off, and still: no flag */
    CHECK(tk_flag(200) == 0);
    /* switched on (the enable pin low), stepping at 100 us a microstep: 62.5 mm/s on a 40 mm belt pulley */
    CMD(300, "update_digital_out", L(4), L(0));
    CMD(301, "set_next_step_dir", L(0), L(1));
    CMD(302, "reset_step_clock", L(0), L(1000));
    CMD(303, "queue_step", L(0), L(100), L(3000), L(0));
    /* 400 steps: 12 full-step boundaries (the first after 16 microsteps from 45 degrees) - not yet trusted */
    CHECK(tk_flag(1000 + 400 * 100 + 50) == 0 && ks_k3_chip(T.k)->m[0].steady == 13);
    /* 600 steps: trusted, and the measure (2 A x 0.1697 x 9.82 rad/s = 3.33, 10 ms filter) far above 1.7 */
    CHECK(tk_flag(1000 + 600 * 100 + 50) == 0 && ks_k3_chip(T.k)->m[0].steady == 19);
    CHECK(fabs(ks_k3_chip(T.k)->m[0].x - 3.33) < 0.05);
    /* the frame holds the axis from step 700 on: the measure falls, the flag comes after ln(3.33/1.7) x 10 ms = 6.7 ms */
    t_run(1000 + 699 * 100 + 50);
    TK.blocked = true;
    CHECK(tk_flag(1000 + 700 * 100 + 5000) == 0);
    CHECK(tk_flag(1000 + 700 * 100 + 7600) == 1);
    /* the board lets the rotor go again (it fell back): the measure rises, the flag goes */
    TK.blocked = false;
    CHECK(tk_flag(1000 + 700 * 100 + 20000) == 0);
    /* the steps stop: the rotor stands, the flag comes - and goes when the motor is held, 0.67 s on */
    t_run(1000 + 3000 * 100 + 10);
    CHECK(tk_flag(1000 + 3000 * 100 + 15000) == 1);
    CHECK(tk_flag(1000 + 3000 * 100 + 700000) == 0 && !ks_k3_chip(T.k)->m[0].run);
    /* slower than 187.5 us a microstep: never trusted */
    CMD(1000000, "reset_step_clock", L(0), L(1001000));
    CMD(1000001, "queue_step", L(0), L(200), L(2000), L(0));
    CHECK(tk_flag(1001000 + 1000 * 200) == 0 && ks_k3_chip(T.k)->m[0].steady == 0);
    /* switched off: nothing */
    CMD(1500000, "update_digital_out", L(4), L(1));
    CHECK(tk_flag(1500001) == 0);

    /* the steps made since clean_stepper_step_num, either way */
    CMD(1500100, "get_stepper_step_num", L(9), L(0), L(5));
    m = t_last(KR_STEPPER_STEP_NUM);
    CHECK(m && m->v[0] == 9 && m->v[1] == 3000 + 2000 && m->v[2] == 0);
    CMD(1500101, "clean_stepper_step_num", L(9));
    CMD(1500102, "get_stepper_step_num", L(9), L(0), L(5));
    CHECK(t_last(KR_STEPPER_STEP_NUM)->v[1] == 0);
    /* a pin's level, port J as written; past PJ15 0 */
    T.input[20] = 1;
    CMD(1500103, "query_gpio_input_status", L(9), L(20));
    CHECK(t_last(KR_GPIO_INPUT_STATUS)->v[0] == 9 && t_last(KR_GPIO_INPUT_STATUS)->v[1] == 1);
    CMD(1500104, "query_gpio_input_status", L(9), L(146));
    CHECK(t_last(KR_GPIO_INPUT_STATUS)->v[1] == 1);
    CMD(1500105, "query_gpio_input_status", L(9), L(200));
    CHECK(t_last(KR_GPIO_INPUT_STATUS)->v[1] == 0);

    /* IMU homing: armed (the wire PB4 high), the gate passed (low, event 1), stopped by the stall (high, event 2, an input) */
    CMD(2000000, "update_digital_out", L(4), L(0));
    CMD(2000001, "arm_imu_home_motion", L(7), L(0), L(50), L(10), L(0), L(0), L(20));
    m = t_last(KR_ACK_IMU_HOME);
    CHECK(m && m->v[0] == 7 && m->v[1] == 1 && m->v[2] == 1 && T.pin[20] == 1);
    CMD(2000010, "trsync_start", L(2), L(2001000), L(500000), L(4));
    CMD(2000011, "stepper_stop_on_trigger", L(0), L(2));
    CMD(2000012, "endstop_home", L(1), L(2001000), L(15), L(4), L(250), L(1), L(2), L(1));
    CMD(2000013, "set_next_step_dir", L(0), L(0));
    CMD(2000014, "reset_step_clock", L(0), L(2001000));
    CMD(2000015, "queue_step", L(0), L(100), L(5000), L(0));
    t_run(2001000 + 49 * 100 + 50);
    CHECK(T.pin[20] == 1 && !t_last(KR_REPORT_IMU_HOME));
    t_run(2001000 + 50 * 100 + 1);
    m = t_last(KR_REPORT_IMU_HOME);
    CHECK(m && m->v[1] == 1 && m->v[2] == 1 && m->v[3] == 0 && T.pin[20] == 0 && ks_k3_chip(T.k)->imu.state == 2);
    t_run(2001000 + 999 * 100 + 50);
    TK.blocked = true;
    t_run(2001000 + 1000 * 100 + 20000);
    m = t_last(KR_REPORT_IMU_HOME);
    CHECK(m && m->v[2] == 2 && T.pin[20] == 1 && ks_k3_chip(T.k)->imu.state == 0);
    CHECK(t_last(KR_TRSYNC_STATE)->v[1] == 0 && t_last(KR_TRSYNC_STATE)->v[2] == 1);
    /* disarmed after it ended: only the answer */
    CMD(2200000, "disarm_imu_home_motion", L(7));
    CHECK(t_last(KR_ACK_IMU_HOME)->v[1] == 1 && t_last(KR_ACK_IMU_HOME)->v[2] == 0 && !T.k->shutdown);
    /* armed and disarmed before the gate: the wire written high; another oid while armed stops the chip */
    CMD(2200001, "arm_imu_home_motion", L(7), L(1), L(1280), L(320), L(5), L(0), L(20));
    CHECK(t_last(KR_ACK_IMU_HOME)->v[1] == 2 && ks_k3_chip(T.k)->imu.stepper == 0);
    CMD(2200002, "disarm_imu_home_motion", L(7));
    CHECK(t_last(KR_ACK_IMU_HOME)->v[2] == 0 && T.pin[20] == 1 && !T.k->shutdown);
    CMD(2200003, "arm_imu_home_motion", L(7), L(1), L(1280), L(320), L(5), L(0), L(20));
    CMD(2200004, "disarm_imu_home_motion", L(8));
    CHECK(T.k->shutdown && !strcmp(T.k->error, "Invalid disarm_imu_home_motion oid"));

    /* the eddy sensor's capture input must be one of the firmware's; a threshold of the second kind has no model */
    tk_new("gd32h737xg");
    t_configure(4);
    CMD(110, "config_eddy_xy", L(0), L(16));
    CHECK(T.k->shutdown && !strcmp(T.k->error, "Not a valid Capture pin"));
    tk_new("gd32h737xg");
    t_configure(4);
    CMD(110, TK_MCLIB, L(3), L(0), L(1180), L(1500), L(169700), L(1000), L(50), L(7500), L(20000));
    CMD(111, "mclib_config_stallthrs_add", L(3), L(500));
    CHECK(T.k->shutdown && strstr(T.k->error, "mclib_config_stallthrs_add: no model"));
    tk_new("gd32h737xg");
    t_configure(4);
    CMD(110, TK_MCLIB, L(3), L(3), L(1180), L(1500), L(169700), L(1000), L(50), L(7500), L(20000));
    CHECK(T.k->shutdown && strstr(T.k->error, "config_mclib: no model"));
}
