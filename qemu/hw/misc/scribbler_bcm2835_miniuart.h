/*
 * The BCM2835's mini UART (AUX block, UART1: the Raspberry Pi's ttyS0) - the register file as the
 * BCM2835 ARM Peripherals manual (section 2.2) describes it and Linux's 8250_bcm2835aux driver
 * uses it.  Plain C, so the stand-alone test runs it; hw/char/bcm2835_aux.c (QEMU's model,
 * patched: patches/qemu-11.1.3.patch) holds the state and the character line.
 *
 * QEMU's model had only the receive FIFO and the interrupt enables: reading the data register
 * with the FIFO empty gave the last byte again; DLAB was not there, so Linux's divisor writes
 * (DLL to the data register, DLM to IER) went out as a byte on the line and into the interrupt
 * enables; LCR, MCR, CNTL, SCRATCH and the baud register were not kept.  Seen on a Raspberry Pi
 * OS shell on ttyS0: characters doubled.  Here:
 *   - IO (0x40): with LCR.DLAB clear, the receive FIFO (8 bytes) / the byte to send; with DLAB
 *     set, the baud register's low byte.  IER (0x44): the enables (bit 0 receive, bit 1 send,
 *     as a 16550's - the manual's swap of the two is its known erratum) / with DLAB, the high byte.
 *   - IIR (0x48): bit 0 clear when an interrupt is pending, bits 2:1 = 2 receive, 1 send
 *     (receive first), bits 7:6 always set (FIFOs on).  Writing bit 1 / bit 2 clears the
 *     receive / send FIFO.
 *   - LCR (0x4C): bit 0 8-bit (7-bit otherwise: the top bit of each byte cleared), bit 6 break,
 *     bit 7 DLAB.  MCR (0x50) bit 1 RTS.  SCRATCH (0x5C) is kept.
 *   - LSR (0x54): bit 0 data ready, bit 1 receive overrun (cleared by reading), bit 5 send FIFO
 *     can take a byte, bit 6 sender idle.  The send FIFO is emptied onto the line at once
 *     (QEMU's character back end takes it whole), so bits 5 and 6 read set.
 *   - CNTL (0x60): bit 0 receiver on, bit 1 sender on (both after reset).  Bytes arriving while
 *     the receiver is off are lost, bytes written while the sender is off wait in the FIFO.
 *   - STAT (0x64): its bits and the FIFO levels (19:16 receive, 27:24 send).
 *   - BAUD (0x68): 16 bits; the line's rate is the system clock / (8 * (BAUD + 1)).
 *   - AUX_ENABLES bit 0 switches the mini UART on (off: its registers are not reachable, as on
 *     the chip; the firmware leaves it on when enable_uart=1).
 * Not modelled: CTS/RTS automatic flow control, the RTS/CTS levels of CNTL bits 2-7, break on
 * the line, 7-bit framing on the line (only the data's top bit is cleared).
 *
 * Stand-alone test: cc -DSCRIBBLER_MINIUART_TEST -x c -o /tmp/mu scribbler_bcm2835_miniuart.h && /tmp/mu
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef SCRIBBLER_BCM2835_MINIUART_H
#define SCRIBBLER_BCM2835_MINIUART_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define MU_FIFO         8

/* offsets in the AUX block */
#define MU_AUX_IRQ      0x00
#define MU_AUX_ENABLES  0x04
#define MU_IO           0x40
#define MU_IER          0x44
#define MU_IIR          0x48
#define MU_LCR          0x4c
#define MU_MCR          0x50
#define MU_LSR          0x54
#define MU_MSR          0x58
#define MU_SCRATCH      0x5c
#define MU_CNTL         0x60
#define MU_STAT         0x64
#define MU_BAUD         0x68

#define MU_IER_RX       0x01
#define MU_IER_TX       0x02
#define MU_LCR_8BIT     0x01
#define MU_LCR_DLAB     0x80
#define MU_CNTL_RX      0x01
#define MU_CNTL_TX      0x02

