/*
 * Creality's commands of the Hi's generation (klipper_sim_zalign.c.inc, klipper_sim_apax.c.inc
 * and the CS1237 read at its pins in klipper_sim_prtouch3.c.inc)
 * in the engine's stand-alone test: the made-up dictionary's chip (1 MHz) with a made-up Z of two
 * motors and a switch each, and a made-up CS1237.  Included by klipper_sim_test.c.inc.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

enum { TZ_STEP0 = 20, TZ_DIR0 = 21, TZ_SW0 = 22, TZ_STEP1 = 23, TZ_DIR1 = 24, TZ_SW1 = 25, TZ_CLK = 29, TZ_SDO = 30, TZ_SWAP = 15 };

static struct {
    /* the Z: a step is an edge on a motor's step pin, towards its switch while its direction pin is high */
    int pos[2], at[2], steps[2];
    /* the CS1237: a conversion every 781 ticks once the last was read, the data line as the converter drives it */
    bool ready;
    int line, from_chip, bit, command, shift, config, n;
    int32_t value, base, slope;         /* a conversion reads base + slope * (n - from), from `from` on */
    int from;
    uint64_t next;
} TZ;

static void tz_convert(void)
{
    if (!TZ.ready && T.k && T.k->now >= TZ.next) {
        TZ.ready = true;
        TZ.line = 0;
        TZ.bit = 0;
        TZ.value = TZ.base + (TZ.n >= TZ.from ? TZ.slope * (TZ.n - TZ.from + 1) : 0) + (TZ.n & 1) * 40;
        TZ.n++;
    }
}

static void tz_pin_out(void *o, int pin, int level)
{
    bool edge = T.pin[pin] >= 0 && T.pin[pin] != level;
    int m = pin == TZ_STEP0 ? 0 : pin == TZ_STEP1 ? 1 : -1;

    t_pin_out(o, pin, level);
    if (m >= 0 && edge) {
        TZ.pos[m] += T.pin[m ? TZ_DIR1 : TZ_DIR0] > 0 ? 1 : -1;
        TZ.steps[m]++;
    }
    if (pin == TZ_SDO) {
        TZ.from_chip = level;
    }
    if (pin != TZ_CLK || !edge) {
        return;
    }
    tz_convert();
    if (!level) {
        if (TZ.bit >= 30 && TZ.bit <= 36) {
            TZ.command = TZ.command << 1 | (TZ.from_chip > 0);
        } else if (TZ.bit >= 38 && TZ.bit <= 45 && TZ.command == 0x65) {
            TZ.shift = TZ.shift << 1 | (TZ.from_chip > 0);
        }
        return;
    }
    TZ.bit++;
    if (TZ.bit <= 24) {
        TZ.line = (uint32_t)TZ.value >> (24 - TZ.bit) & 1;
    } else if (TZ.bit <= 27) {
        TZ.line = 1;
        if (TZ.bit == 27) {
            TZ.ready = false;
            TZ.command = TZ.shift = 0;
            TZ.next = T.k->now + 781;
        }
    } else if (TZ.bit >= 38 && TZ.bit <= 45 && TZ.command == 0x56) {
        TZ.line = TZ.config >> (45 - TZ.bit) & 1;
    } else if (TZ.bit >= 46) {
        if (TZ.command == 0x65) {
            TZ.config = TZ.shift & 0xff;
        }
        TZ.line = 1;
        TZ.bit = 0;
    }
}

static int tz_pin_in(void *o, int pin)
{
    if (pin == TZ_SW0 || pin == TZ_SW1) {
        return TZ.pos[pin == TZ_SW1] >= TZ.at[pin == TZ_SW1];
    }
    if (pin == TZ_SDO) {
        tz_convert();
        return TZ.line;
    }
    return t_pin_in(o, pin);
}

