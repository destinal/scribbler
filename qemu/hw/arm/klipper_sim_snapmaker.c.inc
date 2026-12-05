/*
 * Snapmaker's additions to Klipper's chip firmware (the U1's tool heads, AT32F415, and its main
 * chip, AT32F403A: the same commands, the power-loss watch in two forms), for the simulated
 * chip (klipper_sim.c.inc).  Written from Snapmaker's published firmware source
 * (github.com/Snapmaker/u1-klipper, GPL: src/stm32/inductance_coil.c,
 * src/stm32/power_loss_check.c, src/endstop.c, src/stepper.c) and from what the emulated
 * chips say on their lines; no code of theirs is in here.
 *
 * Klipper's commands in Snapmaker's form (the engine's handlers do the work):
 *   config_endstop oid pin pull_up is_pulse_gpio    is_pulse_gpio: the switch is not a pin but the
 *       coil's "virtual gpio" below (the pin is then not set up)
 *   config_stepper ... type index                   type and index name the motor in the power-loss
 *   queue_step ... line                             record, line is the G-code line of the move:
 *       nothing of the motion depends on them
 *
 * The inductance coil.  The nozzle's coil swings at some 1.4 MHz, faster when metal comes near;
 * the chip counts its swings with a timer (on PA0) and makes a level of its own of the result,
 * which an end switch can home on (the head's Z probe).  As the firmware does it:
 *   - cal_mode 1 (what the U1 configures): the chip's clock is captured every capture_over_cnt
 *     swings; the sum of the last cal_window_size captures is the measurement (ticks for
 *     capture_over_cnt x cal_window_size swings).  cal_mode 0: the swings in freq_cal_cycle
 *     microseconds are counted, the sum of the last cal_window_size counts.
 *   - the level is "triggered" (1) when the frequency is at or above trg_freq_ht - with
 *     trigger_mode 1 also when it is at or below trg_freq_lt - compared as the firmware compares
 *     them, in ticks; trigger_invert turns it round; no swings at all: triggered.
 *   - virtual_gpio_trigger sets the thresholds, absolute or (absolute_mode 0) as distances from
 *     the frequency measured now; force_update 1 puts them to use.  _with_timer does it at a clock.
 *   - query_inductance_coil / inductance_coil_query stream the frequency (4 bytes a sample,
 *     sensor_bulk_data); query_inductance_coil_config_info says it all in one message.
 * The board says how fast the coil swings (KsHw.count_hz, pin PA0).  The measurement here is the
 * frequency of the moment the firmware is asked: the real sum trails it by the window (0.7 ms
 * with the U1's numbers) - a choice of this model.
 *
 * Power loss.  A line from the board is high when the mains are gone (a head: PB8).  While a
 * print is marked (enable_power_loss) the firmware looks at it every power_loss_trigger_time
 * and, high type_confirm_threshold times running, sets power_loss_flag and its "save" pins
 * (a head: PB3 low, PB0 and PB7 high).
 *   The main chip (the build that calls itself "stm32f103xe") watches the mains signal itself, on
 * PB7: a timer of 10000 counts a second is read and set back to 0 at each edge of the signal -
 * the count at a rising edge is how long the signal was low (low_level), at a falling edge how
 * long high (high_level), each one short of the whole number (the count that falls together
 * with the edge is not in it: the emulated chip says 69 and 29 for 7 ms and 3 ms) - and it runs
 * over after power_loss_trigger_time without an edge.  The first debounce_threshold edges or
 * overruns only count.  At a rising edge the mains' kind is reckoned (voltage_type 1 when the
 * signal was high for more than duty_threshold of the two times together, else 0).  An overrun
 * while a print is marked is the loss: power_loss_flag, PA15 high, and the save pins (PC8 and
 * PC9 high; PD4 to PD7 and PE15 low), which the firmware then drives again and again.  (Here the
 * watch ends with a shutdown, as every timer of the model; the firmware's goes on until the reset.)
 *   Of both forms NOT modelled: the record in the chip's flash (the steppers' places and lines
 * at the loss, kept for the next start).  query_power_loss_flash_valid says "nothing valid", as a
 * chip that never lost power does; query_power_loss_stepper_info with type 255 (the record's
 * entries: none) ends with its result alone, and with any other type (the steppers as they are
 * now, with the line of the move being made) stops the chip with the error that names it.
 *
 * The heads' accelerometers: config_lis2dw oid spi_oid and its queries are in
 * klipper_sim_lis2dw.c.inc; config_sc7a20 is taken here, and its queries have no model (the
 * printer finds which of the two a head has before it asks either; the simulated printer's is
 * an LIS2DW12).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_SM_COIL_INFO, "inductance_coil_info oid=%c cal_mode=%u capture_over_cnt=%u freq_cal_cycle=%u cal_time_out=%u"
                             " trigger_mode=%u trigger_invert=%u trg_freq_ht=%u trg_freq_lt=%u capture_freq=%u virtual_gpio=%u");
KS_RESPONSE(KR_SM_PL_STATUS, "power_loss_status oid=%c high_level=%u low_level=%u voltage_type=%u power_loss_flag=%u initialized=%u");
KS_RESPONSE(KR_SM_PL_REPORT, "report_power_loss_status oid=%c high_level=%u low_level=%u voltage_type=%u power_loss_flag=%u initialized=%u");
KS_RESPONSE(KR_SM_PL_FLASH, "power_loss_flash_valid oid=%c last_seq=%u valid_sector_count=%u env_flag=%u save_stepper_num=%u");
KS_RESPONSE(KR_SM_PL_STEPPER_RESULT, "power_loss_stepper_info_result oid=%c result=%u");

#define KS_SM_PULSE_PIN     0x7f00      /* the end switch's "pin" that is the coil's level: no pin of any chip */
#define KS_SM_WINDOW_MAX    50
#define KS_SM_BULK          52          /* a sensor_bulk_data's bytes: 13 samples */