typedef struct MiniUart {
    uint8_t rx[MU_FIFO], rx_pos, rx_count;
    uint8_t tx[MU_FIFO], tx_count;      /* waiting while the sender is off */
    uint8_t ier, lcr, mcr, scratch, cntl;
    uint16_t baud;
    bool overrun;
    bool enabled;                       /* AUX_ENABLES bit 0 */
} MiniUart;

static inline void mu_reset(MiniUart *m)
{
    memset(m, 0, sizeof(*m));
    m->cntl = MU_CNTL_RX | MU_CNTL_TX;
    m->enabled = true;                  /* the firmware's enable_uart=1 leaves it on */
}

/* what can be taken from the line now */
static inline int mu_rx_space(const MiniUart *m)
{
    return m->enabled && (m->cntl & MU_CNTL_RX) ? MU_FIFO - m->rx_count : 0;
}

/* a byte from the line */
static inline void mu_rx_put(MiniUart *m, uint8_t b)
{
    if (!m->enabled || !(m->cntl & MU_CNTL_RX)) {
        return;                         /* receiver off: lost */
    }
    if (m->rx_count == MU_FIFO) {
        m->overrun = true;
        return;
    }
    m->rx[(m->rx_pos + m->rx_count) % MU_FIFO] = b;
    m->rx_count++;
}

static inline bool mu_irq(const MiniUart *m)
{
    if (!m->enabled) {
        return false;
    }
    return ((m->ier & MU_IER_RX) && m->rx_count) || ((m->ier & MU_IER_TX) && m->tx_count < MU_FIFO);
}

/* the line's rate (bits per second) at the system clock `clk_hz` */
static inline uint32_t mu_rate(const MiniUart *m, uint64_t clk_hz)
{
    return (uint32_t)(clk_hz / (8ull * ((uint32_t)m->baud + 1)));
}

/* takes what waits to be sent, if the sender is on: the bytes, how many */
static inline int mu_tx_take(MiniUart *m, uint8_t *out)
{
    int n = 0;

    if (m->enabled && (m->cntl & MU_CNTL_TX)) {
        n = m->tx_count;
        memcpy(out, m->tx, n);
        m->tx_count = 0;
    }
    return n;
}

static inline uint32_t mu_read(MiniUart *m, uint32_t off)
{
    uint32_t r;

    if (off == MU_AUX_IRQ) {
        return mu_irq(m);
    }
    if (off == MU_AUX_ENABLES) {
        return m->enabled;
    }
    if (!m->enabled) {
        return 0;
    }
    switch (off) {
    case MU_IO:
        if (m->lcr & MU_LCR_DLAB) {
            return m->baud & 0xff;
        }
        if (!m->rx_count) {
            return 0;                   /* nothing there: not the last byte again */
        }
        r = m->rx[m->rx_pos];
        m->rx_pos = (m->rx_pos + 1) % MU_FIFO;
        m->rx_count--;
        return (m->lcr & MU_LCR_8BIT) ? r : (r & 0x7f);
    case MU_IER:
        return (m->lcr & MU_LCR_DLAB) ? (m->baud >> 8) : (0xc0 | m->ier);    /* (bits 7:6 read set) */
    case MU_IIR:
        r = 0xc0;
        if ((m->ier & MU_IER_RX) && m->rx_count) {
            r |= 0x04;
        } else if ((m->ier & MU_IER_TX) && m->tx_count < MU_FIFO) {
            r |= 0x02;
        } else {
            r |= 0x01;
        }
        return r;
    case MU_LCR:
        return m->lcr;
    case MU_MCR:
        return m->mcr;
    case MU_LSR:
        r = 0;
        if (m->rx_count) {
            r |= 0x01;
        }
        if (m->overrun) {
            r |= 0x02;
            m->overrun = false;
        }
        if (m->tx_count < MU_FIFO) {
            r |= 0x20;
        }
        if (!m->tx_count) {
            r |= 0x40;
        }
        return r;
    case MU_MSR:
        return 0;                       /* CTS not driven (bit 5) */
    case MU_SCRATCH:
        return m->scratch;
    case MU_CNTL:
        return m->cntl;
    case MU_STAT:
        r = 0;
        if (m->rx_count) {
            r |= 1u << 0;               /* symbol available */
        }
        if (m->tx_count < MU_FIFO) {
            r |= 1u << 1;               /* space available */
        }
        if (!m->rx_count) {
            r |= 1u << 2;               /* receiver idle */
        }
        if (!m->tx_count) {
            r |= (1u << 3) | (1u << 8) | (1u << 9);    /* sender idle, FIFO empty, done */
        }
        if (m->overrun) {
            r |= 1u << 4;
        }
        if (m->tx_count == MU_FIFO) {
            r |= 1u << 5;
        }
        r |= (uint32_t)m->rx_count << 16;
        r |= (uint32_t)m->tx_count << 24;
        return r;
    case MU_BAUD:
        return m->baud;
    default:
        return 0;
    }
}