/* a chip of the made-up dictionary; hi: without the CFS-C line's tunes, which makes it the Hi's generation of the probe code */
static void tz_new(bool hi)
{
    static const uint8_t blob[100] = { 1, 2, 3 };
    KsHw hw = { NULL, t_send, t_wake_at, tz_pin_out, t_pin_input, tz_pin_in, t_adc, t_tmc, t_spi, t_gauge, t_leds, t_restart, t_say };
    char *d = t_dictionary(false), *more, *cut = hi ? strstr(d, "\"control_step_freq ") : NULL;
    int added;

    if (cut) {
        memmove(cut, strchr(cut, ',') + 1, strlen(strchr(cut, ',') + 1) + 1);
    }
    ksim_free(T.k);
    memset(&T, 0, sizeof(T));
    memset(T.pin, -1, sizeof(T.pin));
    memset(&TZ, 0, sizeof(TZ));
    TZ.line = 1;
    more = ks_dict_augment(d, strlen(d), "mcu", &added);
    T.k = ksim_new(&hw, "mcu", more ? more : d, strlen(more ? more : d), blob, sizeof(blob), 16);
    CHECK(T.k != NULL);
    ksim_restart(T.k, 0);
    free(d);
    free(more);
}

#define TZ_ADD      "oid=%c z_indx=%c zs_pin=%c zd_pin=%c zd_up=%c zes_pin=%c zes_untrig=%c"
#define TZ_QUERY    "oid=%c enable=%c quickSpeed=%u slowSpeed=%u risingDist=%u filterCnt=%c"

/* Creality's packed lists (ks_pack_out()) back into numbers; how many */
static int tz_unpack(const uint8_t *b, int len, int32_t *out)
{
    int n = len ? b[0] : 0, h = (n + 3) / 4, at = 1 + h, i, j;
    uint32_t last = 0;

    for (i = 0; i < n; i++) {
        int size = (b[h - (i >> 2)] >> ((i & 3) * 2) & 3) + 1;
        uint32_t d = 0;

        for (j = 0; j < size; j++) {
            d |= (uint32_t)b[at + j] << (8 * j);
        }
        if (size < 4 && d >> (8 * size - 1) & 1) {
            d |= 0xffffffffu << (8 * size);
        }
        at += size;
        last += d;
        out[i] = (int32_t)last;
    }
    return n;
}

