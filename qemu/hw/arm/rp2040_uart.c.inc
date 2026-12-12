/*
 * The RP2040's two UARTs (ARM PL011, 0x40034000 and 0x40038000), as far as Klipper's firmware for the
 * chip uses them: its serial line to the printer's computer when it is built for one (src/rp2040/serial.c:
 * a "Serial (on UART0 GPIO1/GPIO0)" build - a BTT SKR Pico wired to a Raspberry Pi's header, as BTT's
 * manual shows it).  Included by rp2040.c.
 *
 * The board's wire: the chip's line to the printer's computer is on gpio0 (TX) and gpio1 (RX), the
 * SKR Pico's header for a Raspberry Pi (rp2040_uart_line()).  A UART reaches it while those pins'
 * FUNCSEL is 2 (UART0's TX and RX on them; RP2040 datasheet 2.19.2): what the program has not switched
 * there is not on the wire, as on the board.
 *
 * Registers [RP2040 datasheet 4.2.8; ARM PL011 TRM r1p5]: DR (data, with the error bits of a received
 * byte), RSR/ECR, FR (BUSY, RXFE, TXFF, RXFF, TXFE), IBRD/FBRD (the divider: baud = clk_peri / (16 *
 * (IBRD + FBRD / 64))), LCR_H (WLEN, FEN), CR (UARTEN, TXE, RXE), IFLS, IMSC, RIS, MIS, ICR, DMACR, and
 * the peripheral and PrimeCell ids.  FIFOs of 32 with FEN, of 1 without.  Interrupts: RX when the
 * receive FIFO reaches its trigger level (IFLS) or, below it, when nothing has come for 32 bit times
 * (RT, the receive timeout); TX while the transmit FIFO is at or below its trigger level; OE on an
 * overrun.  Bytes leave and arrive at the line's speed (ten bits a byte, 8N1): the printer's computer's
 * bytes wait in the wire's queue until the chip's FIFO takes each at its time.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define UART_FIFO       32
#define UART_LINE_TX    0           /* the board's wire to the printer's computer: gpio0 the chip's TX ... */
#define UART_LINE_RX    1           /* ... gpio1 its RX */
#define UART_FUNC       2           /* FUNCSEL of UART0's TX/RX on gpio0/gpio1 */

enum {
    FR_BUSY = 1 << 3, FR_RXFE = 1 << 4, FR_TXFF = 1 << 5, FR_RXFF = 1 << 6, FR_TXFE = 1 << 7,
    INT_RX = 1 << 4, INT_TX = 1 << 5, INT_RT = 1 << 6, INT_OE = 1 << 10,
    CR_UARTEN = 1 << 0, CR_TXE = 1 << 8, CR_RXE = 1 << 9,
    LCRH_FEN = 1 << 4,
};

/* clk_peri, the UARTs' clock: CLK_PERI_CTRL's AUXSRC (Klipper takes clk_sys) */
static double uart_clk(Rp2040 *r)
{
    switch (r->clk_ctrl[6] >> 5 & 7) {
    case 0: return RP2040_HZ;                   /* clk_sys */
    case 2: return 48e6;                        /* pll_usb */
    case 4: return 12e6;                        /* xosc */
    default: return RP2040_HZ;
    }
}

/* one character on the wire: start bit, the data bits LCR_H gives, parity, stop bits */
static int64_t uart_char_ns(Rp2040Uart *u)
{
    double div = u->ibrd + u->fbrd / 64.0;
    int bits = 1 + 5 + (u->lcr_h >> 5 & 3) + (u->lcr_h & 2 ? 1 : 0) + (u->lcr_h & 8 ? 2 : 1);

    if (div < 1) {
        div = 1;
    }
    return (int64_t)(bits * 16 * div * 1e9 / uart_clk(u->r));
}

static int uart_depth(Rp2040Uart *u)
{
    return u->lcr_h & LCRH_FEN ? UART_FIFO : 1;
}

/* IFLS's levels: 1/8, 1/4, 1/2, 3/4, 7/8 of the FIFO */
static int uart_level(Rp2040Uart *u, int sel)
{
    static const int eighths[8] = { 1, 2, 4, 6, 7, 4, 4, 4 };

    return u->lcr_h & LCRH_FEN ? UART_FIFO * eighths[sel & 7] / 8 : 1;
}