/* returns true when something was put to be sent (mu_tx_take) */
static inline bool mu_write(MiniUart *m, uint32_t off, uint32_t v)
{
    if (off == MU_AUX_ENABLES) {
        m->enabled = v & 1;
        return false;
    }
    if (!m->enabled) {
        return false;
    }
    switch (off) {
    case MU_IO:
        if (m->lcr & MU_LCR_DLAB) {
            m->baud = (m->baud & 0xff00) | (v & 0xff);
            return false;
        }
        if (m->tx_count < MU_FIFO) {
            m->tx[m->tx_count++] = (m->lcr & MU_LCR_8BIT) ? (v & 0xff) : (v & 0x7f);
            return true;
        }
        return false;                   /* FIFO full: lost, as on the chip */
    case MU_IER:
        if (m->lcr & MU_LCR_DLAB) {
            m->baud = (m->baud & 0x00ff) | ((v & 0xff) << 8);
        } else {
            m->ier = v & 0x03;
        }
        return false;
    case MU_IIR:
        if (v & 0x02) {
            m->rx_count = 0;
            m->rx_pos = 0;
        }
        if (v & 0x04) {
            m->tx_count = 0;
        }
        return false;
    case MU_LCR:
        m->lcr = v & 0xc3;
        return false;
    case MU_MCR:
        m->mcr = v & 0x02;
        return false;
    case MU_SCRATCH:
        m->scratch = v;
        return false;
    case MU_CNTL:
        m->cntl = v & 0xff;
        return m->tx_count && (m->cntl & MU_CNTL_TX);
    case MU_BAUD:
        m->baud = v & 0xffff;
        return false;
    default:
        return false;
    }
}

