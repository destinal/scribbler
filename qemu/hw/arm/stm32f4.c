/*
 * ST STM32F401 (Cortex-M4F, up to 84 MHz) and STM32F446 (Cortex-M4F, up to 180 MHz), as far as
 * Klipper's STM32F4 builds use them: the QIDI Plus 4's mainboard chip ("U_1": Klipper's
 * stm32f401xc build; QIDI's community calls the part an STM32F402) and the BigTreeTech
 * Octopus's F446.  What they share with the GD32 chips is gd32f303.c's: SysTick and the cycle
 * counter Klipper keeps time with, the ports (the F0/E230 register layout is the F4's), USART1,
 * EXTI.  Register layouts and reset values: RM0368 (STM32F401xB/C/D/E) and RM0390 (STM32F446xx);
 * times: the datasheets DS9716 and DS10693; what Klipper does with them: its src/stm32
 * (stm32f4.c, adc.c, serial.c, gpioperiph.c, spi.c, hard_pwm.c, watchdog.c, dfu_reboot.c) and
 * src/generic/armcm_timer.c.
 *
 * Modelled (firmware can see it):
 * - The memory: flash (F401xC 256 KiB, F446xE 512 KiB) at 0x08000000 and, booting from it, at
 *   0; RAM (64 KiB, 128 KiB) at 0x20000000; the F446's 4 KiB backup RAM; the system memory's
 *   words: the 96-bit number at 0x1FFF7A10, the flash size at 0x1FFF7A22, the temperature
 *   sensor's calibration at 0x1FFF7A2C/2E (where the F446's datasheet has them; the F401's
 *   reference manual has none - the same words are put there, as the simulated chip does);
 *   the option bytes at 0x1FFFC000 (their factory values); DBGMCU's ID (0x423 an F401xB/C,
 *   0x421 an F446, revision A).
 * - RCC: the oscillators (HSI 16 MHz, the board's crystal - none fitted: HSE never ready - the
 *   PLL from its M, N, P (and the F446's R)), the system clock switch, the bus prescalers; the
 *   processor, SysTick and the cycle counter run at the clock the registers give, USART1 at
 *   APB2's, the timers at theirs (doubled on a divided bus), the converters at APB2's / ADCPRE.
 *   Every oscillator and PLL is ready as soon as it is switched on (a real one takes from
 *   microseconds to milliseconds: no firmware here looks).  The clock enables: a peripheral
 *   whose enable bit is clear reads 0 and ignores writes, as on the chip; the reset pulses
 *   (APB1RSTR, APB2RSTR, AHB1RSTR) reset the peripherals modelled here.  The reset flags in CSR
 *   (power-on, pin, software, watchdog), cleared by RMVF.
 * - FLASH: ACR as written (its wait states have no effect: the emulator's instructions take no
 *   time of their own); the controller (stm32f4_parts.h): keys, LOCK, sector and mass erase,
 *   programming at PSIZE, the error flags, BSY for the datasheet's times.  What is written is
 *   the chip's for as long as its emulator runs: not kept in a file.
 * - PWR: the F446's over-drive and its ready flags (Klipper waits for them), VOSRDY.
 * - GPIO A-E and H (F401), A-H (F446): MODER, OTYPER, PUPDR, IDR, ODR, BSRR as gd32f303.c's
 *   E230 ports; OSPEEDR, LCKR, AFRL/AFRH kept (a pin in alternate function mode is not driven by
 *   the port: what drives it is its peripheral's business).  The reset values of port A
 *   (PA13-15 the debug port) and B (PB3-4).
 * - USART1 (gd32f303.c's), interrupt 37: Klipper's line on PA9/PA10.  USART2, USART6 (and the
 *   F446's USART3, UART4, UART5): their registers, nothing on their lines.
 * - SPI1-SPI3 (and the F446's SPI4) as masters: a frame written goes to the board's device
 *   on that bus (the one whose select line is low) at once; RXNE, TXE and BSY come at the
 *   times the clock divider gives; OVR.  Interrupts and DMA of SPI are not modelled.
 * - ADC1 (F446: ADC2, ADC3), single conversions started by software: the input the first slot
 *   of the regular sequence names, read from the board at the start, EOC after the sampling
 *   time + 12 ADC clocks; resolution and alignment; the EOC interrupt (18).  The internal
 *   inputs: 17 the reference (1.21 V of 3.3 V), 18 the temperature sensor (the board's
 *   reading, TSVREFE on) or VBAT / 4 (VBATE).  Not modelled: scan, continuous and
 *   discontinuous modes, injected conversions, the watchdog thresholds, DMA, the external
 *   triggers.
 * - TIM1-TIM5, TIM9-TIM11 (F446 also TIM6-8, TIM12-14): up-counters (TIM2, TIM5 32-bit) that
 *   raise the update flag and its interrupt.  Not modelled: compare/capture flags and outputs
 *   (so hardware PWM drives no pin), counting down or centred, one-pulse, preloads, slave modes.
 * - IWDG: started by 0xCCCC, fed by 0xAAAA; when its count runs out the chip resets
 *   (reset_why "watchdog") - Klipper feeds it from its main loop.  LSI at 32 kHz.
 * - SYSCFG's EXTICR and gd32f303.c's EXTI (lines 0-15 from the pins; interrupts 6-10, 23, 40).
 * - RTC's backup registers: kept through every reset (the backup domain).
 * - USB OTG_FS (0x50000000, interrupt 67), where the board has the chip's USB port on a cable
 *   (the Octopus's line to its computer): at32.c's model of the same Synopsys controller (the
 *   AT32F415's), in device mode as Klipper's usbotg.c drives it; what it leaves out is said
 *   there.  Its clock enable (AHB2ENR) is not looked at.
 * Everything else the firmware writes reads back as written (DMA, I2C, the RTC itself, WWDG,
 * CRC, SDIO, OTG_HS, ...); a first access to such a register is reported with -d unimp, once.
 *
 * The boot loader in front of the program (the Plus 4's: QIDI's hid-flash speaks to it; an
 * Octopus's: BTT's 32 KiB one) is in no file of ours and not run: the chip starts the program
 * as such a loader does, the processor's vector table at the program's (stm32f4_load()).
 * The loader's own ways (an update from the host, BKP4R's HID magic) are not modelled.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "system/runstate.h"
#include "system/cpu-timers.h"
#include "hw/core/cpu.h"
#include "target/arm/cpu.h"
#include "stm32f4.h"
#include "stm32f4_parts.h"

#define FLASH_BASE      0x08000000
#define SRAM_BASE       0x20000000
#define PERIPH_BASE     0x40000000
#define PERIPH_SIZE     0x00080000
#define SYS_BASE        0x1fff0000          /* system memory, OTP, the device's words */
#define SYS_SIZE        0x8000
#define OPT_BASE        0x1fffc000
#define DBGMCU_BASE     0xe0042000

/* pages of the peripheral area, from PERIPH_BASE (RM0368 2.3, RM0390 2.2.2) */
#define RTC_P           0x02800
#define IWDG_P          0x03000
#define SPI2_P          0x03800
#define SPI3_P          0x03c00
#define USART2_P        0x04400
#define USART3_P        0x04800
#define UART4_P         0x04c00
#define UART5_P         0x05000
#define PWR_P           0x07000
#define USART1_P        0x11000
#define USART6_P        0x11400
#define ADC_P           0x12000             /* ADC1 +0, ADC2 +0x100, ADC3 +0x200, common +0x300 */
#define SPI1_P          0x13000
#define SPI4_P          0x13400
#define SYSCFG_P        0x13800
#define EXTI_P          0x13c00
#define GPIOA_P         0x20000             /* A to H, 0x400 each */
#define RCC_P           0x23800
#define FLASH_P         0x23c00
#define BKPSRAM_P       0x24000
#define DMA1_P          0x26000
#define DMA2_P          0x26400

