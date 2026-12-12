/*
 * The chips of generic Klipper boards (F5: a Voron's BigTreeTech Octopus and EBB36), as
 * simulated chips (klipper_sim*.c.inc): ST's STM32F446 (the Octopus v1.1, Octopus Pro),
 * STM32G0B1 (the EBB36 and EBB42, SKR Mini E3 V3, Manta M5P) and STM32F401 (the QIDI Plus 4's
 * mainboard, whose part QIDI calls an STM32F402: Klipper's F401 build; its analogue inputs are
 * the F446's ADC1 ones, its calibration words at the same addresses).  The F401 and F446 can
 * also be emulated (stm32f4.c, on a serial line or USB); the G0B1 has no emulated model yet: a
 * printer that asks for one emulated is told so and stopped.
 *
 * What is theirs, for the simulated chip and the printer around it:
 * - the family by the description's "family" ("stm32f446", "stm32g0b1"); a family nobody here
 *   knows stops the chip's start, instead of becoming a GD32F303 without a word as before;
 * - the chip's own number ("uid": 24 hex digits, as the firmware writes it into its USB serial
 *   number, the high half of each byte first) and its canbus_uuid ("canbus_uuid": 12 hex
 *   digits): a generic printer's printer.cfg names its chips by these, as the real board's
 *   are (/dev/serial/by-id/usb-Klipper_stm32f446xx_<number>-if00, canbus_uuid: <uuid>), so the
 *   simulated chip has the number the configuration expects.  A canbus_uuid can be given to a
 *   simulated chip only: an emulated one works its uuid out from its number, as the firmware;
 * - the analogue inputs (Klipper's src/stm32/adc.c and stm32f0_adc.c tables, checked against
 *   the RM0390 and RM0444 pin-outs): the input of each pin, numbered as cfg.rs numbers them -
 *   32 times the converter's number plus the input.  The F446: PA0-7, PB0-1 and PC0-5 on ADC1
 *   (inputs 0-15), PF3-PF10 on ADC3 alone (PF3 9, PF4 14, PF5 15, PF6-PF10 4-8: the Octopus's
 *   thermistors); the G0B1's one converter: PA0-7 0-7, PB0 8, PB1 9, PB2 10, PB10 11, PB11 15,
 *   PB12 16, PC4 17, PC5 18;
 * - the chip's own temperature sensor (ADC_TEMPERATURE) and its factory calibration words, which
 *   Klipper's temperature_mcu reads with debug_read (the F446's at 0x1FFF7A2C/0x1FFF7A2E, for
 *   30 and 110 C at 3.3 V; the G0B1's at 0x1FFF75A8/0x1FFF75CA, for 30 and 130 C at 3.0 V):
 *   0.76 V at 30 C and 2.5 mV more per degree (the datasheets' typical figures; DS10693 6.3.21,
 *   DS13560 5.3.20), the chip at 12 degrees above the room as an F1's is here.
 *
 * GPL-2.0-or-later, as QEMU.
 */

enum { GEN_NONE, GEN_F446, GEN_G0B1, GEN_F401 };

static int gen_family[NMCU];
static uint8_t gen_uid[NMCU][12];
static bool gen_has_uid[NMCU];
static uint8_t gen_uuid[NMCU][6];
static bool gen_has_uuid[NMCU];

/* every "family" a description may name (simchips.rs and the parts library's chip files have the same) */
static const char *const gen_known[] = {
    "gd32f303", "gd32e230", "gd32h737", "n32g455", "n32g430", "stm32f103", "rp2040", "at32f403a", "at32f415",
    "stm32f446", "stm32g0b1", "stm32f401", NULL,
};

static bool gen_hex(const char *text, uint8_t *out, int n)
{
    int i;

    if (!text || strlen(text) != (size_t)n * 2) {
        return false;
    }
    for (i = 0; i < n; i++) {
        int hi = g_ascii_xdigit_value(text[2 * i]), lo = g_ascii_xdigit_value(text[2 * i + 1]);

        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = hi << 4 | lo;
    }
    return true;
}

/* desc_load: the chip numbered n of the description; a family nobody knows, or a number that is not one, stops the start */
static void gen_desc_chip(int n, const QDict *sub, const char *path)
{
    const char *family = qdict_get_try_str(sub, "family"), *uid = qdict_get_try_str(sub, "uid");
    const char *uuid = qdict_get_try_str(sub, "canbus_uuid");
    int i;

    gen_family[n] = !g_strcmp0(family, "stm32f446") ? GEN_F446 : !g_strcmp0(family, "stm32g0b1") ? GEN_G0B1 :
                    !g_strcmp0(family, "stm32f401") ? GEN_F401 : GEN_NONE;
    for (i = 0; family && gen_known[i] && strcmp(gen_known[i], family); i++) {
    }
    if (family && !gen_known[i]) {
        error_report("desc: %s: chip \"%s\": family \"%s\" is not one this emulator knows", path,
                     qdict_get_try_str(sub, "name") ?: "mcu", family);
        exit(1);
    }
    gen_has_uid[n] = uid && *uid;
    /* (an RP2040's number is its flash chip's unique id, 8 bytes: Klipper's USB serial number for it has 16 digits) */
    if (gen_has_uid[n] && !gen_hex(uid, gen_uid[n], !g_strcmp0(family, "rp2040") ? 8 : 12)) {
        error_report("desc: %s: chip \"%s\": \"uid\" is %s hex digits, not \"%s\"", path, qdict_get_try_str(sub, "name") ?: "mcu",
                     !g_strcmp0(family, "rp2040") ? "16" : "24", uid);
        exit(1);
    }
    gen_has_uuid[n] = uuid && *uuid;
    if (gen_has_uuid[n] && !gen_hex(uuid, gen_uuid[n], 6)) {
        error_report("desc: %s: chip \"%s\": \"canbus_uuid\" is 12 hex digits, not \"%s\"", path, qdict_get_try_str(sub, "name") ?: "mcu", uuid);
        exit(1);
    }
}