#ifdef SCRIBBLER_MINIUART_TEST
#include <stdio.h>
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    MiniUart m;
    uint8_t out[MU_FIFO];

    mu_reset(&m);
    CHECK(mu_read(&m, MU_AUX_ENABLES) == 1 && mu_read(&m, MU_CNTL) == 3, "on after reset, both directions");
    CHECK(mu_read(&m, MU_LSR) == 0x60, "LSR idle %x", mu_read(&m, MU_LSR));
    CHECK(mu_read(&m, MU_IIR) == 0xc1, "no interrupt %x", mu_read(&m, MU_IIR));

    /* the empty FIFO does not give the last byte again (the doubled characters) */
    mu_rx_put(&m, 'g');
    mu_write(&m, MU_LCR, 3);
    CHECK(mu_read(&m, MU_IO) == 'g', "byte");
    CHECK(mu_read(&m, MU_IO) == 0 && !(mu_read(&m, MU_LSR) & 1), "empty: 0, no data ready");

    /* Linux 8250 divisor: DLAB, DLL to IO, DLM to IER - not a byte on the line, not the enables */
    mu_write(&m, MU_IER, MU_IER_RX);
    mu_write(&m, MU_LCR, 0x83);
    CHECK(!mu_write(&m, MU_IO, 0x0e), "DLL is not sent");
    mu_write(&m, MU_IER, 0x01);
    mu_write(&m, MU_LCR, 0x03);
    CHECK(m.baud == 0x010e && mu_read(&m, MU_BAUD) == 0x010e, "baud %x", m.baud);
    CHECK((mu_read(&m, MU_IER) & 3) == MU_IER_RX, "enables kept: %x", mu_read(&m, MU_IER));
    CHECK(mu_rate(&m, 250000000) == 115313, "rate at 250 MHz: %u", mu_rate(&m, 250000000));
    mu_write(&m, MU_BAUD, 269);
    CHECK(mu_rate(&m, 250000000) == 115740, "BAUD 269 at 250 MHz: %u", mu_rate(&m, 250000000));

    /* sending */
    CHECK(mu_write(&m, MU_IO, 'A') && mu_tx_take(&m, out) == 1 && out[0] == 'A', "send");
    CHECK(mu_read(&m, MU_LSR) & 0x40, "idle again");

    /* receive interrupt before send; FIFO of eight; overrun */
    mu_write(&m, MU_IER, MU_IER_RX | MU_IER_TX);
    CHECK(mu_read(&m, MU_IIR) == 0xc2 && mu_irq(&m), "send interrupt while the FIFO has room");
    for (int i = 0; i < 9; i++) {
        mu_rx_put(&m, '0' + i);
    }
    CHECK(mu_rx_space(&m) == 0 && mu_read(&m, MU_IIR) == 0xc4, "receive first %x", mu_read(&m, MU_IIR));
    CHECK((mu_read(&m, MU_STAT) >> 16 & 0xf) == 8, "STAT rx level %x", mu_read(&m, MU_STAT));
    CHECK(mu_read(&m, MU_LSR) & 2, "overrun");
    CHECK(!(mu_read(&m, MU_LSR) & 2), "overrun cleared by reading LSR");
    CHECK(mu_read(&m, MU_IO) == '0', "oldest first");
    mu_write(&m, MU_IIR, 0x02);
    CHECK(!(mu_read(&m, MU_LSR) & 1), "receive FIFO cleared");

    /* 7-bit */
    mu_write(&m, MU_LCR, 0);
    mu_rx_put(&m, 0xe1);
    CHECK(mu_read(&m, MU_IO) == 0x61, "7-bit data");
    mu_write(&m, MU_LCR, 3);

    /* sender off: bytes wait; on: they go */
    mu_write(&m, MU_CNTL, MU_CNTL_RX);
    mu_write(&m, MU_IO, 'x');
    mu_write(&m, MU_IO, 'y');
    CHECK(mu_tx_take(&m, out) == 0 && !(mu_read(&m, MU_LSR) & 0x40), "waiting while off");
    CHECK(mu_write(&m, MU_CNTL, 3) && mu_tx_take(&m, out) == 2 && out[1] == 'y', "sent once on");

    /* receiver off: lost */
    mu_write(&m, MU_CNTL, MU_CNTL_TX);
    mu_rx_put(&m, 'z');
    CHECK(mu_rx_space(&m) == 0 && !(mu_read(&m, MU_LSR) & 1), "receiver off");
    mu_write(&m, MU_CNTL, 3);

    /* scratch, MCR */
    mu_write(&m, MU_SCRATCH, 0x5a);
    mu_write(&m, MU_MCR, 0xff);
    CHECK(mu_read(&m, MU_SCRATCH) == 0x5a && mu_read(&m, MU_MCR) == 2, "scratch, MCR");

    /* switched off in AUX_ENABLES: no interrupt, registers not reachable */
    mu_rx_put(&m, 'q');
    mu_write(&m, MU_AUX_ENABLES, 0);
    CHECK(!mu_irq(&m) && mu_read(&m, MU_LSR) == 0 && mu_read(&m, MU_AUX_IRQ) == 0, "off");
    mu_write(&m, MU_AUX_ENABLES, 1);
    CHECK(mu_read(&m, MU_IO) == 'q', "kept while off");

    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails != 0;
}
#endif
#endif
