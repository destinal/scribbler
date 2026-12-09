/*
 * The parts of the STM32F4 model (stm32f4.c) that are plain arithmetic on its registers, with
 * nothing of QEMU in them, so that they can be checked alone:
 *     cc -DSTM32F4_TEST -x c -o t stm32f4_parts.h -lm && ./t
 *
 * - the clock tree: what the RCC's registers make of the oscillators (RM0368 6.2, RM0390 6.2);
 * - the flash's sectors (RM0368 3.3 Table 5, RM0390 3.3 Table 4);
 * - the flash controller's programming and erasing (RM0368 3.5, RM0390 3.6): keys, LOCK, PG,
 *   SER/MER, PSIZE, the errors it says, how long it is busy (the datasheets' typical times);
 * - the independent watchdog's time (RM0368 15.3, RM0390 19.3: LSI 32 kHz, prescaler 4 << PR);
 * - an ADC conversion's time (RM0368 11.5, RM0390 13.5: sampling cycles + 12).
 * Register bits are ST's names; F401 = RM0368 (STM32F401xB/C/D/E), F446 = RM0390.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_ARM_STM32F4_PARTS_H
#define HW_ARM_STM32F4_PARTS_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define F4_HSI_HZ       16000000u
#define F4_LSI_HZ       32000u

/* RCC_CR */
#define F4_CR_HSION     (1u << 0)
#define F4_CR_HSIRDY    (1u << 1)
#define F4_CR_HSEON     (1u << 16)
#define F4_CR_HSERDY    (1u << 17)
#define F4_CR_HSEBYP    (1u << 18)
#define F4_CR_PLLON     (1u << 24)
#define F4_CR_PLLRDY    (1u << 25)
#define F4_CR_PLLI2SON  (1u << 26)
#define F4_CR_PLLI2SRDY (1u << 27)
#define F4_CR_PLLSAION  (1u << 28)
#define F4_CR_PLLSAIRDY (1u << 29)

typedef struct F4Clocks {
    uint32_t sys, hclk, pclk1, pclk2;   /* Hz */
    uint32_t tim1, tim2;                /* the timers' clocks on APB1 and APB2 */
} F4Clocks;

/*
 * The PLL's P output from its configuration word and its source; 0 if the configuration is
 * one the chip does not run (M below 2, N out of range: the PLL would not lock).
 */
static inline uint32_t f4_pll_p_hz(uint32_t pllcfgr, uint32_t hse_hz)
{
    uint32_t m = pllcfgr & 0x3f, n = pllcfgr >> 6 & 0x1ff, p = ((pllcfgr >> 16 & 3) + 1) * 2;
    uint64_t in = pllcfgr & (1u << 22) ? hse_hz : F4_HSI_HZ;

    if (m < 2 || n < 50 || n > 432 || !in) {
        return 0;
    }
    return (uint32_t)(in * n / m / p);
}

/* the sources of the system clock (CFGR SW): HSI, HSE, PLL (P), and on an F446 PLL's R */
static inline uint32_t f4_source_hz(int variant, unsigned sw, uint32_t pllcfgr, uint32_t hse_hz)
{
    switch (sw & 3) {
    case 0: return F4_HSI_HZ;
    case 1: return hse_hz;
    case 2: return f4_pll_p_hz(pllcfgr, hse_hz);
    default:
        if (variant == 446) {
            uint32_t m = pllcfgr & 0x3f, n = pllcfgr >> 6 & 0x1ff, r = pllcfgr >> 28 & 7;
            uint64_t in = pllcfgr & (1u << 22) ? hse_hz : F4_HSI_HZ;

            return m >= 2 && r >= 2 && n >= 50 && n <= 432 && in ? (uint32_t)(in * n / m / r) : 0;
        }
        return 0;
    }
}

/* whether a source of the system clock is ready now (CR's ready bits) */
static inline bool f4_source_ready(unsigned sw, uint32_t cr)
{
    switch (sw & 3) {
    case 0: return cr & F4_CR_HSIRDY;
    case 1: return cr & F4_CR_HSERDY;
    default: return cr & F4_CR_PLLRDY;
    }
}