/* the family's name as the description gave it (for the description read back); NULL: not one of these */
static const char *gen_family_name(int n)
{
    return gen_family[n] == GEN_F446 ? "stm32f446" : gen_family[n] == GEN_G0B1 ? "stm32g0b1" :
           gen_family[n] == GEN_F401 ? "stm32f401" : NULL;
}

/*
 * The chip's start (printer_boards.c, before the chip is made): an emulated STM32G0B1 has no
 * model yet (the STM32F401 and F446 have: stm32f4.c).  Its own number, if the description gives
 * one, where the firmware reads it.
 */
static void gen_chip_start(GD32State *mcu, int chip, bool simulated, const char *name)
{
    if (gen_family[chip] == GEN_G0B1 && !simulated) {
        error_report("chip \"%s\" (%s): there is no emulated model of this chip yet, only a simulated one - "
                     "set it to simulated (chip.%s=simulated)", name, gen_family_name(chip), name);
        exit(1);
    }
    if (gen_has_uid[chip]) {
        memcpy(mcu->uid, gen_uid[chip], 12);
    }
}

/* the input of an analogue pin (32 x converter + input), -1: none; -2: not a chip of these families */
static int gen_adc_input(int chip, int pin)
{
    static const int8_t g0[3][16] = {
        { 0, 1, 2, 3, 4, 5, 6, 7, -1, -1, -1, -1, -1, -1, -1, -1 },
        { 8, 9, 10, -1, -1, -1, -1, -1, -1, -1, 11, 15, 16, -1, -1, -1 },
        { -1, -1, -1, -1, 17, 18, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 },
    };
    static const int8_t f4_port_f[16] = { -1, -1, -1, 9, 14, 15, 4, 5, 6, 7, 8, -1, -1, -1, -1, -1 };
    int port = pin / 16, n = pin % 16;

    switch (gen_family[chip]) {
    case GEN_F446:
        if (port == 0 && n < 8) {
            return n;
        }
        if (port == 1 && n < 2) {
            return 8 + n;
        }
        if (port == 2 && n < 6) {
            return 10 + n;
        }
        return port == 5 && f4_port_f[n] >= 0 ? 2 * 32 + f4_port_f[n] : -1;
    case GEN_F401:
        /* one converter: PA0-7 0-7, PB0-1 8-9, PC0-5 10-15 (the F446's ADC1 inputs; an F401 has no port F) */
        return port == 0 && n < 8 ? n : port == 1 && n < 2 ? 8 + n : port == 2 && n < 6 ? 10 + n : -1;
    case GEN_G0B1:
        return port < 3 ? g0[port][n] : -1;
    default:
        return -2;
    }
}

/* the chip's own temperature sensor, as its converter reads it (12 bits of 3.3 V) */
static unsigned gen_sensor_reading(double celsius)
{
    double v = 0.76 + 0.0025 * (celsius - 30);

    return (unsigned)MIN(MAX(lround(v / 3.3 * 4095), 0), 4095);
}

/* the factory calibration words temperature_mcu reads (debug_read); false: not an address of these */
static bool gen_peek(int chip, uint32_t addr, int size, uint32_t *v)
{
    /* (the reading at 30 C, and at 110 C (F446) or 130 C (G0B1), each at the reference the maker calibrates at) */
    switch (gen_family[chip] == GEN_F446 || gen_family[chip] == GEN_F401 ? addr : gen_family[chip] == GEN_G0B1 ? addr | 0x80000000u : 0) {
    case 0x1FFF7A2Cu:
        *v = lround((0.76) / 3.3 * 4095);
        return true;
    case 0x1FFF7A2Eu:
        *v = lround((0.76 + 0.0025 * 80) / 3.3 * 4095);
        return true;
    case 0x1FFF75A8u | 0x80000000u:
        *v = lround((0.76) / 3.0 * 4095);
        return true;
    case 0x1FFF75CAu | 0x80000000u:
        *v = lround((0.76 + 0.0025 * 100) / 3.0 * 4095);
        return true;
    }
    (void)size;
    return false;
}

/* a chip of these families whose line to the printer is its USB port (Klipper's "USB serial": by-id or ttyACM) */
static bool gen_on_usb(int n, const QDict *sub)
{
    const char *serial = qdict_get_try_str(sub, "serial");

    return gen_family[n] && !gen_has_uuid[n] && serial &&
           (g_str_has_prefix(serial, "/dev/serial/by-id/usb-") || g_str_has_prefix(serial, "/dev/ttyACM"));
}