static void test_zalign(void)
{
    TMsg *m;
    int n, i;

    /* ---- the Hi's form: two motors 40 steps apart, towards at 100 ticks a step, measuring at 400, a rise of 500 ---- */
    tz_new(true);
    TZ.at[0] = 1000;
    TZ.at[1] = 1040;
    t_configure(8);
    CMD(110, "config_z_align", L(1));
    CMD(111, "config_z_align_add " TZ_ADD, L(1), L(0), L(TZ_STEP0), L(TZ_DIR0), L(0), L(TZ_SW0), L(0));
    CMD(112, "config_z_align_add " TZ_ADD, L(1), L(1), L(TZ_STEP1), L(TZ_DIR1), L(0), L(TZ_SW1), L(0));
    CMD(113, "config_z_align_up", L(2));
    CMD(114, "config_z_align_up_add " TZ_ADD, L(2), L(0), L(TZ_STEP0), L(TZ_DIR0), L(0), L(TZ_SW0), L(0));
    CMD(115, "config_z_align_up_add " TZ_ADD, L(2), L(1), L(TZ_STEP1), L(TZ_DIR1), L(0), L(TZ_SW1), L(0));
    CMD(116, "config_digital_out", L(3), L(9), L(1), L(0), L(0));
    CMD(120, "finalize_config", L(1));
    CHECK(!T.k->shutdown && T.pin[TZ_STEP0] == 0 && T.pin[TZ_DIR0] == 0);
    /* what the chip drives a pin to: the output set high at its configuration, a pin never driven */
    CMD(130, "query_gpio_status", L(7), L(9));
    m = t_last(KR_GPIO_STATUS);
    CHECK(m && m->v[0] == 7 && m->v[1] == 1);
    CMD(131, "query_gpio_status", L(7), L(8));
    CHECK(t_last(KR_GPIO_STATUS)->v[1] == 0);
    /* z_align_up: 300 steps towards the switches, then flag 1; the direction pins as they were */
    CMD(1000, "query_z_align_up " TZ_QUERY, L(2), L(1), L(100), L(400), L(300), L(3));
    CHECK(t_count(KR_ZA_STATUS) == 1 && t_last(KR_ZA_STATUS)->v[0] == 2 && t_last(KR_ZA_STATUS)->v[1] == 0);
    t_run(1000 + 300 * 100 + 50);
    /* (the first motor's 300th step ends it: the second has made 299) */
    CHECK(TZ.pos[0] == 300 && TZ.pos[1] == 299 && t_count(KR_ZA_STATUS) == 2 && t_last(KR_ZA_STATUS)->v[1] == 1);
    CHECK(T.pin[TZ_DIR0] == 0 && T.pin[TZ_DIR1] == 0);
    t_run(200000);
    CHECK(TZ.pos[0] == 300 && t_count(KR_ZA_STATUS) == 2);
    /* ... and it stops at a switch: 700 steps to the first */
    CMD(210000, "query_z_align_up " TZ_QUERY, L(2), L(1), L(100), L(400), L(5000), L(3));
    t_run(400000);
    CHECK(TZ.pos[0] == 1000 && TZ.pos[1] == 998 && t_last(KR_ZA_STATUS)->v[1] == 1);
    TZ.pos[0] = TZ.pos[1] = 300;
    TZ.steps[0] = TZ.steps[1] = 0;
    /* z_align: each motor to its own switch, then three measurements; said at once, every half second, and at the end */
    n = t_count(KR_ZA_STATUS);
    CMD(1000000, "query_z_align " TZ_QUERY, L(1), L(1), L(100), L(400), L(500), L(3));
    CHECK(t_count(KR_ZA_STATUS) == n + 1 && t_last(KR_ZA_STATUS)->v[0] == 1 && t_last(KR_ZA_STATUS)->v[1] == 0);
    t_run(1000000 + 74200);
    CHECK(TZ.pos[0] == 1000 && TZ.pos[1] == 1040);      /* the quick approach is over: 740 steps of 100 ticks */
    t_run(1000000 + 74200 + 100000);
    CHECK(TZ.pos[0] < 1000 && TZ.pos[1] < 1040 && TZ.pos[1] - TZ.pos[0] == 40);     /* rising, both alike */
    t_run(4000000);
    m = t_last(KR_ZA_STATUS);
    /*
     * the second motor is found one step "early": a rise ends with the first motor's last step, before the second has
     * made its own, so the second comes back one step less.  (The emulated Hi's recorded run ended with -1 too.)
     */
    CHECK(m->v[1] == 1 && m->v[2] == -1);
    CHECK(TZ.pos[0] == 1000 && TZ.pos[1] == 1040);
    /* the approach, then five times away and back: 500 steps each way (the second motor: 499) */
    CHECK(TZ.steps[0] == 700 + 5 * 1000 && TZ.steps[1] == 740 + 5 * 998);
    /* 0.075 s quick, 5 x (0.2 + 0.2) s, a moment for the switches' filter: four half seconds' words and the last */
    CHECK(t_count(KR_ZA_STATUS) == n + 1 + 4 + 1);
    CHECK(T.pin[TZ_DIR0] == 0 && T.pin[TZ_DIR1] == 0 && !T.k->shutdown);
    /* at a switch already: away first */
    TZ.steps[0] = TZ.steps[1] = 0;
    CMD(5000000, "query_z_align " TZ_QUERY, L(1), L(1), L(100), L(400), L(500), L(3));
    t_run(5000000 + 100000);
    CHECK(TZ.pos[0] < 1000 && TZ.pos[1] < 1040);
    t_run(9000000);
    CHECK(t_last(KR_ZA_STATUS)->v[1] == 1 && TZ.pos[0] == 1000 && TZ.pos[1] == 1040);
    /* enable 0 ends a run where it is; a speed of 0 is not taken */
    CMD(9100000, "query_z_align " TZ_QUERY, L(1), L(1), L(100), L(400), L(500), L(3));
    t_run(9150000);
    i = TZ.steps[0];
    CMD(9150001, "query_z_align " TZ_QUERY, L(1), L(0), L(100), L(400), L(500), L(3));
    t_run(9900000);
    CHECK(TZ.steps[0] == i);
    CMD(9900001, "query_z_align " TZ_QUERY, L(1), L(1), L(0), L(400), L(500), L(3));
    CHECK(T.k->shutdown);

    /* ---- the K2's form: one motor, two measurements; two motors further apart than safeDist: flag 2 ---- */
    tz_new(true);
    TZ.at[0] = 1000;
    TZ.at[1] = 1040;
    t_configure(8);
    CMD(110, "config_z_align", L(1));
    CMD(111, "config_z_align_add " TZ_ADD, L(1), L(0), L(TZ_STEP0), L(TZ_DIR0), L(0), L(TZ_SW0), L(0));
    CMD(112, "config_z_align", L(2));
    CMD(113, "config_z_align_add " TZ_ADD, L(2), L(0), L(TZ_STEP0), L(TZ_DIR0), L(0), L(TZ_SW0), L(0));
    CMD(114, "config_z_align_add " TZ_ADD, L(2), L(1), L(TZ_STEP1), L(TZ_DIR1), L(0), L(TZ_SW1), L(0));
    CMD(120, "finalize_config", L(1));
    CMD(1000, "query_z_align " TZ_QUERY " safeDist=%u", L(1), L(1), L(100), L(400), L(500), L(3), L(20));
    t_run(3000000);
    m = t_last(KR_ZA_STATUS);
    CHECK(m->v[0] == 1 && m->v[1] == 1 && TZ.pos[0] == 1000);
    /* the approach, then three times away and back */
    CHECK(TZ.steps[0] == 1000 + 3 * 1000);
    TZ.pos[0] = TZ.pos[1] = 0;
    CMD(4000000, "query_z_align " TZ_QUERY " safeDist=%u", L(2), L(1), L(100), L(400), L(500), L(3), L(20));
    t_run(6000000);
    m = t_last(KR_ZA_STATUS);
    CHECK(m->v[0] == 2 && m->v[1] == 2 && TZ.pos[0] == 1000 && TZ.pos[1] == 1021);
    /* within safeDist they are levelled; z_align_force_stop ends a run */
    TZ.pos[0] = 0;
    TZ.pos[1] = 30;
    CMD(7000000, "query_z_align " TZ_QUERY " safeDist=%u", L(2), L(1), L(100), L(400), L(500), L(3), L(20));
    t_run(9500000);
    m = t_last(KR_ZA_STATUS);
    CHECK(m->v[1] == 1 && m->v[2] == 0 && TZ.pos[0] == 1000 && TZ.pos[1] == 1040);
    CMD(9600000, "query_z_align " TZ_QUERY " safeDist=%u", L(2), L(1), L(100), L(400), L(500), L(3), L(20));
    t_run(9650000);
    CMD(9650001, "z_align_force_stop", L(2));
    i = TZ.steps[0];
    n = t_count(KR_ZA_STATUS);
    t_run(11000000);
    CHECK(TZ.steps[0] == i && t_count(KR_ZA_STATUS) == n && !T.k->shutdown);

    /* ---- the K2's query_finetuning: towards the switch until it holds, the steps counted ---- */
    TZ.pos[0] = 0;
    i = TZ.steps[0];
    n = T.pin[TZ_DIR0];
    CMD(12000000, "query_finetuning", L(1), L(1), L(1000), L(5000), L(3));
    m = t_last(KR_FINE_STATUS);
    CHECK(t_count(KR_FINE_STATUS) == 1 && m->v[0] == 1 && m->v[1] == 0 && m->v[2] == 0);
    t_run(12000000 + 999 * 1000 + 500);
    CHECK(TZ.steps[0] - i == 999 && T.pin[TZ_DIR0] == 1 && t_count(KR_FINE_STATUS) == 2 && t_last(KR_FINE_STATUS)->v[1] == 0);
    /* (the thousandth step reaches the switch; the third reading of it after that ends the run) */
    t_run(12000000 + 1003 * 1000 + 500);
    m = t_last(KR_FINE_STATUS);
    CHECK(TZ.steps[0] - i == 1000 && t_count(KR_FINE_STATUS) == 3 && m->v[1] == 1 && m->v[2] == 1000 && T.pin[TZ_DIR0] == n);
    t_run(14000000);
    CHECK(TZ.steps[0] - i == 1000 && t_count(KR_FINE_STATUS) == 3);
    /* at the switch already: said at once, nothing moved */
    CMD(14000001, "query_finetuning", L(1), L(1), L(1000), L(5000), L(3));
    m = t_last(KR_FINE_STATUS);
    t_run(15000000);
    CHECK(TZ.steps[0] - i == 1000 && t_count(KR_FINE_STATUS) == 4 && m->v[1] == 1 && m->v[2] == 0);
    /* no switch within maxDist: flag 2 */
    TZ.pos[0] = 0;
    CMD(15000001, "query_finetuning", L(1), L(1), L(1000), L(300), L(3));
    t_run(16000000);
    m = t_last(KR_FINE_STATUS);
    CHECK(TZ.steps[0] - i == 1300 && m->v[1] == 2 && m->v[2] == 0 && T.pin[TZ_DIR0] == n);
    /* stopped by enable 0; a speed of 0 stops the chip */
    CMD(16000001, "query_finetuning", L(1), L(1), L(1000), L(5000), L(3));
    t_run(16100500);
    CMD(16100600, "query_finetuning", L(1), L(0), L(1000), L(5000), L(3));
    t_run(17000000);
    CHECK(TZ.steps[0] - i == 1400 && t_last(KR_FINE_STATUS)->v[1] == 0 && !T.k->shutdown);
    CMD(17000001, "query_finetuning", L(1), L(1), L(0), L(5000), L(3));
    CHECK(T.k->shutdown && !strcmp(T.k->error, "query_finetuning speed and distance are invalid"));

    /* ---- ioRemap: pin 16 (resting high) copied to pin 15 (resting high) ---- */
    tz_new(true);
    t_configure(4);
    T.input[16] = 1;
    CMD(110, "config_ioRemap", L(2), L(16), L(1), L(15), L(1));
    CMD(120, "finalize_config", L(1));
    CHECK(T.pin[15] == 1);
    T.input[16] = 0;
    t_run(100000);
    CHECK(T.pin[15] == 1);              /* not switched on: nothing copied */
    T.input[16] = 1;
    CMD(100001, "operation_ioRemap", L(2), L(1), L(1), L(0));
    m = t_last(KR_IOREMAP);
    CHECK(m && m->v[0] == 2 && m->v[1] == 1 && t_count(KR_IOREMAP) == 1);
    t_run(200000);
    CHECK(T.pin[15] == 1);
    T.input[16] = 0;
    t_run(200000 + 1200);
    CHECK(T.pin[15] == 1);              /* one reading away from rest: not yet (filterNum 1) */
    t_run(200000 + 2400);
    CHECK(T.pin[15] == 0 && T.last_edge[15] > 200000 && T.last_edge[15] <= 202400);
    T.input[16] = 1;
    t_run(200000 + 3600);
    CHECK(T.pin[15] == 1);
    /* every 50000 readings (a minute at this chip's 1 MHz) it says what it reads */
    T.input[16] = 0;
    t_run(100001 + 50001ull * 1200 + 10);
    CHECK(t_count(KR_IOREMAP) == 2 && t_last(KR_IOREMAP)->v[1] == 0);
    CMD(70000000, "operation_ioRemap", L(2), L(0), L(1), L(0));
    CHECK(T.pin[15] == 1 && t_count(KR_IOREMAP) == 3 && t_last(KR_IOREMAP)->v[1] == 1);
    T.input[16] = 0;
    t_run(71000000);
    CHECK(T.pin[15] == 1);
}