#define APB2_P          0x10000
#define AHB1_P          0x20000

/* RCC registers (word index) */
#define RCC_CR          (0x00 / 4)
#define RCC_PLLCFGR     (0x04 / 4)
#define RCC_CFGR        (0x08 / 4)
#define RCC_CIR         (0x0c / 4)
#define RCC_AHB1RSTR    (0x10 / 4)
#define RCC_APB1RSTR    (0x20 / 4)
#define RCC_APB2RSTR    (0x24 / 4)
#define RCC_AHB1ENR     (0x30 / 4)
#define RCC_APB1ENR     (0x40 / 4)
#define RCC_APB2ENR     (0x44 / 4)
#define RCC_BDCR        (0x70 / 4)
#define RCC_CSR         (0x74 / 4)
#define RCC_PLLI2SCFGR  (0x84 / 4)
#define RCC_PLLSAICFGR  (0x88 / 4)

#define CSR_LSION       (1u << 0)
#define CSR_RMVF        (1u << 24)
#define CSR_BORRSTF     (1u << 25)
#define CSR_PINRSTF     (1u << 26)
#define CSR_PORRSTF     (1u << 27)
#define CSR_SFTRSTF     (1u << 28)
#define CSR_IWDGRSTF    (1u << 29)

#define ADC_IRQ         18

enum { NTIM = 15 };                         /* TIM1 to TIM14 by their numbers */
enum { NSPI = 5 };                          /* SPI1 to SPI4 by their numbers */
enum { NUART = 5 };                         /* USART2, USART3, UART4, UART5, USART6: registers only */

typedef struct Stm32F4 Stm32F4;

typedef struct F4Tim {
    Stm32F4 *f;
    int n;                                  /* its number: TIM1 ... TIM14; 0: not on this chip */
    bool wide, apb2;
    uint32_t reg[0x54 / 4];
    int64_t t0;                             /* when the count was 0, in the machine's time */
    QEMUTimer *timer;
    int irqn;
} F4Tim;

typedef struct F4Spi {
    uint32_t cr1, cr2, sr, crcpr, i2scfgr, i2spr;
    uint16_t rx;                            /* the frame in the receive buffer (RXNE) */
    uint16_t next_rx[2];                    /* frames under way: what comes back, and when it is in */
    int64_t next_at[2];
    int nnext;
    int64_t start_last;                     /* when the last frame written leaves the transmit buffer */
    int64_t busy_until;
} F4Spi;

typedef struct F4Adc {
    uint32_t sr, cr1, cr2, smpr1, smpr2, htr, ltr, sqr[3], jsqr, jofr[4], dr;
    uint16_t value;                         /* the conversion under way's result */
    int64_t done_at;                        /* when it is done; 0: none under way */
} F4Adc;

struct Stm32F4 {
    GD32State *chip;
    int variant;                            /* STM32F4_F401, STM32F4_F446 */
    uint32_t crystal;                       /* the board's HSE crystal, Hz (0: none) */
    uint32_t flash_size, sram_size;
    MemoryRegion io, sys, opt, dbgmcu, bkpsram;
    uint32_t rcc[0xa0 / 4];
    F4Flash fl;
    uint32_t pwr_cr, pwr_csr;
    uint32_t iwdg_pr, iwdg_rlr;
    bool iwdg_access, iwdg_on;
    QEMUTimer *iwdg_timer;
    uint32_t bkp[20];                       /* RTC_BKP0R..19R: the backup domain's, kept through resets */
    uint32_t syscfg_cmpcr;
    uint32_t ospeedr[8], lckr[8], afr[8][2];
    F4Tim tim[NTIM];
    F4Spi spi[NSPI];
    F4Adc adc[3];
    uint32_t adc_ccr;
    QEMUTimer *adc_timer;
    qemu_irq adc_irq;
    uint32_t uart[NUART][0x1c / 4];
    uint32_t dbg_cr, dbg_apb1, dbg_apb2;
    struct Otg *otg;                        /* OTG_FS, where the board has a USB cable on it (stm32f4_usb()) */
    F4Clocks clk;
    uint32_t keep[PERIPH_SIZE / 4];         /* registers that are kept, nothing more */
    uint8_t told[PERIPH_SIZE / 4];
};