/* the thresholds and how they are used: once as last set (the oid's), once as in use */
typedef struct KsSmTrigger {
    uint8_t mode, invert;               /* 1: also below trg_freq_lt; the level turned round */
    uint32_t ht, lt;
} KsSmTrigger;

typedef struct KsSmParam {              /* a virtual_gpio_trigger's arguments */
    bool absolute, force;
    uint8_t mode, invert;
    int32_t ht, lt;
} KsSmParam;

typedef struct KsSmCoil {
    KsSmTrigger set;
    KsSmParam later;                    /* ... to be done at tm2's clock */
    uint32_t rest_ticks;
    uint8_t data[KS_SM_BULK];
    int data_count;
    uint16_t sequence;
} KsSmCoil;

typedef struct KsSmPower {
    uint32_t report_ticks, look_ticks;
    uint8_t confirm, highs, flag;
    bool print;
    /* the main chip's form: the mains signal's two times, its kind; the timer's count, its top; edges and overruns so far */
    bool mains;
    uint32_t high_level, low_level, count, top, events, debounce, kind_count;
    uint8_t kind, level;
    double duty;
} KsSmPower;

typedef struct KsSmChip {
    bool coil_made;                     /* an inductance_coil_config was done ("only one") */
    uint8_t cal_mode;                   /* 0: swings in a fixed time; 1: the time of a fixed number of swings */
    uint32_t pulses, cycle_us, timeout_us, window;
    KsSmTrigger use;
    uint32_t cmp_ht, cmp_lt;            /* the thresholds as measurements */
    KsObj *power;                       /* the power-loss watch, once configured */
} KsSmChip;

static void ks_sm_coil_stop(KSim *k, KsObj *o);
KS_KIND(KO_SM_COIL, ks_sm_coil_stop, NULL, sizeof(KsSmCoil));
KS_KIND(KO_SM_POWER, NULL, NULL, sizeof(KsSmPower));
KS_KIND(KO_SM_ACCEL, NULL, NULL, 0);
#define ks_sm_coil(o)   ((KsSmCoil *)(o)->x)
#define ks_sm_power(o)  ((KsSmPower *)(o)->x)

static KsFamily ks_family_snapmaker;
#define ks_sm_chip(k)   ((KsSmChip *)KS_STATE(k, snapmaker))

/* ---- Klipper's commands in Snapmaker's form ---- */

static void ks_sm_config_endstop(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    const int64_t as_klipper[3] = { a[0], a[3] ? KS_SM_PULSE_PIN : a[1], a[2] };

    ks_config_endstop(k, as_klipper, data, dlen);
}