static void test_apax(void)
{
    int32_t v[64];
    TMsg *m;
    int n, i;

    /* ---- the Hi's generation: the CS1237 at its pins, read by the probe and streamed by prtouch_apax ---- */
    tz_new(true);
    TZ.base = 83000;
    TZ.from = 1 << 30;
    t_configure(8);
    CMD(110, "config_prtouch_pres", L(4), L(0), L(TZ_SWAP), L(TZ_CLK), L(TZ_SDO));
    CMD(111, "config_prtouch_apax", L(4), L(5));
    CMD(112, "config_stepper oid=%c step_pin=%c dir_pin=%c invert_step=%c step_pulse_ticks=%u", L(5), L(20), L(21), L(-1), L(0));
    CMD(113, "config_prtouch_step", L(6), L(5), L(5), L(5), L(TZ_SWAP));
    CMD(120, "finalize_config", L(1));
    CHECK(!T.k->shutdown && ks_pr3(T.k->oid[4])->by_pins && T.pin[TZ_CLK] == 1 && T.pin[TZ_SWAP] == 1);
    n = t_count(KR_ACK_PRTOUCH);
    CMD(1000, "start_prtouch_apax", L(4), L(60), L(781));
    m = t_last(KR_ACK_PRTOUCH);
    CHECK(t_count(KR_ACK_PRTOUCH) == n + 1 && m->v[0] == 4 && m->v[1] == 0 && m->v[2] == 0 && m->v[3] == 781);
    t_run(1000 + 100000);
    /* the setting was written and read back; a reading every conversion: 781 ticks; eight make more than 41 bytes at this chip's 1 MHz (six at the printers' 120 MHz) */
    CHECK(TZ.config == 60 && ks_pr3(T.k->oid[4])->ch[0].readback == 60 && ks_pr3(T.k->oid[4])->ch[0].tries == 2);
    n = t_count(KR_APAX);
    CHECK(n >= 14 && n <= 16);
    m = t_last(KR_APAX);
    CHECK(m->v[0] == 4 && m->v[1] == 0 && m->v[2] == 8);
    /* (the harness keeps one string of a message: the last, the extruder's speeds - all 0 while it stands) */
    CHECK(tz_unpack(m->data, m->dlen, v) == 8 && v[0] == 0 && v[7] == 0);
    {
        /* the lists as they are packed: the clocks 781 apart to the 43 us it is looked at, the readings as converted */
        KsApax *x = ks_apax(T.k);

        t_run(T.wake);
        while (x->t[0].n < 3) {
            t_run(T.wake);
        }
        CHECK(x->d[0].n == x->t[0].n && x->e[0].n == x->t[0].n);
        CHECK(x->d[0].last == 83000 + ((TZ.n - 1) & 1) * 40);
    }
    /* the extruder moves: its interval, negative with the direction for coming moves set */
    CMD(110000, "queue_step", L(5), L(1000), L(400), L(0));
    t_run(125000);
    m = t_last(KR_APAX);
    n = tz_unpack(m->data, m->dlen, v);
    CHECK(n == (int)m->v[2] && n >= 6 && v[0] == 1000 && v[n - 1] == 1000);
    /* ... and the step half says how many steps the move still has (Klipper waits for 0 before it probes) */
    CMD(125000, "cont_prtouch_step", L(6));
    m = t_last(KR_PR3_STEP_CNT);
    CHECK(m->v[1] > 300 && m->v[1] < 400 && m->v[3] == m->v[1]);
    CMD(125001, "set_next_step_dir", L(5), L(1));
    t_run(140000);
    m = t_last(KR_APAX);
    n = tz_unpack(m->data, m->dlen, v);
    CHECK(n == (int)m->v[2] && n >= 6 && v[0] == -1000 && v[n - 1] == -1000);
    CMD(150000, "stop_prtouch_apax", L(4));
    m = t_last(KR_ACK_PRTOUCH);
    CHECK(m->v[0] == 4 && m->v[2] == 0 && m->v[3] == 0);
    n = t_count(KR_APAX);
    t_run(600000);
    CHECK(t_count(KR_APAX) == n && !T.k->shutdown);
    CMD(600001, "cont_prtouch_step", L(6));
    CHECK(t_last(KR_PR3_STEP_CNT)->v[1] == 0);

    /* a probing with the same converter: steady, then a press of 7000 counts a reading from the 300th: the swap pin falls */
    i = TZ.n;
    TZ.from = i + 300;
    TZ.slope = 7000;
    CMD(1000000, "start_prtouch_pres", L(4), L(60), L(781), L(5), L(1000), L(800), L(9000), L(15000), L(500), L(64));
    CHECK(t_last(KR_ACK_PRTOUCH)->v[2] == 64);
    t_run(1000000 + 290 * 781);
    CHECK(T.pin[TZ_SWAP] == 1);
    t_run(1000000 + 320 * 781);
    /* (touched at the fourth rising reading, as the CFS-C line's test: the same rule) */
    CHECK(T.pin[TZ_SWAP] == 0 && TZ.n - i >= 303 && TZ.n - i <= 306 && ks_pr3(T.k->oid[4])->tri_chxs == 1);
    CMD(1300000, "stop_prtouch_pres", L(4), L(1));
    m = t_last(KR_ACK_PRTOUCH);
    CHECK(m->v[3] == 0x47 && T.pin[TZ_SWAP] == 1);
    /* the record's clocks are the conversions': 781 ticks apart, to the 43 us of the look */
    CMD(1300100, "read_prtouch_pres", L(4), L(1), L(0), L(0), L(64));
    m = t_last(KR_PR3_PRES);
    n = tz_unpack(m->data, m->dlen, v);
    CHECK(n == (int)m->v[5] && n >= 8);
    {
        const struct KsPr3 *p = ks_pr3(T.k->oid[4]);

        for (i = 1; i < 64; i++) {
            uint32_t d = p->ch[0].tick[i] - p->ch[0].tick[i - 1];

            if (d < 750 || d > 850) {
                break;
            }
        }
        CHECK(i == 64);
    }
    /*
     * a stream (min_hold equal to max_hold, the SPARKX i7's "dynamic detection"): the readings go out as they come,
     * a message when its two lists pass 41 bytes; nothing is tested - a press does not pull the swap pin
     */
    n = t_count(KR_PR3_PRES);
    i = TZ.n;
    TZ.from = i + 100;
    TZ.slope = 7000;
    CMD(2000000, "start_prtouch_pres", L(4), L(60), L(781), L(0), L(0), L(0), L(128), L(128), L(0), L(128));
    t_run(2000000 + 400 * 781);
    m = t_last(KR_PR3_PRES);
    CHECK(T.pin[TZ_SWAP] == 1 && TZ.n - i >= 370 && t_count(KR_PR3_PRES) - n >= 30 && t_count(KR_PR3_PRES) - n <= 100);
    CHECK(m->v[0] == 4 && m->v[2] == 63 && m->v[3] == 0 && m->v[4] == 0 && m->v[5] == 0 && tz_unpack(m->data, m->dlen, v) >= 4);
    CMD(2400000, "stop_prtouch_pres", L(4), L(1));
    n = t_count(KR_PR3_PRES);
    t_run(2500000);
    CHECK(t_count(KR_PR3_PRES) == n && !T.k->shutdown);

    /* ---- the CFS-C line's dictionary (it has the tunes): the gauges are the board's whole converters, as before ---- */
    tz_new(false);
    t_configure(8);
    CMD(110, "config_prtouch_pres", L(4), L(0), L(TZ_SWAP), L(TZ_CLK), L(TZ_SDO));
    CMD(120, "finalize_config", L(1));
    CHECK(!ks_pr3(T.k->oid[4])->by_pins && T.pin[TZ_CLK] == 0);
    CMD(1000, "stop_prtouch_pres", L(4), L(1));
    CHECK(t_last(KR_ACK_PRTOUCH)->v[3] == 0x54);
}