static int64_t f4_now(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static void f4_told(Stm32F4 *f, hwaddr addr, bool write, uint32_t val)
{
    if (!f->told[addr / 4]) {
        f->told[addr / 4] = 1;
        qemu_log_mask(LOG_UNIMP, "stm32f%d: %s %08x (kept)%s%08x\n", f->variant, write ? "write" : "read ",
                      (unsigned)(PERIPH_BASE + addr), write ? " = " : "", write ? val : 0);
    }
}

/* ---- the clocks ---- */

static void f4_tim_rebase(Stm32F4 *f);

/* the ready flags of RCC_CR: each oscillator as soon as it is on (HSE only with a crystal or a clock fed in), the PLL with a source and a configuration it runs on */
static uint32_t f4_rcc_cr(Stm32F4 *f)
{
    uint32_t cr = f->rcc[RCC_CR] & ~(F4_CR_HSIRDY | F4_CR_HSERDY | F4_CR_PLLRDY | F4_CR_PLLI2SRDY | F4_CR_PLLSAIRDY);
    uint32_t pll = f->rcc[RCC_PLLCFGR];

    if (cr & F4_CR_HSION) {
        cr |= F4_CR_HSIRDY;
    }
    if ((cr & F4_CR_HSEON) && f->crystal) {
        cr |= F4_CR_HSERDY;
    }
    if ((cr & F4_CR_PLLON) && f4_pll_p_hz(pll, f->crystal) && ((pll & (1u << 22)) ? (cr & F4_CR_HSERDY) : (cr & F4_CR_HSIRDY))) {
        cr |= F4_CR_PLLRDY;
    }
    if (cr & F4_CR_PLLI2SON) {
        cr |= F4_CR_PLLI2SRDY;
    }
    if (f->variant == STM32F4_F446 && (cr & F4_CR_PLLSAION)) {
        cr |= F4_CR_PLLSAIRDY;
    }
    return cr;
}

/* the registers changed: the clocks they give now, for the processor (gd32_set_hz()), USART1 and the timers */
static void f4_clocks_changed(Stm32F4 *f)
{
    GD32State *s = f->chip;
    F4Clocks c = f4_clocks(f->variant, f->rcc[RCC_CFGR], f->rcc[RCC_PLLCFGR], f->crystal);

    if (!c.hclk) {
        c = f4_clocks(f->variant, 0, 0, 0);     /* (cannot be: the switch only takes a source that runs) */
    }
    if (c.tim1 != f->clk.tim1 || c.tim2 != f->clk.tim2) {
        f4_tim_rebase(f);
    }
    f->clk = c;
    s->us_clk = c.pclk2;                        /* USART1 is on APB2 */
    gd32_set_hz(s, c.hclk);
}

uint32_t stm32f4_cpu_hz(GD32State *s)
{
    return s->f4->clk.hclk;
}

/* whether the peripheral at `page` has its clock (a peripheral without one: reads 0, writes are lost) */
static bool f4_clocked(Stm32F4 *f, unsigned page, unsigned reg)
{
    if (page < APB2_P) {
        unsigned bit = page / 0x400;

        /* (RTC and IWDG have no enable bit: they run from the backup domain and LSI) */
        return page == RTC_P || page == IWDG_P || (f->rcc[RCC_APB1ENR] >> bit & 1);
    }
    if (page < AHB1_P) {
        unsigned bit = (page - APB2_P) / 0x400;

        if (page == ADC_P) {
            /* ADC1, 2, 3 at +0, +0x100, +0x200 (bits 8, 9, 10); their common registers with any of them */
            return reg >= 0x300 ? (f->rcc[RCC_APB2ENR] & 0x700) != 0 : f->rcc[RCC_APB2ENR] >> (8 + reg / 0x100) & 1;
        }
        return page == EXTI_P || (f->rcc[RCC_APB2ENR] >> bit & 1);
    }
    if (page < GPIOA_P + 8 * 0x400) {
        return f->rcc[RCC_AHB1ENR] >> ((page - GPIOA_P) / 0x400) & 1;
    }
    if (page == DMA1_P || page == DMA2_P) {
        return f->rcc[RCC_AHB1ENR] >> (page == DMA1_P ? 21 : 22) & 1;
    }
    return true;
}

/* ---- the timers ---- */

static uint32_t f4_tim_hz(F4Tim *t)
{
    return t->apb2 ? t->f->clk.tim2 : t->f->clk.tim1;
}

#define T_CR1   (0x00 / 4)
#define T_DIER  (0x0c / 4)
#define T_SR    (0x10 / 4)
#define T_EGR   (0x14 / 4)
#define T_CNT   (0x24 / 4)
#define T_PSC   (0x28 / 4)
#define T_ARR   (0x2c / 4)

static int64_t f4_tim_tick_ns(F4Tim *t)
{
    return MAX(1, (int64_t)((t->reg[T_PSC] & 0xffff) + 1) * NANOSECONDS_PER_SECOND / MAX(f4_tim_hz(t), 1));
}

static uint64_t f4_tim_top(F4Tim *t)
{
    return (uint64_t)(t->wide ? t->reg[T_ARR] : t->reg[T_ARR] & 0xffff) + 1;
}

static int64_t f4_tim_period_ns(F4Tim *t)
{
    return MAX(f4_tim_tick_ns(t) * (int64_t)f4_tim_top(t), 500);
}

static uint32_t f4_tim_count(F4Tim *t)
{
    if (!(t->reg[T_CR1] & 1)) {
        return t->reg[T_CNT];
    }
    return (uint64_t)((f4_now() - t->t0) / f4_tim_tick_ns(t)) % f4_tim_top(t);
}

static void f4_tim_irq(F4Tim *t)
{
    Stm32F4 *f = t->f;
    GD32State *s = f->chip;
    int i, level = 0;

    if (t->irqn < 0) {
        return;
    }
    /* a line some timers share (TIM1's update and TIM10's): any of them */
    for (i = 1; i < NTIM; i++) {
        F4Tim *o = &f->tim[i];

        if (o->n && o->irqn == t->irqn) {
            level |= (o->reg[T_SR] & o->reg[T_DIER] & 1) != 0;
        }
    }
    qemu_set_irq(qdev_get_gpio_in(DEVICE(&s->armv7m), t->irqn), level);
}

static void f4_tim_arm(F4Tim *t)
{
    if ((t->reg[T_CR1] & 1) && (t->reg[T_DIER] & 1)) {
        int64_t now = f4_now(), period = f4_tim_period_ns(t);

        if (now >= t->t0 + period) {
            t->t0 += (now - t->t0) / period * period;
        }
        timer_mod(t->timer, t->t0 + period);
    } else {
        timer_del(t->timer);
    }
}

static void f4_tim_expired(void *opaque)
{
    F4Tim *t = opaque;

    t->t0 += f4_tim_period_ns(t);
    t->reg[T_SR] |= 1;
    f4_tim_irq(t);
    f4_tim_arm(t);
}

/* the timers' clock is about to change: each running count is kept as it stands */
static void f4_tim_rebase(Stm32F4 *f)
{
    int i;

    for (i = 1; i < NTIM; i++) {
        if (f->tim[i].n && (f->tim[i].reg[T_CR1] & 1)) {
            f->tim[i].reg[T_CNT] = f4_tim_count(&f->tim[i]);
            f->tim[i].reg[T_CR1] &= ~1;
            f->tim[i].reg[T_CR1] |= 0x80000000u;    /* (marked: started again below) */
        }
    }
}

static void f4_tim_restart(Stm32F4 *f)
{
    int i;

    for (i = 1; i < NTIM; i++) {
        F4Tim *t = &f->tim[i];

        if (t->n && (t->reg[T_CR1] & 0x80000000u)) {
            t->reg[T_CR1] = (t->reg[T_CR1] & ~0x80000000u) | 1;
            t->t0 = f4_now() - f4_tim_tick_ns(t) * (int64_t)t->reg[T_CNT];
            f4_tim_arm(t);
        }
    }
}

static uint32_t f4_tim_read(F4Tim *t, unsigned reg)
{
    if (reg / 4 >= ARRAY_SIZE(t->reg)) {
        return 0;
    }
    if (reg / 4 == T_SR && (t->reg[T_CR1] & 1) && !(t->reg[T_DIER] & 1)) {
        int64_t now = f4_now(), period = f4_tim_period_ns(t);

        if (now >= t->t0 + period) {
            t->t0 += (now - t->t0) / period * period;   /* periods ended unwatched: the flag is up */
            t->reg[T_SR] |= 1;
        }
    }
    if (reg / 4 == T_CNT) {
        return f4_tim_count(t);
    }
    if (reg / 4 == T_EGR) {
        return 0;
    }
    return t->reg[reg / 4];
}

static void f4_tim_write(F4Tim *t, unsigned reg, uint32_t val)
{
    int64_t now = f4_now();

    if (reg / 4 >= ARRAY_SIZE(t->reg)) {
        return;
    }
    switch (reg / 4) {
    case T_CR1:
        if ((val & 1) && !(t->reg[T_CR1] & 1)) {
            t->t0 = now - f4_tim_tick_ns(t) * (int64_t)t->reg[T_CNT];
        } else if (!(val & 1) && (t->reg[T_CR1] & 1)) {
            t->reg[T_CNT] = f4_tim_count(t);
        }
        t->reg[T_CR1] = val & 0x3ff;
        break;
    case T_SR:
        t->reg[T_SR] &= val;                    /* flags are cleared by writing 0 */
        break;
    case T_EGR:
        if (val & 1) {                          /* an update by hand: the count starts anew, the flag is set */
            t->reg[T_CNT] = 0;
            t->t0 = now;
            t->reg[T_SR] |= 1;
        }
        break;
    case T_CNT:
        t->reg[T_CNT] = t->wide ? val : val & 0xffff;
        t->t0 = now - f4_tim_tick_ns(t) * (int64_t)t->reg[T_CNT];
        break;
    default:
        t->reg[reg / 4] = val;
        break;
    }
    f4_tim_irq(t);
    f4_tim_arm(t);
}

static void f4_tim_reset(F4Tim *t)
{
    if (!t->n) {
        return;
    }
    memset(t->reg, 0, sizeof(t->reg));
    t->reg[T_ARR] = t->wide ? 0xffffffff : 0xffff;
    t->t0 = f4_now();
    timer_del(t->timer);
    f4_tim_irq(t);
}

/* the timer at `page` (TIMn), or NULL */
static F4Tim *f4_tim_at(Stm32F4 *f, unsigned page)
{
    static const struct { unsigned page; int n; } at[] = {
        { 0x00000, 2 }, { 0x00400, 3 }, { 0x00800, 4 }, { 0x00c00, 5 }, { 0x01000, 6 }, { 0x01400, 7 },
        { 0x01800, 12 }, { 0x01c00, 13 }, { 0x02000, 14 }, { 0x10000, 1 }, { 0x10400, 8 },
        { 0x14000, 9 }, { 0x14400, 10 }, { 0x14800, 11 },
    };
    int i;

    for (i = 0; i < ARRAY_SIZE(at); i++) {
        if (at[i].page == page) {
            return f->tim[at[i].n].n ? &f->tim[at[i].n] : NULL;
        }
    }
    return NULL;
}

/* ---- SPI (masters) ---- */

#define SPI_CR1_MSTR    (1u << 2)
#define SPI_CR1_SPE     (1u << 6)
#define SPI_CR1_LSB     (1u << 7)
#define SPI_CR1_DFF     (1u << 11)
#define SPI_SR_RXNE     (1u << 0)
#define SPI_SR_TXE      (1u << 1)
#define SPI_SR_OVR      (1u << 6)
#define SPI_SR_BSY      (1u << 7)

static uint8_t f4_bitrev(uint8_t b)
{
    b = (b & 0xf0) >> 4 | (b & 0x0f) << 4;
    b = (b & 0xcc) >> 2 | (b & 0x33) << 2;
    return (b & 0xaa) >> 1 | (b & 0x55) << 1;
}

static int f4_spi_bus(Stm32F4 *f, unsigned page)
{
    switch (page) {
    case SPI1_P: return 1;
    case SPI2_P: return 2;
    case SPI3_P: return 3;
    case SPI4_P: return 4;
    }
    return 0;
}

/* frames whose time has come are in the receive buffer (or lost to an overrun) */
static void f4_spi_advance(F4Spi *p, int64_t now)
{
    while (p->nnext && p->next_at[0] <= now) {
        if (p->sr & SPI_SR_RXNE) {
            p->sr |= SPI_SR_OVR;                /* the one before was not read: the new one is lost */
        } else {
            p->rx = p->next_rx[0];
            p->sr |= SPI_SR_RXNE;
        }
        p->next_rx[0] = p->next_rx[1];
        p->next_at[0] = p->next_at[1];
        p->nnext--;
    }
}

static uint32_t f4_spi_read(Stm32F4 *f, F4Spi *p, unsigned reg)
{
    int64_t now = f4_now();

    f4_spi_advance(p, now);
    switch (reg) {
    case 0x00: return p->cr1;
    case 0x04: return p->cr2;
    case 0x08:
        return (p->sr & ~(SPI_SR_TXE | SPI_SR_BSY)) | (now >= p->start_last ? SPI_SR_TXE : 0) |
               (now < p->busy_until ? SPI_SR_BSY : 0);
    case 0x0c:
        p->sr &= ~SPI_SR_RXNE;
        return p->rx;
    case 0x10: return p->crcpr;
    case 0x1c: return p->i2scfgr;
    case 0x20: return p->i2spr;
    }
    return 0;
}

static void f4_spi_write(Stm32F4 *f, F4Spi *p, int bus, unsigned reg, uint32_t val)
{
    GD32State *s = f->chip;
    int64_t now = f4_now();

    f4_spi_advance(p, now);
    switch (reg) {
    case 0x00:
        p->cr1 = val & 0xffff;
        break;
    case 0x04:
        p->cr2 = val & 0xf7;
        break;
    case 0x08:
        p->sr &= ~(0x10 & ~val);                /* CRCERR is cleared by writing 0 */
        break;
    case 0x0c:
        if ((p->cr1 & (SPI_CR1_SPE | SPI_CR1_MSTR)) == (SPI_CR1_SPE | SPI_CR1_MSTR) && p->nnext < 2) {
            /* f_PCLK / 2^(BR+1) a bit; SPI1 and SPI4 are on APB2 */
            uint32_t pclk = bus == 1 || bus == 4 ? f->clk.pclk2 : f->clk.pclk1;
            int bits = p->cr1 & SPI_CR1_DFF ? 16 : 8, i;
            int64_t frame = (int64_t)bits * NANOSECONDS_PER_SECOND * (2 << (p->cr1 >> 3 & 7)) / MAX(pclk, 1);
            int64_t start = MAX(now, p->busy_until);
            uint16_t back = 0;

            for (i = bits - 8; i >= 0; i -= 8) {
                uint8_t out = val >> i, in;

                if (p->cr1 & SPI_CR1_LSB) {
                    out = f4_bitrev(out);
                }
                in = s->spi_bus_byte ? s->spi_bus_byte(s->board, bus, out) : 0xff;
                back = back << 8 | (p->cr1 & SPI_CR1_LSB ? f4_bitrev(in) : in);
            }
            p->start_last = start;
            p->busy_until = start + frame;
            p->next_rx[p->nnext] = back;
            p->next_at[p->nnext++] = p->busy_until;
        }
        break;
    case 0x10:
        p->crcpr = val & 0xffff;
        break;
    case 0x1c:
        p->i2scfgr = val & 0xfbf;
        break;
    case 0x20:
        p->i2spr = val & 0x3ff;
        break;
    }
}

static void f4_spi_reset(F4Spi *p)
{
    memset(p, 0, sizeof(*p));
    p->crcpr = 7;
    p->i2spr = 2;
}

/* ---- the converters ---- */

#define ADC_SR_EOC      (1u << 1)
#define ADC_SR_STRT     (1u << 4)
#define ADC_CR1_EOCIE   (1u << 5)
#define ADC_CR2_ADON    (1u << 0)
#define ADC_CR2_ALIGN   (1u << 11)
#define ADC_CR2_SWSTART (1u << 30)
#define ADC_CCR_VBATE   (1u << 22)
#define ADC_CCR_TSVREFE (1u << 23)

static uint32_t f4_adc_clock(Stm32F4 *f)
{
    return f->clk.pclk2 / (2 * ((f->adc_ccr >> 16 & 3) + 1));
}

/* the conversions due by now are done: EOC, the result in DR */
static void f4_adc_advance(Stm32F4 *f)
{
    int64_t now = f4_now(), next = INT64_MAX;
    int i;
    bool irq = false;

    for (i = 0; i < 3; i++) {
        F4Adc *a = &f->adc[i];

        if (a->done_at && a->done_at <= now) {
            a->done_at = 0;
            a->dr = a->value;
            a->sr |= ADC_SR_EOC;
        }
        if (a->done_at && (a->cr1 & ADC_CR1_EOCIE)) {
            next = MIN(next, a->done_at);
        }
        irq |= (a->sr & ADC_SR_EOC) && (a->cr1 & ADC_CR1_EOCIE);
    }
    qemu_set_irq(f->adc_irq, irq);
    if (next != INT64_MAX) {
        timer_mod(f->adc_timer, next);
    } else {
        timer_del(f->adc_timer);
    }
}

static void f4_adc_timer(void *opaque)
{
    f4_adc_advance(opaque);
}

/* a conversion of input `ch` of converter `unit` starts: the reading is taken now (its sampling), the result comes at its end */
static void f4_adc_start(Stm32F4 *f, int unit, F4Adc *a)
{
    GD32State *s = f->chip;
    unsigned ch = a->sqr[2] & 0x1f, res = a->cr1 >> 24 & 3;
    uint32_t v = 0, clk = f4_adc_clock(f);

    if (ch == 17) {
        v = f->adc_ccr & ADC_CCR_TSVREFE ? 1502 : 0;            /* VREFINT 1.21 V of VDDA 3.3 V */
    } else if (ch == 18 && unit == 0 && (f->adc_ccr & ADC_CCR_VBATE)) {
        v = 931;                                                /* VBAT / 4: a 3 V cell */
    } else if (ch == 18 && unit == 0) {
        v = f->adc_ccr & ADC_CCR_TSVREFE && s->adc_read ? s->adc_read(s->board, 18) : 0;
    } else if (ch < 16 && s->adc_read) {
        v = s->adc_read(s->board, unit * 32 + ch);              /* (the board numbers inputs 32 x converter + input) */
    }
    v = MIN(v, 4095u) >> (2 * res);
    a->value = a->cr2 & ADC_CR2_ALIGN ? v << (4 + 2 * res) : v;
    a->sr |= ADC_SR_STRT;
    a->sr &= ~ADC_SR_EOC;
    a->done_at = f4_now() + MAX((int64_t)f4_adc_cycles(a->smpr1, a->smpr2, ch, res) * NANOSECONDS_PER_SECOND / MAX(clk, 1), 1);
}

static uint32_t f4_adc_read(Stm32F4 *f, unsigned reg)
{
    F4Adc *a;

    f4_adc_advance(f);
    if (reg >= 0x300) {
        switch (reg) {
        case 0x300: return (f->adc[0].sr & 0x3f) | (f->adc[1].sr & 0x3f) << 8 | (f->adc[2].sr & 0x3f) << 16;
        case 0x304: return f->adc_ccr;
        }
        return 0;
    }
    if (reg / 0x100 >= (f->variant == STM32F4_F446 ? 3u : 1u)) {
        return 0;
    }
    a = &f->adc[reg / 0x100];
    switch (reg & 0xfc) {
    case 0x00: return a->sr;
    case 0x04: return a->cr1;
    case 0x08: return a->cr2;
    case 0x0c: return a->smpr1;
    case 0x10: return a->smpr2;
    case 0x14: case 0x18: case 0x1c: case 0x20: return a->jofr[((reg & 0xfc) - 0x14) / 4];
    case 0x24: return a->htr;
    case 0x28: return a->ltr;
    case 0x2c: case 0x30: case 0x34: return a->sqr[((reg & 0xfc) - 0x2c) / 4];
    case 0x38: return a->jsqr;
    case 0x4c:
        a->sr &= ~ADC_SR_EOC;
        f4_adc_advance(f);
        return a->dr;
    }
    return 0;
}

static void f4_adc_write(Stm32F4 *f, unsigned reg, uint32_t val)
{
    F4Adc *a;
    int unit = reg / 0x100;

    f4_adc_advance(f);
    if (reg >= 0x300) {
        if (reg == 0x304) {
            f->adc_ccr = val & 0x00c3ef1f;
        }
        return;
    }
    if (unit >= (f->variant == STM32F4_F446 ? 3 : 1)) {
        return;
    }
    a = &f->adc[unit];
    switch (reg & 0xfc) {
    case 0x00:
        a->sr &= val | ~0x3fu;                  /* flags are cleared by writing 0 */
        break;
    case 0x04:
        a->cr1 = val & 0x07c0ffff;
        break;
    case 0x08:
        a->cr2 = val & ~(ADC_CR2_SWSTART | (1u << 22));
        if ((val & ADC_CR2_SWSTART) && (val & ADC_CR2_ADON)) {
            f4_adc_start(f, unit, a);           /* (SWSTART reads 0 again once the conversion has started) */
        }
        break;
    case 0x0c: a->smpr1 = val & 0x07ffffff; break;
    case 0x10: a->smpr2 = val & 0x3fffffff; break;
    case 0x14: case 0x18: case 0x1c: case 0x20: a->jofr[((reg & 0xfc) - 0x14) / 4] = val & 0xfff; break;
    case 0x24: a->htr = val & 0xfff; break;
    case 0x28: a->ltr = val & 0xfff; break;
    case 0x2c: a->sqr[0] = val & 0x00ffffff; break;
    case 0x30: a->sqr[1] = val & 0x3fffffff; break;
    case 0x34: a->sqr[2] = val & 0x3fffffff; break;
    case 0x38: a->jsqr = val & 0x003fffff; break;
    }
    f4_adc_advance(f);
}

static void f4_adc_reset(Stm32F4 *f)
{
    int i;

    for (i = 0; i < 3; i++) {
        memset(&f->adc[i], 0, sizeof(f->adc[i]));
        f->adc[i].htr = 0xfff;
    }
    f->adc_ccr = 0;
    f4_adc_advance(f);
}

/* ---- the independent watchdog ---- */

static void f4_iwdg_bite(void *opaque)
{
    Stm32F4 *f = opaque;

    /*
     * The reset is the machine's, which comes when the main loop gets to it; meanwhile the
     * processor would go on running (some hundred ms of its time on a busy host).  The chip
     * resets at once: it stops here.
     */
    cpu_interrupt(CPU(f->chip->armv7m.cpu), CPU_INTERRUPT_HALT);
    gd32_reset_why(f->chip, GD32_WHY_WATCHDOG, GD32_BY_CHIP);
    qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
}

static void f4_iwdg_feed(Stm32F4 *f)
{
    timer_mod(f->iwdg_timer, f4_now() + f4_iwdg_ns(f->iwdg_pr, f->iwdg_rlr));
}

static uint32_t f4_iwdg_read(Stm32F4 *f, unsigned reg)
{
    switch (reg) {
    case 0x04: return f->iwdg_pr;
    case 0x08: return f->iwdg_rlr;
    }
    return 0;                                   /* KR reads 0; SR: no update under way */
}

static void f4_iwdg_write(Stm32F4 *f, unsigned reg, uint32_t val)
{
    switch (reg) {
    case 0x00:
        switch (val & 0xffff) {
        case 0x5555: f->iwdg_access = true; break;
        case 0xaaaa: f->iwdg_access = false; if (f->iwdg_on) { f4_iwdg_feed(f); } break;
        case 0xcccc: f->iwdg_access = false; f->iwdg_on = true; f4_iwdg_feed(f); break;
        default: f->iwdg_access = false; break;
        }
        break;
    case 0x04:
        if (f->iwdg_access) {
            f->iwdg_pr = val & 7;
        }
        break;
    case 0x08:
        if (f->iwdg_access) {
            f->iwdg_rlr = val & 0xfff;
        }
        break;
    }
}

/* ---- the ports' registers that gd32f303.c does not keep ---- */

static bool f4_port_here(Stm32F4 *f, int n)
{
    /* an F401 (64- and 100-pin packages) has ports A to E and H; an F446 A to H */
    return n < 8 && (f->variant == STM32F4_F446 || n < 5 || n == 7);
}

static uint32_t f4_gpio_read(Stm32F4 *f, int n, unsigned reg)
{
    switch (reg) {
    case 0x00: case 0x04: case 0x0c: case 0x10: case 0x14:
        return gd32_gpio_e230_read(f->chip, n, reg);
    case 0x08: return f->ospeedr[n];
    case 0x1c: return f->lckr[n];
    case 0x20: return f->afr[n][0];
    case 0x24: return f->afr[n][1];
    }
    return 0;                                   /* BSRR is write-only */
}

static void f4_gpio_write(Stm32F4 *f, int n, unsigned reg, uint32_t val)
{
    switch (reg) {
    case 0x00: case 0x04: case 0x0c: case 0x14: case 0x18:
        gd32_gpio_e230_write(f->chip, n, reg, val);
        break;
    case 0x08: f->ospeedr[n] = val; break;
    case 0x1c: f->lckr[n] = val & 0x1ffff; break;     /* (the lock itself is not modelled: kept) */
    case 0x20: f->afr[n][0] = val; break;
    case 0x24: f->afr[n][1] = val; break;
    }
}

/* ---- the peripheral area ---- */

static int f4_uart_index(Stm32F4 *f, unsigned page)
{
    bool f446 = f->variant == STM32F4_F446;

    switch (page) {
    case USART2_P: return 0;
    case USART3_P: return f446 ? 1 : -1;
    case UART4_P: return f446 ? 2 : -1;
    case UART5_P: return f446 ? 3 : -1;
    case USART6_P: return 4;
    }
    return -1;
}

static void f4_reset_pulse(Stm32F4 *f, unsigned word, uint32_t rose);

static uint64_t f4_read(void *opaque, hwaddr addr, unsigned size)
{
    Stm32F4 *f = opaque;
    GD32State *s = f->chip;
    unsigned page = addr & ~0x3ff, reg = addr & 0x3fc;
    uint32_t v = f->keep[addr / 4];
    F4Tim *t;
    int i;

    if (!f4_clocked(f, page, addr & 0x3ff)) {
        return 0;
    }
    if (page >= GPIOA_P && page < GPIOA_P + 8 * 0x400) {
        i = (page - GPIOA_P) / 0x400;
        return f4_port_here(f, i) ? f4_gpio_read(f, i, reg) : 0;
    }
    if ((t = f4_tim_at(f, page))) {
        return f4_tim_read(t, reg);
    }
    if ((i = f4_spi_bus(f, page))) {
        return f4_spi_read(f, &f->spi[i], reg);
    }
    if ((i = f4_uart_index(f, page)) >= 0) {
        return reg < 0x1c ? f->uart[i][reg / 4] : 0;
    }
    switch (page) {
    case USART1_P:
        return gd32_usart_f303_read(s, reg);
    case ADC_P:
        return f4_adc_read(f, addr & 0x3fc);
    case RCC_P:
        switch (reg / 4) {
        case RCC_CR: return f4_rcc_cr(f);
        case RCC_CSR: return f->rcc[RCC_CSR] | (f->rcc[RCC_CSR] & CSR_LSION) << 1;
        case RCC_BDCR: return f->rcc[RCC_BDCR] | (f->rcc[RCC_BDCR] & 1) << 1;      /* LSERDY with LSEON */
        }
        return reg < sizeof(f->rcc) ? f->rcc[reg / 4] : 0;
    case FLASH_P:
        switch (reg) {
        case 0x00: return f->fl.acr;
        case 0x0c: return f4_flash_sr(&f->fl, f4_now());
        case 0x10: return f->fl.cr;
        case 0x14: return f->fl.optcr;
        }
        return 0;
    case PWR_P:
        return reg == 0 ? f->pwr_cr : reg == 4 ? f->pwr_csr : 0;
    case IWDG_P:
        return f4_iwdg_read(f, reg);
    case RTC_P:
        if (reg >= 0x50 && reg < 0xa0) {
            return f->bkp[(reg - 0x50) / 4];
        }
        break;
    case SYSCFG_P:
        if (reg >= 0x08 && reg < 0x18) {
            return s->afio[reg / 4];
        }
        if (reg == 0x20) {
            return f->syscfg_cmpcr | (f->syscfg_cmpcr & 1) << 8;   /* READY once powered */
        }
        if (reg == 0x00 || reg == 0x04) {
            return s->afio[reg / 4];
        }
        return 0;
    case EXTI_P:
        return reg < 0x18 ? gd32_exti_read(s, reg) : 0;
    }
    f4_told(f, addr, false, 0);
    return v;
}

static void f4_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    Stm32F4 *f = opaque;
    GD32State *s = f->chip;
    unsigned page = addr & ~0x3ff, reg = addr & 0x3fc;
    F4Tim *t;
    int i;

    if (!f4_clocked(f, page, addr & 0x3ff)) {
        return;
    }
    if (page >= GPIOA_P && page < GPIOA_P + 8 * 0x400) {
        i = (page - GPIOA_P) / 0x400;
        if (f4_port_here(f, i)) {
            f4_gpio_write(f, i, reg, val);
        }
        return;
    }
    if ((t = f4_tim_at(f, page))) {
        f4_tim_write(t, reg, val);
        return;
    }
    if ((i = f4_spi_bus(f, page))) {
        f4_spi_write(f, &f->spi[i], i, reg, val);
        return;
    }
    if ((i = f4_uart_index(f, page)) >= 0) {
        if (reg == 0x00) {
            f->uart[i][0] &= val | ~0x360u;     /* CTS, LBD, TC, RXNE are cleared by writing 0 */
        } else if (reg != 0x04 && reg < 0x1c) {
            f->uart[i][reg / 4] = val;          /* (what is written to DR goes nowhere: nothing is on this line) */
        }
        return;
    }
    switch (page) {
    case USART1_P:
        gd32_usart_f303_write(s, reg, val);
        return;
    case ADC_P:
        f4_adc_write(f, addr & 0x3fc, val);
        return;
    case RCC_P:
        switch (reg / 4) {
        case RCC_CR:
            {
                unsigned sws = f->rcc[RCC_CFGR] >> 2 & 3;
                /* the oscillator (and the PLL) the system runs on cannot be switched off */
                uint32_t on = sws == 0 ? F4_CR_HSION : sws == 1 ? F4_CR_HSEON :
                              F4_CR_PLLON | (f->rcc[RCC_PLLCFGR] & (1u << 22) ? F4_CR_HSEON : F4_CR_HSION);

                /* HSION, HSITRIM, HSEON, HSEBYP, CSSON, PLLON, PLLI2SON, PLLSAION; HSICAL (15:8) is the factory's */
                f->rcc[RCC_CR] = (val & 0x150d00f9) | (f->rcc[RCC_CR] & on) | (f->rcc[RCC_CR] & 0xff00);
            }
            return;
        case RCC_PLLCFGR:
            if (!(f4_rcc_cr(f) & F4_CR_PLLRDY)) {
                f->rcc[RCC_PLLCFGR] = val & 0x7f437fff;     /* (taken only while the PLL is off, as the manual asks) */
            }
            return;
        case RCC_CFGR:
            {
                unsigned sw = val & 3;
                uint32_t sws = f->rcc[RCC_CFGR] & 0xc;

                if ((sw != 3 || f->variant == STM32F4_F446) && f4_source_ready(sw, f4_rcc_cr(f)) &&
                    f4_source_hz(f->variant, sw, f->rcc[RCC_PLLCFGR], f->crystal)) {
                    sws = sw << 2;              /* the switch is made at once: SWS follows SW */
                }
                f->rcc[RCC_CFGR] = (val & ~0xcu) | sws;
                f4_clocks_changed(f);
                f4_tim_restart(f);
            }
            return;
        case RCC_AHB1RSTR: case RCC_APB1RSTR: case RCC_APB2RSTR:
            {
                uint32_t rose = val & ~f->rcc[reg / 4];

                f->rcc[reg / 4] = val;
                f4_reset_pulse(f, reg / 4, rose);
            }
            return;
        case RCC_CSR:
            f->rcc[RCC_CSR] = (f->rcc[RCC_CSR] & 0xfe000000) | (val & 1);
            if (val & CSR_RMVF) {
                f->rcc[RCC_CSR] &= ~0xfe000000;
            }
            return;
        }
        if (reg < sizeof(f->rcc)) {
            f->rcc[reg / 4] = val;
        }
        return;
    case FLASH_P:
        {
            uint32_t lo, hi;

            switch (reg) {
            case 0x00:
                f->fl.acr = val & 0x70f;        /* (ICRST, DCRST are done at once) */
                break;
            case 0x04:
                f4_flash_keyr(&f->fl, val);
                break;
            case 0x08:
                if (f->fl.opt_keys == 0 && val == 0x08192a3b) {
                    f->fl.opt_keys = 1;
                } else if (f->fl.opt_keys == 1 && val == 0x4c5d6e7f) {
                    f->fl.opt_keys = 0;
                    f->fl.optcr &= ~1u;
                } else {
                    f->fl.opt_keys = 2;
                }
                break;
            case 0x0c:
                f->fl.sr &= ~(val & (F4_SR_EOP | F4_SR_ERRORS | (1u << 8)));    /* cleared by writing 1 */
                break;
            case 0x10:
                if (f4_flash_cr(&f->fl, val, f4_now(), &lo, &hi)) {
                    memory_region_flush_rom_device(&s->flash, lo, hi - lo);
                    s->flash_writes++;
                }
                break;
            case 0x14:
                if (!(f->fl.optcr & 1)) {
                    /* the option bytes' register: kept; OPTSTRT programs nothing here (not modelled) */
                    f->fl.optcr = (val & ~2u) | (val & 1);
                }
                break;
            }
        }
        return;
    case PWR_P:
        if (reg == 0) {
            f->pwr_cr = val;
            /* VOSRDY; the F446's over-drive: ready as soon as asked for */
            f->pwr_csr = (f->pwr_csr & ~(3u << 16)) | (1u << 14) |
                         (f->variant == STM32F4_F446 ? (val & (3u << 16)) : 0);
        } else if (reg == 4) {
            f->pwr_csr = (f->pwr_csr & ~(0x3u << 8)) | (val & (0x3u << 8));       /* EWUP, BRE */
        }
        return;
    case IWDG_P:
        f4_iwdg_write(f, reg, val);
        return;
    case RTC_P:
        if (reg >= 0x50 && reg < 0xa0) {
            f->bkp[(reg - 0x50) / 4] = val;     /* (the write protection by PWR's DBP is not modelled) */
            return;
        }
        break;
    case SYSCFG_P:
        if (reg < 0x18) {
            s->afio[reg / 4] = reg >= 0x08 ? val & 0xffff : val;
            gd32_exti_look(s);
        } else if (reg == 0x20) {
            f->syscfg_cmpcr = val & 1;
        }
        return;
    case EXTI_P:
        if (reg < 0x18) {
            gd32_exti_write(s, reg, val);
        }
        return;
    default:
        f4_told(f, addr, true, val);
        break;
    }
    f->keep[addr / 4] = val;
}