/* the clocks the switch in use (CFGR SWS) and the prescalers give */
static inline F4Clocks f4_clocks(int variant, uint32_t cfgr, uint32_t pllcfgr, uint32_t hse_hz)
{
    static const uint16_t ahb_div[8] = { 2, 4, 8, 16, 64, 128, 256, 512 };
    F4Clocks c;
    unsigned hpre = cfgr >> 4 & 15, p1 = cfgr >> 10 & 7, p2 = cfgr >> 13 & 7;

    c.sys = f4_source_hz(variant, cfgr >> 2 & 3, pllcfgr, hse_hz);
    c.hclk = hpre & 8 ? c.sys / ahb_div[hpre & 7] : c.sys;
    c.pclk1 = p1 & 4 ? c.hclk >> ((p1 & 3) + 1) : c.hclk;
    c.pclk2 = p2 & 4 ? c.hclk >> ((p2 & 3) + 1) : c.hclk;
    /* a timer on a divided bus counts at twice the bus's clock (TIMPRE of the F446's DCKCFGR is not modelled) */
    c.tim1 = p1 & 4 ? c.pclk1 * 2 : c.pclk1;
    c.tim2 = p2 & 4 ? c.pclk2 * 2 : c.pclk2;
    return c;
}

/* ---- the flash ---- */

/* sector `n` of a chip with `size` bytes of flash: its offset and size; false: no such sector */
static inline bool f4_sector(uint32_t size, unsigned n, uint32_t *off, uint32_t *len)
{
    if (n < 4) {
        *off = n * 0x4000;
        *len = 0x4000;
    } else if (n == 4) {
        *off = 0x10000;
        *len = 0x10000;
    } else {
        *off = 0x20000 * (n - 4);
        *len = 0x20000;
    }
    return *off + *len <= size;
}

#define F4_FLASH_KEY1   0x45670123u
#define F4_FLASH_KEY2   0xcdef89abu
/* FLASH_SR */
#define F4_SR_EOP       (1u << 0)
#define F4_SR_OPERR     (1u << 1)
#define F4_SR_WRPERR    (1u << 4)
#define F4_SR_PGAERR    (1u << 5)
#define F4_SR_PGPERR    (1u << 6)
#define F4_SR_PGSERR    (1u << 7)
#define F4_SR_BSY       (1u << 16)
#define F4_SR_ERRORS    (F4_SR_OPERR | F4_SR_WRPERR | F4_SR_PGAERR | F4_SR_PGPERR | F4_SR_PGSERR)
/* FLASH_CR */
#define F4_FCR_PG       (1u << 0)
#define F4_FCR_SER      (1u << 1)
#define F4_FCR_MER      (1u << 2)
#define F4_FCR_STRT     (1u << 16)
#define F4_FCR_EOPIE    (1u << 24)
#define F4_FCR_LOCK     (1u << 31)

/*
 * The flash controller.  Its times are the datasheets' typical ones at 32-bit parallelism
 * (DS9716 6.3.11, DS10693 6.3.12): a word 16 us, a 16 KiB sector 250 ms, 64 KiB 550 ms,
 * 128 KiB 1 s, the whole chip 8 s.  Each byte, half word or word is written as soon as it is
 * asked for, and BSY stays for that long after; NOT modelled: that the real chip holds the bus
 * (and so the processor) while it is busy, and EOP coming at the end instead of at once.
 */
typedef struct F4Flash {
    uint8_t *mem;               /* the flash's bytes */
    uint32_t size;
    uint32_t acr, sr, cr, optcr;
    int keys;                   /* how far through the key sequence KEYR is: 0, 1; LOCK clear once both came */
    int opt_keys;
    int64_t busy_until;         /* in ns of the chip's time; BSY reads set until then */
} F4Flash;

static inline void f4_flash_reset(F4Flash *f)
{
    f->acr = 0;
    f->sr = 0;
    f->cr = F4_FCR_LOCK;
    f->optcr = 0x0fffaaed;
    f->keys = f->opt_keys = 0;
    f->busy_until = 0;
}

static inline bool f4_flash_busy(const F4Flash *f, int64_t now)
{
    return now < f->busy_until;
}

static inline uint32_t f4_flash_sr(const F4Flash *f, int64_t now)
{
    return (f->sr & ~F4_SR_BSY) | (f4_flash_busy(f, now) ? F4_SR_BSY : 0);
}

