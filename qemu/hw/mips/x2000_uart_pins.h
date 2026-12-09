/*
 * Which of the X2000E's UARTs reach the outside: a UART carries data only while both of its data
 * pins (in one of the places the chip offers it) are set to that UART's function.  Until then
 * what it sends goes nowhere and nothing comes in, as on the chip, whose pins start as GPIO
 * inputs.  The stock kernels set the pins of each UART their device tree switches on (pinctrl
 * "default" of the serial node) when its driver takes the port; a UART the tree leaves off keeps
 * its pins as they were - on the K1 family UART6's PA06/PA07 stay GPIO for the mainboard chip's
 * debug port and reset.
 *
 * The places and functions: Linux's pinctrl-ingenic.c (6.6: x2000_uartN_data*_pins and their
 * INGENIC_PIN_GROUP functions), the same as the uartN-pin groups of Creality's Nebula Pad and
 * K1 device trees (ingenic,pinmux <port first last>, ingenic,pinmux-funcsel).  The flow control
 * pins (RTS/CTS) are not needed for data.  A pin is at function f when INT = 0, MSK = 0 and
 * PAT1:PAT0 = f (ingenic_pinmux_set_pin_fn: "INT 0, MSK 0, PAT1 = func & 2, PAT0 = func & 1").
 *
 * Plain C, no QEMU: x2000_uart_pins_test.c checks it alone (cc -o t x2000_uart_pins_test.c && ./t).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_MIPS_X2000_UART_PINS_H
#define HW_MIPS_X2000_UART_PINS_H

#include <stdbool.h>
#include <stdint.h>

#define X2000_PIN(port, n)  ((port - 'A') * 32 + (n))

/* one port's function registers */
typedef struct X2000PinRegs {
    uint32_t intr, mask, pat1, pat0;
} X2000PinRegs;

/* a place of a UART's two data pins, and the function that gives them to it */
typedef struct X2000UartPlace {
    uint8_t uart, pin[2], func;
} X2000UartPlace;

/* in the order the kernel lists them: the first place of a UART is its usual one */
static const X2000UartPlace x2000_uart_places[] = {
    { 0, { X2000_PIN('D', 23), X2000_PIN('D', 24) }, 2 },
    { 1, { X2000_PIN('C', 23), X2000_PIN('C', 24) }, 1 },
    { 2, { X2000_PIN('D', 30), X2000_PIN('D', 31) }, 0 },
    { 3, { X2000_PIN('C', 25), X2000_PIN('C', 26) }, 0 },
    { 3, { X2000_PIN('D', 2), X2000_PIN('D', 3) }, 1 },
    { 4, { X2000_PIN('A', 2), X2000_PIN('A', 3) }, 1 },
    { 4, { X2000_PIN('C', 11), X2000_PIN('C', 12) }, 3 },
    { 5, { X2000_PIN('A', 4), X2000_PIN('A', 5) }, 1 },
    { 5, { X2000_PIN('C', 5), X2000_PIN('C', 6) }, 3 },
    { 6, { X2000_PIN('A', 6), X2000_PIN('A', 7) }, 1 },
    { 6, { X2000_PIN('C', 7), X2000_PIN('C', 8) }, 3 },
    { 7, { X2000_PIN('A', 8), X2000_PIN('A', 9) }, 1 },
    { 7, { X2000_PIN('C', 1), X2000_PIN('C', 2) }, 3 },
    { 8, { X2000_PIN('B', 28), X2000_PIN('B', 29) }, 3 },
    { 9, { X2000_PIN('B', 30), X2000_PIN('B', 31) }, 3 },
};

#define X2000_UART_PLACES   (sizeof(x2000_uart_places) / sizeof(x2000_uart_places[0]))

/* the function a pin is set to, 0 to 3; -1: a GPIO (input, output or interrupt) */
static inline int x2000_pin_func(const X2000PinRegs *ports, unsigned pin)
{
    const X2000PinRegs *r = &ports[pin / 32];
    uint32_t bit = 1u << (pin % 32);

    if ((r->intr | r->mask) & bit) {
        return -1;
    }
    return (r->pat1 & bit ? 2 : 0) | (r->pat0 & bit ? 1 : 0);
}

/* the UARTs (bit n: UART n) whose two data pins are theirs in one of their places */
static inline uint32_t x2000_uarts_wired(const X2000PinRegs *ports)
{
    uint32_t wired = 0;
    unsigned i;

    for (i = 0; i < X2000_UART_PLACES; i++) {
        const X2000UartPlace *p = &x2000_uart_places[i];

        if (x2000_pin_func(ports, p->pin[0]) == p->func && x2000_pin_func(ports, p->pin[1]) == p->func) {
            wired |= 1u << p->uart;
        }
    }
    return wired;
}

/* a UART's usual place (the first): its pins and function, false if the chip has none */
static inline bool x2000_uart_place(unsigned uart, const X2000UartPlace **place)
{
    unsigned i;

    for (i = 0; i < X2000_UART_PLACES; i++) {
        if (x2000_uart_places[i].uart == uart) {
            *place = &x2000_uart_places[i];
            return true;
        }
    }
    return false;
}

/* sets a pin to function f, as the kernel does it in one step */
static inline void x2000_pin_set_func(X2000PinRegs *ports, unsigned pin, unsigned func)
{
    X2000PinRegs *r = &ports[pin / 32];
    uint32_t bit = 1u << (pin % 32);

    r->intr &= ~bit;
    r->mask &= ~bit;
    r->pat1 = func & 2 ? r->pat1 | bit : r->pat1 & ~bit;
    r->pat0 = func & 1 ? r->pat0 | bit : r->pat0 & ~bit;
}

#endif