static const MemoryRegionOps f4_ops = {
    .read = f4_read, .write = f4_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 4, .impl.max_access_size = 4,
};

/* a peripheral's reset bit went up (RCC's xRSTR): it is as after a reset */
static void f4_reset_pulse(Stm32F4 *f, unsigned word, uint32_t rose)
{
    GD32State *s = f->chip;
    int b, i;

    for (b = 0; rose; b++, rose >>= 1) {
        unsigned page;

        if (!(rose & 1)) {
            continue;
        }
        page = word == RCC_APB1RSTR ? b * 0x400 : word == RCC_APB2RSTR ? APB2_P + b * 0x400 : AHB1_P + b * 0x400;
        if (word == RCC_AHB1RSTR && b < 8) {
            /* a port: as after reset (the debug port's pins on A and B kept as the chip has them) */
            static const uint32_t moder[2] = { 0xa8000000, 0x00000280 }, pupdr[2] = { 0x64000000, 0x00000100 };
            static const uint32_t ospeedr[2] = { 0x0c000000, 0x000000c0 };

            gd32_gpio_e230_write(s, b, 0x00, b < 2 ? moder[b] : 0);
            gd32_gpio_e230_write(s, b, 0x04, 0);
            gd32_gpio_e230_write(s, b, 0x0c, b < 2 ? pupdr[b] : 0);
            gd32_gpio_e230_write(s, b, 0x14, 0);
            f->ospeedr[b] = b < 2 ? ospeedr[b] : 0;
            f->lckr[b] = f->afr[b][0] = f->afr[b][1] = 0;
            continue;
        }
        if (word == RCC_APB2RSTR && page == USART1_P) {
            memset(s->us_ctl, 0, sizeof(s->us_ctl));
            s->us_baud = 0;
            s->us_stat = 0xc0;                  /* TXE, TC */
            gd32_usart_f303_write(s, 0x0c, 0);  /* (and its interrupt line looked at again) */
            continue;
        }
        if (word == RCC_APB2RSTR && page == SYSCFG_P) {
            memset(s->afio, 0, sizeof(s->afio));
            f->syscfg_cmpcr = 0;
            continue;
        }
        if (f4_tim_at(f, page)) {
            f4_tim_reset(f4_tim_at(f, page));
            continue;
        }
        if ((i = f4_spi_bus(f, page))) {
            f4_spi_reset(&f->spi[i]);
            continue;
        }
        if ((i = f4_uart_index(f, page)) >= 0) {
            memset(f->uart[i], 0, sizeof(f->uart[i]));
            f->uart[i][0] = 0xc0;
            continue;
        }
        if (word == RCC_APB2RSTR && page == ADC_P) {
            f4_adc_reset(f);                    /* (ADCRST resets all of them) */
            continue;
        }
        if (page < PERIPH_SIZE) {
            memset(&f->keep[page / 4], 0, 0x400);
        }
    }
}