static void ks_sm_config_stepper(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_config_stepper(k, a, data, dlen);        /* (type, index: the last two, not looked at) */
}

static void ks_sm_queue_step(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_queue_step(k, a, data, dlen);            /* (line: the last, not looked at) */
}

/* ---- the coil ---- */

/* the measurement now (the firmware's capture_pulse_sum); 0: no swings */
static uint32_t ks_sm_capture(KSim *k)
{
    KsSmChip *c = ks_sm_chip(k);
    double hz = k->hw.count_hz ? k->hw.count_hz(k->hw.opaque, ks_pin_number(k, "PA0", 3)) : 0;
    double sum;

    if (hz <= 0) {
        return 0;
    }
    if (c->cal_mode == 0) {
        sum = hz * (c->cycle_us / 1e6) * c->window;
    } else {
        /* (a capture that takes longer than cal_time_out never comes: the sum is emptied) */
        if (c->pulses / hz > c->timeout_us / 1e6) {
            return 0;
        }
        sum = k->freq / hz * c->pulses * c->window;
    }
    return sum >= 4294967295.0 ? UINT32_MAX : (uint32_t)sum;
}

/* a measurement as a frequency (Hz), as the firmware reckons it */
static uint32_t ks_sm_freq(KSim *k, uint32_t sum)
{
    KsSmChip *c = ks_sm_chip(k);
    double one;

    if (!sum) {
        return 0;
    }
    if (c->cal_mode == 0) {
        return (uint32_t)(sum * (1 / (c->cycle_us / 1e6 * c->window)));
    }
    one = (double)sum / ((double)c->pulses * c->window);
    return (uint32_t)(k->freq / one);
}

static void ks_sm_thresholds(KSim *k)
{
    KsSmChip *c = ks_sm_chip(k);

    if (c->cal_mode == 0) {
        c->cmp_ht = (uint32_t)(c->use.ht * (c->cycle_us / 1e6) * c->window);
        c->cmp_lt = (uint32_t)(c->use.lt * (c->cycle_us / 1e6) * c->window);
    } else {
        c->cmp_ht = c->use.ht ? (uint32_t)(k->freq / c->use.ht * c->pulses * c->window) : UINT32_MAX;
        c->cmp_lt = c->use.lt ? (uint32_t)(k->freq / c->use.lt * c->pulses * c->window) : 0;
    }
}

/* the coil's level: 1 triggered */
static int ks_sm_level(KSim *k)
{
    KsSmChip *c = ks_sm_chip(k);
    uint32_t sum = ks_sm_capture(k);
    bool triggered;

    if (!sum) {
        return 1;
    }
    if (c->cal_mode == 1) {
        triggered = sum <= c->cmp_ht || (c->use.mode && sum >= c->cmp_lt);
    } else {
        triggered = sum >= c->cmp_ht || (c->use.mode && sum <= c->cmp_lt);
    }
    return c->use.invert ? !triggered : triggered;
}

static int ks_sm_pin(KSim *k, int pin)
{
    if (pin != KS_SM_PULSE_PIN || !k->hw.count_hz) {
        return -1;                      /* (no coil to count - the replay comparison: the level as recorded) */
    }
    return ks_sm_level(k);
}

static void ks_sm_coil_stop(KSim *k, KsObj *o)
{
}

static void ks_sm_coil_flush(KSim *k, KsObj *o)
{
    ks_send(k, KR_BULK_DATA, (const int64_t[]){ o->oid, ks_sm_coil(o)->sequence, ks_sm_coil(o)->data_count }, ks_sm_coil(o)->data,
            ks_sm_coil(o)->data_count);
    ks_sm_coil(o)->sequence++;
    ks_sm_coil(o)->data_count = 0;
}

/* a sample of the stream: the frequency, four bytes */
static void ks_sm_coil_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    uint32_t hz = ks_sm_freq(k, ks_sm_capture(k));
    int i;

    for (i = 0; i < 4; i++) {
        ks_sm_coil(o)->data[ks_sm_coil(o)->data_count++] = hz >> (8 * i);
    }
    if (ks_sm_coil(o)->data_count + 4 > KS_SM_BULK) {
        ks_sm_coil_flush(k, o);
    }
    ks_timer_set(k, tm, tm->t + ks_sm_coil(o)->rest_ticks);
}

