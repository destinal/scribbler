/*
 * The debug port's pins (gd32_swj.h), apart from the emulator:
 *     cc -o t gd32_swj_test.c && ./t
 *
 * Each SWJ_CFG value against the GD32F30x User Manual's table 8-3 (RM0008's is the same), the
 * values with no effect, the register read back, the debug port's pulls, and the writes the
 * programs we run make: Creality's (src/gd32/gd32f30x.c of their CR-10 SE / KE / Ender-5 Max
 * Klipper), GigaDevice's library (gpio_pin_remap_config), Klipper's STM32F1 port
 * (stm32f1_alternative_remap), and a plain read-modify-write of the register.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include "gd32_swj.h"

static int checks, failed;
#define CHECK(ok, ...) do { checks++; if (!(ok)) { failed++; printf("FAILED "); } else { printf("ok     "); } printf(__VA_ARGS__); printf("\n"); } while (0)

#define PA(n) (1u << (n))
#define PB(n) (1u << (n))

/* the chip's PCF0 as kept, and the program's view of it */
static uint32_t pcf0;

static uint32_t rd(void)
{
    return gd32_pcf0_read(pcf0);
}

static void wr(uint32_t v)
{
    pcf0 = gd32_pcf0_write(pcf0, v);
}

static unsigned cfg(void)
{
    return gd32_swj_cfg(pcf0);
}

/* GigaDevice's gpio_pin_remap_config() as their library has it, for PCF0 remaps (the SWJ ones and one other) */
#define PCF_SWJCFG_MASK     0xF0FFFFFFu
#define PCF_LOCATION1_MASK  0x00200000u
#define PCF_LOCATION2_MASK  0x00100000u
#define GPIO_SWJ_NONJTRST_REMAP      (0x00300000u | (1u << 8))         /* (PCF0_SWJ_CFG(1) >> 16) */
#define GPIO_SWJ_SWDPENABLE_REMAP    (0x00300000u | (2u << 8))         /* (PCF0_SWJ_CFG(2) >> 16) */
#define GPIO_SWJ_DISABLE_REMAP       (0x00300000u | (4u << 8))         /* (PCF0_SWJ_CFG(4) >> 16) */
#define GPIO_USART1_REMAP            ((uint32_t)0x00000008u)

static void gd_remap(uint32_t gpio_remap, int enable)
{
    uint32_t remap1 = gpio_remap & 0xffffu, temp_reg = rd(), remap2, temp_mask = (gpio_remap & 0x000F0000u) >> 0x10;

    if ((PCF_LOCATION1_MASK | PCF_LOCATION2_MASK) == (gpio_remap & (PCF_LOCATION1_MASK | PCF_LOCATION2_MASK))) {
        temp_reg &= PCF_SWJCFG_MASK;
        wr(rd() & PCF_SWJCFG_MASK);
    } else if (PCF_LOCATION2_MASK == (gpio_remap & PCF_LOCATION2_MASK)) {
        remap2 = 3u << temp_mask;
        temp_reg &= ~remap2;
        temp_reg |= ~PCF_SWJCFG_MASK;
    } else {
        temp_reg &= ~(remap1 << ((gpio_remap >> 0x15) * 0x10));
        temp_reg |= ~PCF_SWJCFG_MASK;
    }
    if (enable) {
        temp_reg |= remap1 << ((gpio_remap >> 0x15) * 0x10);
    }
    wr(temp_reg);
}