/* ---- the chip's memory ---- */

static uint64_t f4_flash_mr_read(void *opaque, hwaddr addr, unsigned size)
{
    GD32State *s = opaque;

    return ldn_le_p((uint8_t *)memory_region_get_ram_ptr(&s->flash) + addr, size);
}

static void f4_flash_mr_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    GD32State *s = opaque;
    Stm32F4 *f = s->f4;

    f->fl.mem = memory_region_get_ram_ptr(&s->flash);
    if (f4_flash_write(&f->fl, addr, val, size, f4_now())) {
        memory_region_flush_rom_device(&s->flash, addr, size);
        s->flash_writes++;
    }
}

static const MemoryRegionOps f4_flash_mr_ops = {
    .read = f4_flash_mr_read, .write = f4_flash_mr_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 1, .valid.max_access_size = 4,
};

/* DBGMCU (0xE0042000): its ID (DEV_ID, REV_ID 0x1000: revision A), the debug freeze bits (kept) */
static uint64_t f4_dbgmcu_read(void *opaque, hwaddr addr, unsigned size)
{
    Stm32F4 *f = opaque;

    switch (addr) {
    case 0x0: return 0x10000000 | (f->variant == STM32F4_F446 ? 0x421 : 0x423);
    case 0x4: return f->dbg_cr;
    case 0x8: return f->dbg_apb1;
    case 0xc: return f->dbg_apb2;
    }
    return 0;
}

