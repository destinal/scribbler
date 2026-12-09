/*
 * x2000_uart_pins.h alone: which UARTs reach the outside for the pin settings the stock kernels
 * leave (the uartN-pin groups of Creality's device trees, read from the firmware), and the
 * function encoding of Ingenic's GPIO ports.
 *
 *     cc -o t x2000_uart_pins_test.c && ./t
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <string.h>
#include "x2000_uart_pins.h"

static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; printf("FAILED %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* every pin a GPIO input, as after a reset (INT 0, MSK 1, PAT1 1, PAT0 0) */
static void reset(X2000PinRegs *p)
{
    int i;

    for (i = 0; i < 5; i++) {
        p[i] = (X2000PinRegs){ .intr = 0, .mask = 0xffffffff, .pat1 = 0xffffffff, .pat0 = 0 };
    }
}

/* a device tree group: <port first last> at function f, as pinctrl sets it */
static void group(X2000PinRegs *p, char port, int first, int last, int f)
{
    int n;

    for (n = first; n <= last; n++) {
        x2000_pin_set_func(p, X2000_PIN(port, n), f);
    }
}

int main(void)
{
    X2000PinRegs p[5];
    const X2000UartPlace *place;
    uint32_t w;

    /* after a reset: no UART reaches its pins (all are GPIO inputs; function 0 needs MSK 0) */
    reset(p);
    CHECK(x2000_uarts_wired(p) == 0, "after reset: %#x", x2000_uarts_wired(p));

    /*
     * The Nebula Pad's stock kernel (F003, F004, KE F005, NEBULA: one device tree): UART1
     * uart1-pc, 3 uart3-pd, 4 uart4-pa, 5 uart5-pc, 6 uart6-pa, 7 uart7-pa okay; 0 and 2 without
     * pins, 8 and 9 disabled.
     */
    group(p, 'C', 23, 24, 1);
    group(p, 'D', 0, 3, 1);
    group(p, 'A', 2, 3, 1);
    group(p, 'C', 5, 6, 3);
    group(p, 'A', 6, 7, 1);
    group(p, 'A', 8, 9, 1);
    w = x2000_uarts_wired(p);
    CHECK(w == (1u << 1 | 1u << 3 | 1u << 4 | 1u << 5 | 1u << 6 | 1u << 7), "Nebula: %#x", w);

    /* the K1 family's (1.3.x and CFS-C): 1, 2 (console, uart2-pd), 3, 5 (uart5-pa), 7, 9; 6 off */
    reset(p);
    group(p, 'C', 23, 24, 1);
    group(p, 'D', 30, 31, 0);
    group(p, 'D', 0, 3, 1);
    group(p, 'A', 4, 5, 1);
    group(p, 'A', 8, 9, 1);
    group(p, 'B', 30, 31, 3);
    w = x2000_uarts_wired(p);
    CHECK(w == (1u << 1 | 1u << 2 | 1u << 3 | 1u << 5 | 1u << 7 | 1u << 9), "K1: %#x", w);
    CHECK(!(w & 1u << 6), "K1: UART6 must stay off its pins");

    /* PA06 as SWCLK, PA07 as the chip's reset: GPIO outputs (MSK 1, PAT1 0): UART6 not wired */
    p[0].mask |= 3u << 6;
    p[0].pat1 &= ~(3u << 6);
    CHECK(!(x2000_uarts_wired(p) & 1u << 6), "PA06/PA07 outputs");
    /* ... nocry-mcu on a Nebula Pad gives them to UART6 (function 1) */
    group(p, 'A', 6, 7, 1);
    CHECK(x2000_uarts_wired(p) & 1u << 6, "PA06/PA07 at function 1");
    /* one of the two pins alone is not enough */
    p[0].mask |= 1u << 7;
    CHECK(!(x2000_uarts_wired(p) & 1u << 6), "PA07 back to GPIO");
    /* the wrong function is not UART6 */
    group(p, 'A', 6, 7, 2);
    CHECK(!(x2000_uarts_wired(p) & 1u << 6), "PA06/PA07 at function 2");
    /* an interrupt pin is a GPIO */
    group(p, 'A', 6, 7, 1);
    p[0].intr |= 1u << 6;
    CHECK(!(x2000_uarts_wired(p) & 1u << 6), "PA06 an interrupt");

    /* the second place of a UART works as well: UART6 on PC07/PC08 at function 3 */
    reset(p);
    group(p, 'C', 7, 8, 3);
    CHECK(x2000_uarts_wired(p) == 1u << 6, "UART6 on PC07/PC08: %#x", x2000_uarts_wired(p));

    /* the flow control pins of uart3-pd alone (PD00/PD01) do not carry data */
    reset(p);
    group(p, 'D', 0, 1, 1);
    CHECK(x2000_uarts_wired(p) == 0, "PD00/PD01 only: %#x", x2000_uarts_wired(p));

    /* function 0 means INT 0, MSK 0, PAT1 0, PAT0 0: UART2 and UART3 (PC25/PC26) both have it */
    reset(p);
    group(p, 'D', 30, 31, 0);
    CHECK(x2000_uarts_wired(p) == 1u << 2, "UART2: %#x", x2000_uarts_wired(p));
    CHECK(x2000_pin_func(p, X2000_PIN('D', 30)) == 0 && x2000_pin_func(p, X2000_PIN('D', 29)) == -1, "function read back");

    /* a console's usual place: the Nebula Pad's UART4 on PA02/PA03, the K1's UART2 on PD30/PD31 */
    CHECK(x2000_uart_place(4, &place) && place->pin[0] == X2000_PIN('A', 2) && place->func == 1, "UART4's place");
    CHECK(x2000_uart_place(2, &place) && place->pin[0] == X2000_PIN('D', 30) && place->func == 0, "UART2's place");
    CHECK(!x2000_uart_place(10, &place), "no UART10");

    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