static void ks_sm_coil_config(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsSmChip *c = ks_sm_chip(k);
    KsObj *o;

    if (c->coil_made) {
        ks_shutdown(k, "currently only one input_capture resource is supported");
        return;
    }
    if (a[9] == 0 || a[9] > KS_SM_WINDOW_MAX) {
        ks_shutdown(k, "Invalid buff size!!!");
        return;
    }
    if (a[5] == 1 && a[1] == 0) {
        ks_shutdown(k, "fixed time cal mode cannot set bidirectional trigger!!!");
        return;
    }
    if (a[1] != 0 && a[5] == 1 && (uint32_t)a[7] < (uint32_t)a[8]) {
        ks_shutdown(k, "trg freq ht is smaller than trg freq lt!!!");
        return;
    }
    o = ks_obj_new(k, a[0], KO_SM_COIL);
    if (!o) {
        return;
    }
    c->coil_made = a[0] != 0;           /* (the firmware keeps the oid for the flag: oid 0 does not set it) */
    c->cal_mode = a[1] != 0;
    c->pulses = a[2];
    c->cycle_us = a[3];
    c->timeout_us = a[4];
    c->window = a[9];
    c->use = (KsSmTrigger){ .mode = a[5], .invert = a[6], .ht = a[7], .lt = a[8] };
    ks_sm_coil(o)->set = c->use;
    ks_sm_thresholds(k);
    o->tm.fn = ks_sm_coil_event;
}

/* the thresholds set anew */
static void ks_sm_trigger(KSim *k, KsObj *o, const KsSmParam *p)
{
    KsSmChip *c = ks_sm_chip(k);
    KsSmTrigger *t = &ks_sm_coil(o)->set;

    if (p->absolute) {
        t->ht = MAX(p->ht, 0);
        t->lt = MAX(p->lt, 0);
    } else {
        int64_t now = ks_sm_freq(k, ks_sm_capture(k));

        t->ht = p->ht + (int32_t)now < 0 ? 0 : (uint32_t)(p->ht + now);
        t->lt = p->lt + (int32_t)now < 0 ? 0 : (uint32_t)(p->lt + now);
    }
    if (p->mode == 1 && t->ht < t->lt) {
        ks_shutdown(k, "Bidirectional Trigger mode trg_freq_ht is smaller than trg_freq_lt!!!");
        return;
    }
    t->mode = p->mode;
    t->invert = p->invert;
    if (p->force) {
        c->use = *t;
        ks_sm_thresholds(k);
    }
}

static KsSmParam ks_sm_param(const int64_t *a)
{
    return (KsSmParam){ .absolute = a[1] != 0, .mode = a[2], .invert = a[3], .ht = (int32_t)a[4], .lt = (int32_t)a[5], .force = a[6] != 0 };
}

static void ks_sm_virtual_gpio_trigger(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_SM_COIL);
    KsSmParam p = ks_sm_param(a);

    if (o) {
        ks_sm_trigger(k, o, &p);
    }
}

static void ks_sm_trigger_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;

    ks_sm_trigger(k, o, &ks_sm_coil(o)->later);
}

static void ks_sm_virtual_gpio_trigger_timer(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_SM_COIL);
    uint64_t clock = ks_clock64(k, (uint32_t)a[7]);

    if (!o) {
        return;
    }
    ks_timer_del(k, &o->tm2);
    ks_sm_coil(o)->later = ks_sm_param(a);
    if (clock <= k->now) {
        ks_sm_trigger(k, o, &ks_sm_coil(o)->later);
        return;
    }
    /* (no sooner than 100 us from now) */
    o->tm2.fn = ks_sm_trigger_event;
    ks_timer_set(k, &o->tm2, MAX(clock, k->now + ks_us(k, 100)));
}

static void ks_sm_coil_query(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_SM_COIL);

    if (!o) {
        return;
    }
    ks_timer_del(k, &o->tm);
    ks_sm_coil(o)->rest_ticks = a[2];
    if (a[2]) {
        ks_timer_set(k, &o->tm, ks_clock64(k, (uint32_t)a[1]));
    }
}