static void f4_dbgmcu_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    Stm32F4 *f = opaque;

    switch (addr) {
    case 0x4: f->dbg_cr = val; break;
    case 0x8: f->dbg_apb1 = val; break;
    case 0xc: f->dbg_apb2 = val; break;
    }
}

static const MemoryRegionOps f4_dbgmcu_ops = {
    .read = f4_dbgmcu_read, .write = f4_dbgmcu_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4, .valid.max_access_size = 4,
};

void stm32f4_chip(GD32State *s, int variant, uint32_t crystal_hz, const uint8_t uid[12])
{
    Stm32F4 *f = g_new0(Stm32F4, 1);

    gd32_whole(s, uid, variant == STM32F4_F446 ? 512 * KiB : 256 * KiB);
    s->f4 = f;
    f->chip = s;
    f->variant = variant;
    f->crystal = crystal_hz;
    f->flash_size = s->flash_size;
    f->sram_size = variant == STM32F4_F446 ? 128 * KiB : 64 * KiB;
    s->us_irqn = STM32F4_USART1_IRQ;
}

void stm32f4_usb(GD32State *s, Chardev *usb)
{
    s->f4->otg = at32_otg_new(s, usb);
}

void stm32f4_map(GD32State *s, Object *owner, const char *name)
{
    Stm32F4 *f = s->f4;
    g_autofree char *n_flash = g_strdup_printf("%s.flash", name), *n_sram = g_strdup_printf("%s.sram", name);
    g_autofree char *n_sys = g_strdup_printf("%s.sysmem", name), *n_io = g_strdup_printf("%s.periph", name);
    g_autofree char *n_alias = g_strdup_printf("%s.flash.alias", name), *n_opt = g_strdup_printf("%s.optbytes", name);
    g_autofree char *n_bkp = g_strdup_printf("%s.bkpsram", name);
    uint8_t *sys;

    memory_region_init_rom_device(&s->flash, NULL, &f4_flash_mr_ops, s, n_flash, f->flash_size, &error_fatal);
    memset(memory_region_get_ram_ptr(&s->flash), 0xff, f->flash_size);
    memory_region_add_subregion(&s->mem, FLASH_BASE, &s->flash);
    /* booting from the flash (BOOT0 low), it is also at 0 (SYSCFG_MEMRMP's remapping is not modelled) */
    memory_region_init_alias(&s->flash_alias, owner, n_alias, &s->flash, 0, f->flash_size);
    memory_region_add_subregion(&s->mem, 0, &s->flash_alias);
    memory_region_init_ram(&s->sram, NULL, n_sram, f->sram_size, &error_fatal);
    memory_region_add_subregion(&s->mem, SRAM_BASE, &s->sram);
    memory_region_init_io(&f->io, owner, &f4_ops, f, n_io, PERIPH_SIZE);
    memory_region_add_subregion(&s->mem, PERIPH_BASE, &f->io);
    if (f->variant == STM32F4_F446) {
        memory_region_init_ram(&f->bkpsram, NULL, n_bkp, 4 * KiB, &error_fatal);
        memory_region_add_subregion_overlap(&s->mem, PERIPH_BASE + BKPSRAM_P, &f->bkpsram, 1);
    }
    /*
     * The system memory: ST's boot loader (not ours: read as erased), the OTP area (erased), and
     * the device's words - the 96-bit number, the flash size in KiB, the temperature sensor's
     * calibration (30 and 110 C at 3.3 V: 0.76 V and 2.5 mV a degree, the datasheet's typical
     * line, as the simulated chip has it) and VREFINT's (1.21 V).
     */
    memory_region_init_rom(&f->sys, NULL, n_sys, SYS_SIZE, &error_fatal);
    memory_region_add_subregion(&s->mem, SYS_BASE, &f->sys);
    sys = memory_region_get_ram_ptr(&f->sys);
    memset(sys, 0xff, SYS_SIZE);
    memcpy(sys + 0x7a10, s->uid, 12);
    stw_le_p(sys + 0x7a22, f->flash_size / KiB);
    stw_le_p(sys + 0x7a2a, 1502);
    stw_le_p(sys + 0x7a2c, 943);
    stw_le_p(sys + 0x7a2e, 1191);
    /* the option bytes as they leave the factory: RDP 0xAA, USER 0xEC; no sector write-protected */
    memory_region_init_rom(&f->opt, NULL, n_opt, 0x10, &error_fatal);
    memory_region_add_subregion(&s->mem, OPT_BASE, &f->opt);
    sys = memory_region_get_ram_ptr(&f->opt);
    memset(sys, 0xff, 0x10);
    stw_le_p(sys + 0, 0xaaec);
    stw_le_p(sys + 8, 0x0fff);
}