static inline void f4_flash_keyr(F4Flash *f, uint32_t v)
{
    if (!(f->cr & F4_FCR_LOCK)) {
        return;
    }
    if (f->keys == 0 && v == F4_FLASH_KEY1) {
        f->keys = 1;
    } else if (f->keys == 1 && v == F4_FLASH_KEY2) {
        f->keys = 0;
        f->cr &= ~F4_FCR_LOCK;
    } else {
        /* a wrong key locks the controller until the next reset: a bus error on the real chip; here it stays locked */
        f->keys = 2;
    }
}

/* CR written: an erase is started by STRT; true when the flash changed */
static inline bool f4_flash_cr(F4Flash *f, uint32_t v, int64_t now, uint32_t *lo, uint32_t *hi)
{
    if (f->cr & F4_FCR_LOCK) {
        return false;                   /* locked: written only by the keys */
    }
    if (f4_flash_busy(f, now)) {
        f->cr = (f->cr & ~F4_FCR_LOCK) | (v & F4_FCR_LOCK);     /* (a write while busy waits on the real chip; LOCK taken) */
        return false;
    }
    f->cr = v & 0x8301037f;             /* LOCK, ERRIE, EOPIE, STRT, PSIZE, SNB, MER, SER, PG */
    if (!(v & F4_FCR_STRT)) {
        return false;
    }
    f->cr &= ~F4_FCR_STRT;
    if (v & F4_FCR_MER) {
        memset(f->mem, 0xff, f->size);
        *lo = 0;
        *hi = f->size;
        f->busy_until = now + 8000000000LL;
    } else if (v & F4_FCR_SER) {
        uint32_t off, len;

        if (!f4_sector(f->size, v >> 3 & 15, &off, &len)) {
            f->sr |= F4_SR_WRPERR;      /* (a sector this chip does not have: not said in the manual; taken as protected) */
            return false;
        }
        memset(f->mem + off, 0xff, len);
        *lo = off;
        *hi = off + len;
        f->busy_until = now + (len == 0x4000 ? 250000000LL : len == 0x10000 ? 550000000LL : 1000000000LL);
    } else {
        return false;
    }
    f->sr |= F4_SR_EOP & ((f->cr & F4_FCR_EOPIE) ? ~0u : 0);
    return true;
}

/*
 * A write into the flash's address range at `off`, `size` bytes: programmed if PG is set and the
 * controller unlocked (only bits that are 1 can become 0); an error flag otherwise.  True when
 * the flash changed.
 */
static inline bool f4_flash_write(F4Flash *f, uint32_t off, uint64_t val, unsigned size, int64_t now)
{
    unsigned psize = 1u << (f->cr >> 8 & 3), i;

    if ((f->cr & F4_FCR_LOCK) || !(f->cr & F4_FCR_PG)) {
        f->sr |= F4_SR_PGSERR;          /* a write without the programming sequence */
        return false;
    }
    if (size != psize && !(psize == 8 && size == 4)) {
        f->sr |= F4_SR_PGPERR;          /* not of the parallelism PSIZE says */
        return false;
    }
    if (off % size || off + size > f->size) {
        f->sr |= F4_SR_PGAERR;
        return false;
    }
    for (i = 0; i < size; i++) {
        f->mem[off + i] &= (uint8_t)(val >> (8 * i));
    }
    f->busy_until = now + 16000;
    if (f->cr & F4_FCR_EOPIE) {
        f->sr |= F4_SR_EOP;
    }
    return true;
}

/* ---- the independent watchdog ---- */

/* from a reload (KR 0xAAAA) or its start (0xCCCC) to the reset, in ns */
static inline int64_t f4_iwdg_ns(uint32_t pr, uint32_t rlr)
{
    unsigned div = 4u << (pr > 6 ? 6 : pr);

    return (int64_t)((rlr & 0xfff) + 1) * div * 1000000000LL / F4_LSI_HZ;
}

/* ---- the converters ---- */