static void ks_sm_query_coil(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_SM_COIL);

    if (!o) {
        return;
    }
    ks_timer_del(k, &o->tm);
    if (!a[1]) {
        return;
    }
    ks_sm_coil(o)->rest_ticks = a[1];
    ks_sm_coil(o)->sequence = 0;
    ks_sm_coil(o)->data_count = 0;
    ks_timer_set(k, &o->tm, k->now + a[1]);
}

static void ks_sm_query_coil_status(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_SM_COIL);

    if (o) {
        KS_SEND(k, KR_BULK_STATUS, o->oid, (uint32_t)k->now, 0, ks_sm_coil(o)->sequence, ks_sm_coil(o)->data_count, 0);
    }
}

/* (the firmware looks up no oid here: the answer is of the chip's one coil) */
static void ks_sm_query_coil_info(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsSmChip *c = ks_sm_chip(k);

    KS_SEND(k, KR_SM_COIL_INFO, a[0], c->cal_mode, c->pulses, c->cycle_us, c->timeout_us, c->use.mode, c->use.invert, c->use.ht, c->use.lt,
            ks_sm_freq(k, ks_sm_capture(k)), ks_sm_level(k));
}

/* ---- power loss ---- */

/* the U1's main chip (AT32F403A; Snapmaker's build of Klipper's STM32F1 port names it so), not a head (stm32f105xc) */
static bool ks_sm_main_chip(KSim *k)
{
    return !strcmp(k->mcu, "stm32f103xe");
}

static int ks_sm_power_pin(KSim *k, const char *name)
{
    return ks_pin_number(k, name, strlen(name));
}

/* the save pins, as the firmware sets them once power is lost (and again at every look after) */
static void ks_sm_power_save_pins(KSim *k, bool mains)
{
    static const struct { const char *pin; int level; } head[] = { { "PB3", 0 }, { "PB0", 1 }, { "PB7", 1 } },
        main_chip[] = { { "PC8", 1 }, { "PC9", 1 }, { "PD4", 0 }, { "PD5", 0 }, { "PD6", 0 }, { "PD7", 0 }, { "PE15", 0 } };
    unsigned i, n = mains ? sizeof(main_chip) / sizeof(main_chip[0]) : sizeof(head) / sizeof(head[0]);

    for (i = 0; i < n; i++) {
        int out = ks_sm_power_pin(k, mains ? main_chip[i].pin : head[i].pin);

        if (out >= 0) {
            ks_pin_out(k, out, mains ? main_chip[i].level : head[i].level);
        }
    }
}

/* the line that is high when the mains are gone: looked at while a print is marked */
static void ks_sm_power_look(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsSmPower *p = ks_sm_power(o);
    int pin = ks_sm_power_pin(k, "PB8");

    if (!p->print || p->flag) {
        return;
    }
    if (pin >= 0 && k->hw.pin_in(k->hw.opaque, pin) > 0) {
        if (++p->highs >= p->confirm) {
            p->flag = 1;
            ks_sm_power_save_pins(k, false);
            return;
        }
    } else {
        p->highs = 0;
    }
    ks_timer_set(k, tm, tm->t + p->look_ticks);
}

/*
 * The main chip's timer, a count at a time (a 10000th of a second): the mains signal looked at, as the
 * timer's capture at both edges and its overrun see it.
 */
static void ks_sm_mains_tick(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsSmPower *p = ks_sm_power(o);
    int pin = ks_sm_power_pin(k, "PB7");
    uint8_t level = pin >= 0 && k->hw.pin_in(k->hw.opaque, pin) > 0;
    bool edge = level != p->level, over = false;

    p->level = level;
    if (!edge && ++p->count > p->top) {
        over = true;
    }
    if (edge || over) {
        if (p->events < p->debounce) {
            p->events++;
            p->flag = 0;
        } else {
            if (edge && level) {
                p->low_level = p->count;
                if (p->high_level != 0xffffffff) {
                    uint32_t period = p->high_level + p->low_level;
                    uint8_t kind = p->high_level > (uint32_t)(period * p->duty);

                    if (p->kind == kind) {
                        p->kind_count++;
                    } else {
                        p->kind_count = 0;
                        p->kind = kind;
                    }
                }
            } else if (edge) {
                p->high_level = p->count;
            }
            if (over && p->flag != 1 && p->print) {
                int pa15 = ks_sm_power_pin(k, "PA15");

                if (pa15 >= 0) {
                    ks_pin_out(k, pa15, 1);
                }
                p->flag = 1;
                ks_say(k, "power loss: no edge of the mains signal for %u counts while a print is marked", p->top + 1);
            }
            if (p->flag == 1) {
                ks_sm_power_save_pins(k, true);
            }
        }
        p->count = 0;
    }
    ks_timer_set(k, tm, tm->t + p->look_ticks);
}