/* the wire reaches this UART: it is UART0 and gpio0/gpio1 are switched to it */
static bool uart_wired(Rp2040Uart *u, int pin)
{
    return u->n == 0 && u->r->uart_line_on && funcsel(u->r, pin) == UART_FUNC;
}

static void uart_irq(Rp2040Uart *u)
{
    int n = u->rx_len;

    u->ris &= ~(INT_TX | INT_RX);
    if (u->tx_len <= uart_level(u, u->ifls & 7)) {
        u->ris |= INT_TX;
    }
    if (n && n >= uart_level(u, u->ifls >> 3 & 7)) {
        u->ris |= INT_RX;
    }
    qemu_set_irq(u->irq, !!(u->ris & u->imsc));
}

/* the transmit FIFO's head has gone out on the wire: the next one starts */
static void uart_tx_done(void *opaque)
{
    Rp2040Uart *u = opaque;
    Rp2040 *r = u->r;

    if (!u->tx_len) {
        u->tx_busy = false;
        uart_irq(u);
        return;
    }
    if (uart_wired(u, UART_LINE_TX)) {
        qemu_chr_fe_write_all(&r->uart_chr, &u->tx[0], 1);
        if (r->s->line_bytes) {
            r->s->line_bytes(r->s->board, false, &u->tx[0], 1);
        }
    }
    memmove(u->tx, u->tx + 1, --u->tx_len);
    u->tx_busy = true;
    timer_mod(u->tx_timer, now_ns() + uart_char_ns(u));
    uart_irq(u);
}

/* the receive timeout: 32 bit times (3.2 characters) with bytes in the FIFO and none coming */
static void uart_rt_arm(Rp2040Uart *u)
{
    if (u->rx_len) {
        timer_mod(u->rt_timer, now_ns() + uart_char_ns(u) * 32 / 10);
    } else {
        timer_del(u->rt_timer);
    }
}

static void uart_rt_expired(void *opaque)
{
    Rp2040Uart *u = opaque;

    if (u->rx_len) {
        u->ris |= INT_RT;
        uart_irq(u);
    }
}

/* the wire's next byte reaches the receiver at its time */
static void uart_rx_next(void *opaque)
{
    Rp2040 *r = opaque;
    Rp2040Uart *u = &r->uart[0];
    uint8_t b;

    if (!r->wire_len) {
        r->wire_busy = false;
        qemu_chr_fe_accept_input(&r->uart_chr);
        return;
    }
    b = r->wire[0];
    memmove(r->wire, r->wire + 1, --r->wire_len);
    if (uart_wired(u, UART_LINE_RX) && (u->cr & (CR_UARTEN | CR_RXE)) == (CR_UARTEN | CR_RXE)) {
        if (u->rx_len < uart_depth(u)) {
            u->rx[u->rx_len++] = b;
            if (r->s->line_bytes) {
                r->s->line_bytes(r->s->board, true, &b, 1);
            }
        } else {
            u->rsr |= 8;                        /* overrun: the byte is lost */
            u->ris |= INT_OE;
        }
        uart_rt_arm(u);
        uart_irq(u);
    }
    r->wire_busy = true;
    timer_mod(r->wire_timer, now_ns() + uart_char_ns(u));
    qemu_chr_fe_accept_input(&r->uart_chr);
}

static int uart_can_receive(void *opaque)
{
    Rp2040 *r = opaque;

    return sizeof(r->wire) - r->wire_len;
}

static void uart_receive(void *opaque, const uint8_t *buf, int size)
{
    Rp2040 *r = opaque;

    size = MIN(size, (int)sizeof(r->wire) - r->wire_len);
    memcpy(r->wire + r->wire_len, buf, size);
    r->wire_len += size;
    if (!r->wire_busy) {
        uart_rx_next(r);
    }
}