/* a conversion of `channel` with the sampling times SMPR1/SMPR2 say: its cycles of ADCCLK (12-bit resolution) */
static inline unsigned f4_adc_cycles(uint32_t smpr1, uint32_t smpr2, unsigned channel, unsigned res)
{
    static const uint16_t smp[8] = { 3, 15, 28, 56, 84, 112, 144, 480 };
    unsigned code = channel < 10 ? smpr2 >> (3 * channel) & 7 : smpr1 >> (3 * (channel - 10)) & 7;

    return smp[code] + 12 - 2 * (res & 3);      /* RES: 12, 10, 8, 6 bits take 12, 10, 8, 6 cycles */
}

#ifdef STM32F4_TEST
#include <stdio.h>
#include <stdlib.h>

static int checks, failed;

#define CHECK(cond) do { checks++; if (!(cond)) { failed++; printf("FAILED line %d: %s\n", __LINE__, #cond); } } while (0)

int main(void)
{
    F4Clocks c;
    F4Flash f;
    uint8_t mem[256 * 1024];
    uint32_t off, len, lo = 0, hi = 0;

    /* Klipper's F401 at 84 MHz from an 8 MHz crystal: M = 4, N = 168, P = 4, Q = 7; APB1, APB2 at /2 */
    uint32_t pll401 = (1u << 22) | 4 | 168 << 6 | 1 << 16 | 7 << 24;
    c = f4_clocks(401, 2 << 2 | 4 << 10 | 4 << 13, pll401, 8000000);
    CHECK(c.sys == 84000000 && c.hclk == 84000000 && c.pclk1 == 42000000 && c.pclk2 == 42000000);
    CHECK(c.tim1 == 84000000 && c.tim2 == 84000000);
    /* Klipper's USART1 divider for 500000 baud at 42 MHz: 84 -> BRR 5 << 4 | 4 */
    CHECK((42000000 + 250000) / 500000 == 84);
    /* the same build with a 12 MHz crystal on the board: a slower chip (M = 4 assumed 8 MHz) */
    c = f4_clocks(401, 2 << 2 | 4 << 10 | 4 << 13, pll401, 12000000);
    CHECK(c.sys == 126000000);
    /* Klipper's F446 at 180 MHz from a 12 MHz crystal: M = 6, N = 180, P = 2; APB1, APB2 at /4 */
    uint32_t pll446 = (1u << 22) | 6 | 180 << 6 | 0 << 16 | 7 << 24 | 6u << 28;
    c = f4_clocks(446, 2 << 2 | 5 << 10 | 5 << 13, pll446, 12000000);
    CHECK(c.sys == 180000000 && c.pclk1 == 45000000 && c.pclk2 == 45000000 && c.tim1 == 90000000);
    /* after reset: HSI, no prescaler */
    c = f4_clocks(401, 0, 0x24003010, 8000000);
    CHECK(c.sys == F4_HSI_HZ && c.pclk2 == F4_HSI_HZ && c.tim1 == F4_HSI_HZ);
    /* a PLL that does not run (M = 0, N too small) gives nothing */
    CHECK(f4_pll_p_hz(0, 8000000) == 0 && f4_pll_p_hz(4 | 10 << 6, 8000000) == 0);
    /* HSE as the source with no crystal: none */
    CHECK(f4_source_hz(401, 1, 0, 0) == 0 && !f4_source_ready(1, F4_CR_HSIRDY));
    /* AHB at /2 halves everything below it */
    c = f4_clocks(401, 2 << 2 | 8 << 4, pll401, 8000000);
    CHECK(c.hclk == 42000000 && c.pclk2 == 42000000);

    /* sectors of an F401xC: 4 x 16 KiB, 64 KiB, 128 KiB; none past 256 KiB */
    CHECK(f4_sector(256 * 1024, 0, &off, &len) && off == 0 && len == 0x4000);
    CHECK(f4_sector(256 * 1024, 3, &off, &len) && off == 0xc000 && len == 0x4000);
    CHECK(f4_sector(256 * 1024, 4, &off, &len) && off == 0x10000 && len == 0x10000);
    CHECK(f4_sector(256 * 1024, 5, &off, &len) && off == 0x20000 && len == 0x20000);
    CHECK(!f4_sector(256 * 1024, 6, &off, &len));
    /* an F446xE's 512 KiB: sector 7 is the last */
    CHECK(f4_sector(512 * 1024, 7, &off, &len) && off == 0x60000 && len == 0x20000);
    CHECK(!f4_sector(512 * 1024, 8, &off, &len));

    /* the controller: locked after reset; writes refused; the keys in the wrong order keep it locked */
    memset(mem, 0x5a, sizeof(mem));
    f.mem = mem;
    f.size = sizeof(mem);
    f4_flash_reset(&f);
    CHECK(f.cr & F4_FCR_LOCK);
    CHECK(!f4_flash_cr(&f, F4_FCR_SER | 2 << 3 | F4_FCR_STRT, 0, &lo, &hi) && mem[0x8000] == 0x5a);
    f4_flash_keyr(&f, F4_FLASH_KEY2);
    f4_flash_keyr(&f, F4_FLASH_KEY1);
    CHECK(f.cr & F4_FCR_LOCK);
    f4_flash_reset(&f);
    f4_flash_keyr(&f, F4_FLASH_KEY1);
    f4_flash_keyr(&f, F4_FLASH_KEY2);
    CHECK(!(f.cr & F4_FCR_LOCK));
    /* erase sector 2 (0x8000-0xbfff): busy 250 ms, the rest untouched */
    CHECK(f4_flash_cr(&f, F4_FCR_SER | 2 << 3 | 2 << 8 | F4_FCR_STRT, 1000, &lo, &hi) && lo == 0x8000 && hi == 0xc000);
    CHECK(mem[0x8000] == 0xff && mem[0xbfff] == 0xff && mem[0x7fff] == 0x5a && mem[0xc000] == 0x5a);
    CHECK(f4_flash_sr(&f, 1000 + 249999999) & F4_SR_BSY);
    CHECK(!(f4_flash_sr(&f, 1000 + 250000000) & F4_SR_BSY));
    /* program a word (PSIZE 2 = 32 bits): bits only cleared; a half word with PSIZE 32: PGPERR */
    f4_flash_cr(&f, F4_FCR_PG | 2 << 8, 300000000, &lo, &hi);
    CHECK(f4_flash_write(&f, 0x8000, 0x12345678, 4, 300000000) && mem[0x8000] == 0x78 && mem[0x8003] == 0x12);
    CHECK(f4_flash_sr(&f, 300000000 + 15999) & F4_SR_BSY);
    CHECK(f4_flash_write(&f, 0x8000, 0xffffff00, 4, 400000000) && mem[0x8000] == 0x00 && mem[0x8001] == 0x56);
    CHECK(!f4_flash_write(&f, 0x8004, 0x1234, 2, 400000000) && (f.sr & F4_SR_PGPERR));
    CHECK(!f4_flash_write(&f, 0x8006, 0x12345678, 4, 400000000) && (f.sr & F4_SR_PGAERR));
    /* without PG: a sequence error */
    f.sr = 0;
    f4_flash_cr(&f, 2 << 8, 500000000, &lo, &hi);
    CHECK(!f4_flash_write(&f, 0x8008, 0, 4, 500000000) && (f.sr & F4_SR_PGSERR));
    /* a sector the chip does not have */
    CHECK(!f4_flash_cr(&f, F4_FCR_SER | 9 << 3 | F4_FCR_STRT, 600000000, &lo, &hi) && (f.sr & F4_SR_WRPERR));
    /* locked again by LOCK */
    f4_flash_cr(&f, F4_FCR_LOCK, 700000000, &lo, &hi);
    CHECK(f.cr & F4_FCR_LOCK);

    /* Klipper's watchdog: PR 0, RLR 0xfff -> 4096 x 4 / 32 kHz = 512 ms */
    CHECK(f4_iwdg_ns(0, 0xfff) == 512000000);
    CHECK(f4_iwdg_ns(6, 0xfff) == 32768000000LL && f4_iwdg_ns(7, 0) == f4_iwdg_ns(6, 0));

    /* Klipper's sampling time (code 4 on every input: 84 cycles) + 12 at 12 bits */
    CHECK(f4_adc_cycles(0x4924924, 0x24924924, 0, 0) == 96);
    CHECK(f4_adc_cycles(0x4924924, 0x24924924, 18, 0) == 96);
    CHECK(f4_adc_cycles(0, 7u << 27, 9, 0) == 492 && f4_adc_cycles(7u << 24, 0, 18, 3) == 486);

    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
#endif

#endif