static void ks_sm_power_say(KSim *k, KsObj *o, KsRsp *as)
{
    KsSmPower *p = ks_sm_power(o);

    if (p->mains) {
        KS_SEND(k, as, o->oid, p->high_level, p->low_level, p->kind, p->flag, 1);
        return;
    }
    /* (a head knows neither the mains signal's times nor its kind: all ones, as its firmware leaves them) */
    KS_SEND(k, as, o->oid, 0xffffffffLL, 0xffffffffLL, 0xff, p->flag, 1);
}

static void ks_sm_power_report(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;

    ks_sm_power_say(k, o, KR_SM_PL_REPORT);
    ks_timer_set(k, tm, tm->t + ks_sm_power(o)->report_ticks);
}

static void ks_sm_config_power(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsSmChip *c = ks_sm_chip(k);
    KsObj *o;

    if (c->power) {
        return;                         /* ("Already configured": the firmware goes on with the first) */
    }
    o = ks_obj_new(k, a[0], KO_SM_POWER);
    if (!o) {
        return;
    }
    c->power = o;
    ks_sm_power(o)->report_ticks = a[3];
    ks_sm_power(o)->look_ticks = MAX(ks_us(k, (double)a[2]), 1);
    ks_sm_power(o)->confirm = a[6] ? a[6] : 3;
    o->tm.fn = ks_sm_power_report;
    o->tm2.fn = ks_sm_power_look;
    if (ks_sm_main_chip(k)) {
        KsSmPower *p = ks_sm_power(o);
        int pin = ks_sm_power_pin(k, "PB7"), pa15 = ks_sm_power_pin(k, "PA15");

        /* the mains signal's pin an input pulled down, PA15 low; the timer runs from now on, print or not */
        p->mains = true;
        p->high_level = p->low_level = 0xffffffff;
        p->kind = 0xff;
        p->duty = (double)a[4] / 1000000;
        p->debounce = a[5];
        p->look_ticks = MAX(ks_us(k, 100), 1);
        /* (the firmware's (uint16_t)(10000 x power_loss_trigger_time - 1), the time a double of the microseconds given) */
        p->top = (uint16_t)(10000 * ((double)a[2] / 1000000) - 1);
        if (pin >= 0) {
            k->hw.pin_input(k->hw.opaque, pin, 0);
            p->level = k->hw.pin_in(k->hw.opaque, pin) > 0;
        }
        if (pa15 >= 0) {
            ks_pin_out(k, pa15, 0);
        }
        o->tm2.fn = ks_sm_mains_tick;
        ks_timer_set(k, &o->tm2, k->now + p->look_ticks);
    }
    if (a[3]) {
        ks_timer_set(k, &o->tm, ks_clock64(k, (uint32_t)a[1]));
    }
}

static void ks_sm_query_power(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsSmChip *c = ks_sm_chip(k);

    if (c->power) {
        ks_sm_power_say(k, c->power, KR_SM_PL_STATUS);
        return;
    }
    KS_SEND(k, KR_SM_PL_STATUS, a[0], 0xffffffffLL, 0xffffffffLL, 0xff, 0, 0);
}

static void ks_sm_report_interval(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_sm_chip(k)->power;

    if (!o) {
        return;
    }
    ks_timer_del(k, &o->tm);
    ks_sm_power(o)->report_ticks = a[1];
    if (a[1]) {
        ks_timer_set(k, &o->tm, k->now + a[1]);
    }
}

static void ks_sm_enable_power(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_sm_chip(k)->power;

    if (!o) {
        return;
    }
    ks_sm_power(o)->print = a[1] != 0;
    if (ks_sm_power(o)->mains) {
        return;                         /* (its timer runs all the time) */
    }
    ks_sm_power(o)->highs = 0;
    ks_timer_del(k, &o->tm2);
    if (ks_sm_power(o)->print && !ks_sm_power(o)->flag) {
        ks_timer_set(k, &o->tm2, k->now + ks_sm_power(o)->look_ticks);
    }
}