static uint32_t uart_read(Rp2040Uart *u, unsigned reg)
{
    static const uint8_t ids[8] = { 0x11, 0x10, 0x34, 0x00, 0x0d, 0xf0, 0x05, 0xb1 };
    uint32_t v;

    switch (reg) {
    case 0x000:                                 /* DR */
        if (!u->rx_len) {
            return 0;
        }
        v = u->rx[0] | (u->rsr & 8 ? 1 << 11 : 0);
        memmove(u->rx, u->rx + 1, --u->rx_len);
        u->rsr &= ~8;
        if (!u->rx_len) {
            u->ris &= ~INT_RT;
        }
        uart_rt_arm(u);
        uart_irq(u);
        return v;
    case 0x004: return u->rsr;
    case 0x018:                                 /* FR */
        return (u->rx_len ? 0 : FR_RXFE) | (u->rx_len >= uart_depth(u) ? FR_RXFF : 0) |
               (u->tx_len >= uart_depth(u) ? FR_TXFF : 0) | (u->tx_len || u->tx_busy ? FR_BUSY : FR_TXFE);
    case 0x024: return u->ibrd;
    case 0x028: return u->fbrd;
    case 0x02c: return u->lcr_h;
    case 0x030: return u->cr;
    case 0x034: return u->ifls;
    case 0x038: return u->imsc;
    case 0x03c: return u->ris;
    case 0x040: return u->ris & u->imsc;
    case 0x048: return u->dmacr;
    case 0xfe0 ... 0xffc: return ids[(reg - 0xfe0) / 4];
    }
    return 0;
}

static void uart_write(Rp2040Uart *u, unsigned reg, uint32_t val, uint32_t mask)
{
    switch (reg) {
    case 0x000:                                 /* DR: a byte to send */
        if ((u->cr & (CR_UARTEN | CR_TXE)) != (CR_UARTEN | CR_TXE) || u->tx_len >= uart_depth(u)) {
            return;                             /* (a full FIFO drops it, as the PL011 does) */
        }
        u->tx[u->tx_len++] = val;
        if (!u->tx_busy) {
            uart_tx_done(u);
        }
        uart_irq(u);
        return;
    case 0x004: u->rsr = 0; return;             /* ECR: any write clears the errors */
    case 0x024: u->ibrd = merged(u->ibrd, val, mask) & 0xffff; return;
    case 0x028: u->fbrd = merged(u->fbrd, val, mask) & 0x3f; return;
    case 0x02c:
        u->lcr_h = merged(u->lcr_h, val, mask) & 0xff;
        if (!(u->lcr_h & LCRH_FEN)) {
            u->rx_len = MIN(u->rx_len, 1);
        }
        uart_irq(u);
        return;
    case 0x030: u->cr = merged(u->cr, val, mask) & 0xff87; uart_irq(u); return;
    case 0x034: u->ifls = merged(u->ifls, val, mask) & 0x3f; uart_irq(u); return;
    case 0x038: u->imsc = merged(u->imsc, val, mask) & 0x7ff; uart_irq(u); return;
    case 0x044: u->ris &= ~(val & mask & (INT_RT | INT_OE | 0x38f)); uart_irq(u); return;   /* ICR */
    case 0x048: u->dmacr = merged(u->dmacr, val, mask) & 7; return;
    }
}

static void uart_reset(Rp2040Uart *u)
{
    timer_del(u->tx_timer);
    timer_del(u->rt_timer);
    u->ibrd = u->fbrd = u->lcr_h = u->imsc = u->ris = u->dmacr = u->rsr = 0;
    u->cr = 0x300;                              /* TXE and RXE set, the UART off */
    u->ifls = 0x12;
    u->rx_len = u->tx_len = 0;
    u->tx_busy = false;
    qemu_set_irq(u->irq, 0);
}

static void uart_init(Rp2040 *r, DeviceState *armv7m)
{
    for (int i = 0; i < 2; i++) {
        Rp2040Uart *u = &r->uart[i];

        u->r = r;
        u->n = i;
        u->irq = qdev_get_gpio_in(armv7m, IRQ_UART0 + i);
        u->tx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, uart_tx_done, u);
        u->rt_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, uart_rt_expired, u);
    }
    r->wire_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, uart_rx_next, r);
}

/* The chip's line to the printer's computer is the board's wire on gpio0/gpio1 (UART0's pins): the
 * SKR Pico's header for a Raspberry Pi.  Not called: the chip's line is its USB port (rp2040_init()). */
void rp2040_uart_line(Rp2040 *r, Chardev *line)
{
    r->uart_line_on = true;
    qemu_chr_fe_init(&r->uart_chr, line, &error_fatal);
    qemu_chr_fe_set_handlers(&r->uart_chr, uart_can_receive, uart_receive, NULL, NULL, r, NULL, true);
}