void stm32f4_connect(GD32State *s, Object *owner, const char *name, DeviceState *armv7m)
{
    Stm32F4 *f = s->f4;
    g_autofree char *n_dbg = g_strdup_printf("%s.dbgmcu", name);
    /* the timers this chip has: number, 32 bits, on APB2, its update interrupt */
    static const struct { int n; bool wide, apb2, f446; int irq; } tims[] = {
        { 1, false, true, false, 25 }, { 2, true, false, false, 28 }, { 3, false, false, false, 29 },
        { 4, false, false, false, 30 }, { 5, true, false, false, 50 }, { 6, false, false, true, 54 },
        { 7, false, false, true, 55 }, { 8, false, true, true, 44 }, { 9, false, true, false, 24 },
        { 10, false, true, false, 25 }, { 11, false, true, false, 26 }, { 12, false, false, true, 43 },
        { 13, false, false, true, 44 }, { 14, false, false, true, 45 },
    };
    int i;

    for (i = 0; i < ARRAY_SIZE(tims); i++) {
        F4Tim *t = &f->tim[tims[i].n];

        if (tims[i].f446 && f->variant != STM32F4_F446) {
            continue;
        }
        t->f = f;
        t->n = tims[i].n;
        t->wide = tims[i].wide;
        t->apb2 = tims[i].apb2;
        t->irqn = tims[i].irq;
        t->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, f4_tim_expired, t);
    }
    f->adc_irq = qdev_get_gpio_in(armv7m, ADC_IRQ);
    f->adc_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, f4_adc_timer, f);
    f->iwdg_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, f4_iwdg_bite, f);
    if (f->otg) {
        g_autofree char *n_otg = g_strdup_printf("%s.usb-otg", name);

        at32_otg_map(f->otg, owner, n_otg, &s->mem, 0x50000000, qdev_get_gpio_in(armv7m, 67));     /* OTG_FS, its interrupt */
    }
    memory_region_init_io(&f->dbgmcu, owner, &f4_dbgmcu_ops, f, n_dbg, 0x10);
    memory_region_add_subregion_overlap(&s->armv7m.container, DBGMCU_BASE, &f->dbgmcu, 10);
    /* Klipper sleeps between its timers: its time is made up after (as for an STM32F103: stm32f103()) */
    icount_idle_catch_up = !scribbler_getenv("IDLE_CATCHUP") || atoi(scribbler_getenv("IDLE_CATCHUP")) != 0;
}