static void ks_sm_power_flash(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KS_SEND(k, KR_SM_PL_FLASH, a[0], 0, 0, 0, 0);
}

static void ks_sm_power_stepper(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    if (a[1] != 0xff) {
        /* the steppers as they are now, each with the line of the move it is making: not kept by this model */
        ks_no_model(k, "query_power_loss_stepper_info with a type other than 255");
        return;
    }
    KS_SEND(k, KR_SM_PL_STEPPER_RESULT, a[0], 1);
}

/* ---- the accelerometers: configured, not read ---- */

static void ks_sm_config_accel(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_obj_new(k, a[0], KO_SM_ACCEL);
}

/* ---- the chip starts ---- */

static void ks_sm_start(KSim *k)
{
    KsSmChip *c = ks_sm_chip(k);

    /* as the firmware's memory is after a reset: counting for a millisecond, nothing compared */
    memset(c, 0, sizeof(*c));
    c->pulses = 1000;
    c->cycle_us = 1000;
    c->timeout_us = 1000000;
    c->window = 1;
}

static KsRsp *const ks_snapmaker_rsps[] = {
    KR_SM_COIL_INFO, KR_SM_PL_STATUS, KR_SM_PL_REPORT, KR_SM_PL_FLASH, KR_SM_PL_STEPPER_RESULT,
    NULL
};

static const KsCmd ks_snapmaker_cmds[] = {
    { "config_endstop oid=%c pin=%c pull_up=%c is_pulse_gpio=%c", ks_sm_config_endstop },
    { "config_stepper oid=%c step_pin=%c dir_pin=%c invert_step=%c step_pulse_ticks=%u type=%u index=%u", ks_sm_config_stepper },
    { "queue_step oid=%c interval=%u count=%hu add=%hi line=%u", ks_sm_queue_step },
    { "inductance_coil_config oid=%c cal_mode=%u capture_over_cnt=%u freq_cal_cycle=%u cal_time_out=%u"
      " trigger_mode=%u trigger_invert=%u trg_freq_ht=%u trg_freq_lt=%u cal_window_size=%u", ks_sm_coil_config },
    { "virtual_gpio_trigger oid=%c absolute_mode=%u trigger_mode=%u trigger_invert=%u trg_freq_ht=%u trg_freq_lt=%u force_update=%u",
      ks_sm_virtual_gpio_trigger },
    { "virtual_gpio_trigger_with_timer oid=%c absolute_mode=%u trigger_mode=%u trigger_invert=%u trg_freq_ht=%u trg_freq_lt=%u"
      " force_update=%u clock=%u", ks_sm_virtual_gpio_trigger_timer },
    { "inductance_coil_query oid=%c clock=%u rest_tick=%u", ks_sm_coil_query },
    { "query_inductance_coil oid=%c rest_ticks=%u", ks_sm_query_coil },
    { "query_inductance_coil_status oid=%c", ks_sm_query_coil_status },
    { "query_inductance_coil_config_info oid=%c", ks_sm_query_coil_info },
    { "config_power_loss_check oid=%c clock=%u power_loss_trigger_time=%u report_interval=%u duty_threshold=%u debounce_threshold=%u"
      " type_confirm_threshold=%u", ks_sm_config_power },
    { "query_power_loss_status oid=%c", ks_sm_query_power },
    { "update_report_interval oid=%c report_interval=%u", ks_sm_report_interval },
    { "enable_power_loss oid=%c enable=%u print_flag=%u move_line=%u", ks_sm_enable_power },
    { "query_power_loss_flash_valid oid=%c", ks_sm_power_flash },
    { "query_power_loss_stepper_info oid=%c type=%u index=%u", ks_sm_power_stepper },
    { "config_sc7a20 oid=%c spi_oid=%c", ks_sm_config_accel },
    { NULL }
};

KSIM_REGISTER(snapmaker, ks_snapmaker_cmds, ks_snapmaker_rsps, NULL, .state_size = sizeof(KsSmChip), .start = ks_sm_start, .pin = ks_sm_pin);