int main(void)
{
    static const struct { unsigned cfg; uint16_t a, b; const char *what; } table[] = {
        { 0, PA(13) | PA(14) | PA(15), PB(3) | PB(4), "000 full SWJ: PA13, PA14, PA15, PB3, PB4 held" },
        { 1, PA(13) | PA(14) | PA(15), PB(3), "001 without NJTRST: PB4 free" },
        { 2, PA(13) | PA(14), 0, "010 SW-DP only: PA15, PB3, PB4 free" },
        { 4, 0, 0, "100 both off: all five free" },
    };
    uint16_t up, down;
    unsigned i, j, k;

    /* the reset state */
    pcf0 = 0;
    CHECK(cfg() == GD32_SWJ_FULL && gd32_swj_held(cfg(), 0) == (PA(13) | PA(14) | PA(15)) &&
          gd32_swj_held(cfg(), 1) == (PB(3) | PB(4)), "after a reset: PA13, PA14, PA15, PB3, PB4 are the debug port's");
    for (k = 2; k < 7; k++) {
        CHECK(gd32_swj_held(cfg(), k) == 0, "port %c has none of them", 'A' + k);
    }
    CHECK(gd32_swj_sw_dp(cfg()), "after a reset the SW-DP is on its pins");

    /* table 8-3, from every value to every value */
    for (i = 0; i < 4; i++) {
        for (j = 0; j < 4; j++) {
            pcf0 = table[i].cfg << GD32_SWJ_SHIFT;
            wr(table[j].cfg << GD32_SWJ_SHIFT);
            CHECK(cfg() == table[j].cfg && gd32_swj_held(cfg(), 0) == table[j].a && gd32_swj_held(cfg(), 1) == table[j].b &&
                  gd32_swj_sw_dp(cfg()) == (table[j].cfg != 4), "from %u%u%u: %s", table[i].cfg >> 2, table[i].cfg >> 1 & 1,
                  table[i].cfg & 1, table[j].what);
        }
    }

    /* 011, 101, 110, 111: no effect, from each state; the other bits are taken */
    for (i = 0; i < 4; i++) {
        static const unsigned none[] = { 3, 5, 6, 7 };

        for (j = 0; j < 4; j++) {
            pcf0 = table[i].cfg << GD32_SWJ_SHIFT;
            wr(none[j] << GD32_SWJ_SHIFT | 0x10000005u);
            CHECK(cfg() == table[i].cfg && rd() == 0x10000005u, "%u%u%u written over %u%u%u: no effect, the other bits kept",
                  none[j] >> 2, none[j] >> 1 & 1, none[j] & 1, table[i].cfg >> 2, table[i].cfg >> 1 & 1, table[i].cfg & 1);
        }
    }

    /* write-only */
    for (i = 0; i < 4; i++) {
        pcf0 = 0;
        wr(table[i].cfg << GD32_SWJ_SHIFT | 0x00001000u);
        CHECK(rd() == 0x00001000u, "SWJ_CFG %u%u%u reads back as 000, the rest as written", table[i].cfg >> 2,
              table[i].cfg >> 1 & 1, table[i].cfg & 1);
    }

    /* the debug port's pulls on what it holds; the GPIO's own on what is free */
    gd32_swj_pulls(0, 0, &up, &down);
    CHECK(up == (PA(13) | PA(15)) && down == PA(14), "000, port A: SWDIO and JTDI pulled up, SWCLK down");
    gd32_swj_pulls(0, 1, &up, &down);
    CHECK(up == PB(4) && down == 0, "000, port B: NJTRST pulled up, JTDO (PB3) not pulled");
    gd32_swj_pulls(1, 1, &up, &down);
    CHECK(up == 0 && down == 0, "001, port B: PB4 is the GPIO's again, PB3 still not pulled");
    gd32_swj_pulls(2, 0, &up, &down);
    CHECK(up == PA(13) && down == PA(14), "010, port A: SWDIO up and SWCLK down, PA15 the GPIO's");
    gd32_swj_pulls(4, 0, &up, &down);
    CHECK(up == 0 && down == 0, "100: no pulls of the debug port's");

    /* Creality's armcm_main(): temp = PCF0; temp &= ~SWJ_CFG; temp |= BIT(26); PCF0 = temp; PCF0 = 0x4000000 */
    pcf0 = 0;
    wr((rd() & ~GD32_SWJ_BITS) | 1u << 26);
    CHECK(cfg() == GD32_SWJ_OFF && gd32_swj_held(cfg(), 0) == 0 && gd32_swj_held(cfg(), 1) == 0 && !gd32_swj_sw_dp(cfg()),
          "Creality's sequence: all five pins free and the SW-DP off after its first write");
    wr(0x4000000);
    CHECK(cfg() == GD32_SWJ_OFF, "... and after its second");

    /* a program that never writes it (the K1's stock programs): all five stay held */
    pcf0 = 0;
    CHECK(gd32_swj_held(cfg(), 1) == (PB(3) | PB(4)), "a program that never writes SWJ_CFG: PB3 and PB4 stay the debug port's");

    /* GigaDevice's library */
    pcf0 = 0;
    gd_remap(GPIO_SWJ_SWDPENABLE_REMAP, 1);
    CHECK(cfg() == GD32_SWJ_SWD_ONLY && gd32_swj_held(cfg(), 0) == (PA(13) | PA(14)) && gd32_swj_held(cfg(), 1) == 0,
          "library: GPIO_SWJ_SWDPENABLE_REMAP frees PA15, PB3, PB4 and keeps SWD");
    gd_remap(GPIO_USART1_REMAP, 1);
    CHECK(cfg() == GD32_SWJ_SWD_ONLY && (rd() & GPIO_USART1_REMAP), "library: a USART1 remap afterwards leaves SWJ_CFG (it writes 1111)");
    gd_remap(GPIO_SWJ_DISABLE_REMAP, 1);
    CHECK(cfg() == GD32_SWJ_OFF && (rd() & GPIO_USART1_REMAP), "library: GPIO_SWJ_DISABLE_REMAP frees all five, the USART1 remap kept");
    gd_remap(GPIO_SWJ_NONJTRST_REMAP, 1);
    CHECK(cfg() == GD32_SWJ_NO_NJTRST && gd32_swj_held(cfg(), 1) == PB(3), "library: GPIO_SWJ_NONJTRST_REMAP takes back all but PB4");

    /* Klipper's STM32F1 port: a copy of what it wrote, all of it written each time */
    {
        uint32_t mapr = 0;

        pcf0 = 0;
        mapr = (mapr & ~GD32_SWJ_BITS) | GD32_SWJ_SWD_ONLY << GD32_SWJ_SHIFT;
        wr(mapr);
        CHECK(cfg() == GD32_SWJ_SWD_ONLY, "Klipper (STM32F1): JTAG off at its start, PA15, PB3, PB4 free");
        mapr = (mapr & ~(3u << 8)) | 2u << 8;   /* TIM2 partial remap 2 */
        wr(mapr);
        CHECK(cfg() == GD32_SWJ_SWD_ONLY, "... a timer remap afterwards keeps it (its copy has the SWJ bits)");
        mapr = (mapr & ~GD32_SWJ_BITS) | GD32_SWJ_OFF << GD32_SWJ_SHIFT;
        wr(mapr);
        CHECK(cfg() == GD32_SWJ_OFF && !gd32_swj_sw_dp(cfg()), "... PA13 or PA14 as a GPIO: SWD off too");
    }

    /* a plain read-modify-write after the pins were freed writes 000: the debug port takes them back */
    pcf0 = 0;
    wr(GD32_SWJ_OFF << GD32_SWJ_SHIFT);
    wr(rd() | GPIO_USART1_REMAP);
    CHECK(cfg() == GD32_SWJ_FULL && gd32_swj_held(cfg(), 1) == (PB(3) | PB(4)),
          "PCF0 = PCF0 | x after 100: SWJ_CFG read as 000 is written back, all five held again");

    /* the E230: no SWJ_CFG; PA13, PA14 come out of a reset in their alternate function with pulls */
    CHECK((GD32_E230_GPIOA_CTL >> 26 & 3) == 2 && (GD32_E230_GPIOA_CTL >> 28 & 3) == 2 &&
          (GD32_E230_GPIOA_CTL & ~(0xfu << 26)) == 0, "E230 GPIOA_CTL: PA13 and PA14 alternate function, every other pin an input");
    CHECK((GD32_E230_GPIOA_PUD >> 26 & 3) == 1 && (GD32_E230_GPIOA_PUD >> 28 & 3) == 2 &&
          (GD32_E230_GPIOA_PUD & ~(0xfu << 26)) == 0, "E230 GPIOA_PUD: SWDIO pulled up, SWCLK down, no other pull");

    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