void stm32f4_reset(GD32State *s)
{
    Stm32F4 *f = s->f4;
    int why = s->reset_notes ? s->reset_ring[(s->reset_notes - 1) % GD32_RESET_RING].why : GD32_WHY_START;
    uint32_t flags = f->rcc[RCC_CSR] & 0xfe000000;
    int i;

    /* the reset's cause in CSR's flags, which only RMVF and a power-on clear */
    switch (why) {
    case GD32_WHY_START: case GD32_WHY_POWER: flags = CSR_PORRSTF | CSR_PINRSTF | CSR_BORRSTF; break;
    case GD32_WHY_PROGRAM: flags |= CSR_SFTRSTF | CSR_PINRSTF; break;
    case GD32_WHY_WATCHDOG: flags |= CSR_IWDGRSTF | CSR_PINRSTF; break;
    default: flags |= CSR_PINRSTF; break;
    }
    if (why == GD32_WHY_START || why == GD32_WHY_POWER) {
        memset(f->bkp, 0, sizeof(f->bkp));      /* (the backup domain loses its contents with the power: no battery here) */
    }
    memset(f->rcc, 0, sizeof(f->rcc));
    f->rcc[RCC_CR] = 0x00000083;
    f->rcc[RCC_PLLCFGR] = 0x24003010;
    f->rcc[RCC_AHB1ENR] = f->variant == STM32F4_F446 ? 0x00100000 : 0;
    f->rcc[RCC_CSR] = flags;
    f->rcc[RCC_PLLI2SCFGR] = f->variant == STM32F4_F446 ? 0x24003010 : 0x20003000;
    f->rcc[RCC_PLLSAICFGR] = f->variant == STM32F4_F446 ? 0x04003010 : 0;
    f->clk.tim1 = f->clk.tim2 = 0;
    f4_clocks_changed(f);
    f->fl.mem = memory_region_get_ram_ptr(&s->flash);
    f->fl.size = f->flash_size;
    f4_flash_reset(&f->fl);
    f->pwr_cr = f->variant == STM32F4_F446 ? 0x0000c000 : 0x00008000;
    f->pwr_csr = 1u << 14;
    f->iwdg_on = f->iwdg_access = false;
    f->iwdg_pr = 0;
    f->iwdg_rlr = 0xfff;
    timer_del(f->iwdg_timer);
    f->syscfg_cmpcr = 0;
    for (i = 0; i < NTIM; i++) {
        f4_tim_reset(&f->tim[i]);
    }
    for (i = 0; i < NSPI; i++) {
        f4_spi_reset(&f->spi[i]);
    }
    for (i = 0; i < NUART; i++) {
        memset(f->uart[i], 0, sizeof(f->uart[i]));
        f->uart[i][0] = 0xc0;                   /* TXE, TC */
    }
    f4_adc_reset(f);
    s->us_stat = 0xc0;
    memset(f->keep, 0, sizeof(f->keep));
    f->dbg_cr = f->dbg_apb1 = f->dbg_apb2 = 0;
    /* the ports as after reset: port A's PA13-15 and B's PB3-4 are the debug port's */
    f4_reset_pulse(f, RCC_AHB1RSTR, 0xff);
    if (f->otg) {
        at32_otg_reset(f->otg);
    }
}

uint32_t stm32f4_load(GD32State *s, const char *file, uint32_t app)
{
    uint32_t at = gd32_load_image(s, file, app);

    /* the boot loader's part: the program starts with its own vector table (the processor's next reset reads it there) */
    s->armv7m.cpu->init_svtor = s->armv7m.cpu->init_nsvtor = at;
    s->prog_kind = 2;
    return at;
}
