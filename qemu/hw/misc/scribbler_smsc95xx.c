/*
 * The Ethernet chip of the Raspberry Pi 3 Model B's LAN9514 (SMSC/Microchip LAN9512/LAN9514
 * family, USB ID 0424:ec00): "scribbler-smsc95xx", a USB 2.0 device in the first port of the
 * LAN9514's hub (raspi3b_scribbler.c).  What Linux's smsc95xx driver (and the datasheet's
 * register map) needs of it:
 *
 *   - vendor requests 0xA0 (write a register), 0xA1 (read a register), 0xA2 (statistics: zeroes),
 *     each register 32 bits at the request's wIndex;
 *   - ID_REV 0xEC000002; HW_CFG's and PM_CTRL's resets clear at once; no EEPROM (E2P_CMD ends a
 *     command with its timeout bit, as on the Pi, whose MAC address comes from the device tree);
 *   - the internal PHY (address 1) through MII_ADDR/MII_DATA: BMCR/BMSR/ID (0007:c0c3)/
 *     advertisement/link partner (100 Mb/s full duplex), mode control (17), interrupt source and
 *     mask (29, 30), special control/status (31).  The cable is in while the NIC has a network
 *     behind it: then auto-negotiation completes at once with a 100BASE-TX full-duplex partner;
 *   - INT_STS / INT_EP_CTL and the interrupt endpoint (EP3 IN, 4 bytes of INT_STS) - the PHY's
 *     interrupt (ISF & IM) as INT_STS bit 15, as the chip does;
 *   - receiving (EP1 IN, bulk): each frame as a status word (length, broadcast/multicast, frame
 *     type), HW_CFG.RXDOFF bytes, the frame (padded to 60 bytes), its FCS, with COE_CR's receive
 *     checksum on the 16-bit ones'-complement sum of everything after the Ethernet header, and
 *     padding to 4 bytes; with HW_CFG.BCE several frames up to BURST_CAP packets in one burst, a
 *     burst ended by a short or empty packet;
 *   - the address filter (MAC_CR: promiscuous, all multicast, the hash filter of HASHH/HASHL,
 *     broadcast unless refused, our own address of ADDRH/ADDRL);
 *   - sending (EP2 OUT, bulk): TX command A and B, the data offset, segments, and the transmit
 *     checksum (COE: the 4-byte preamble, the sum's start in its low half, its place in the high);
 *   - MAC_CR.RXEN / TXEN and TX_CFG.ON gate the two directions.
 * Not modelled: flow control frames, VLAN filtering, Wake-on-LAN and suspend, the GPIOs and LEDs,
 * the statistics' counts, the EEPROM (absent on the Pi).
 *
 * Stand-alone test of the plain-C part:
 *   cc -DSCRIBBLER_SMSC95XX_TEST -o /tmp/smsc scribbler_smsc95xx.c && /tmp/smsc
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef SCRIBBLER_SMSC95XX_TEST
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "hw/usb/usb.h"
#include "hw/usb/desc.h"
#include "net/net.h"
#include "migration/vmstate.h"
#include "qemu/module.h"
#include "qom/object.h"
#else
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#endif

/* ---- the chip's own logic, plain C ---- */

#define SM_ID_REV       0x00
#define SM_INT_STS      0x08
#define SM_RX_CFG       0x0c
#define SM_TX_CFG       0x10
#define SM_HW_CFG       0x14
#define SM_RX_FIFO_INF  0x18
#define SM_TX_FIFO_INF  0x1c
#define SM_PM_CTRL      0x20
#define SM_LED_GPIO_CFG 0x24
#define SM_GPIO_CFG     0x28
#define SM_AFC_CFG      0x2c
#define SM_E2P_CMD      0x30
#define SM_E2P_DATA     0x34
#define SM_BURST_CAP    0x38
#define SM_GPIO_WAKE    0x64
#define SM_INT_EP_CTL   0x68
#define SM_BULK_IN_DLY  0x6c
#define SM_MAC_CR       0x100
#define SM_ADDRH        0x104
#define SM_ADDRL        0x108
#define SM_HASHH        0x10c
#define SM_HASHL        0x110
#define SM_MII_ADDR     0x114
#define SM_MII_DATA     0x118
#define SM_FLOW         0x11c
#define SM_VLAN1        0x120
#define SM_VLAN2        0x124
#define SM_WUFF         0x128
#define SM_WUCSR        0x12c
#define SM_COE_CR       0x130
#define SM_REGS         (0x134 / 4)

#define SM_ID_REV_VALUE     0xec000002u

#define SM_INT_PHY          0x00008000u
#define SM_TX_CFG_ON        0x00000004u
#define SM_HW_CFG_SRST      0x00000001u
#define SM_HW_CFG_BCE       0x00000002u
#define SM_HW_CFG_LRST      0x00000008u
#define SM_HW_CFG_RXDOFF(v) (((v) >> 9) & 3)
#define SM_PM_PHY_RST       0x00000010u
#define SM_E2P_BUSY         0x80000000u
#define SM_E2P_TIMEOUT      0x00000400u
#define SM_MAC_RXALL        0x80000000u
#define SM_MAC_MCPAS        0x00080000u
#define SM_MAC_PRMS         0x00040000u
#define SM_MAC_INVFILT      0x00020000u
#define SM_MAC_HPFILT       0x00002000u
#define SM_MAC_BCAST        0x00000800u     /* set: broadcast frames refused */
#define SM_MAC_TXEN         0x00000008u
#define SM_MAC_RXEN         0x00000004u
#define SM_MII_BUSY         0x00000001u
#define SM_MII_WRITE        0x00000002u
#define SM_COE_RX_EN        0x00000001u
#define SM_COE_TX_EN        0x00010000u

#define SM_RX_STS_BCAST     0x00002000u
#define SM_RX_STS_MCAST     0x00000400u
#define SM_RX_STS_FT        0x00000020u
#define SM_TX_A_SIZE        0x000007ffu
#define SM_TX_A_LAST        0x00001000u
#define SM_TX_A_FIRST       0x00002000u
#define SM_TX_B_CSUM        0x00004000u
#define SM_TX_B_LEN         0x000007ffu

#define SM_PHY_ADDR         1
#define SM_FRAME_MAX        1536
#define SM_RX_PER_FRAME     (4 + 3 + SM_FRAME_MAX + 4 + 2 + 3)

typedef struct SmscCore {
    uint32_t reg[SM_REGS];
    uint16_t phy[32];
    bool link;              /* the cable */
    uint32_t int_latched;   /* INT_STS bits other than the PHY's (write 1 to clear) */
    /* sending: what has come of the current frame */
    uint8_t tx[SM_FRAME_MAX + 8 + 4];
    uint32_t tx_len;
    bool tx_csum;
    uint32_t tx_pre;
    /* the bytes of an OUT transfer not yet whole commands */
    uint8_t out[2 * (SM_FRAME_MAX + 16)];
    uint32_t out_len;
} SmscCore;

static uint32_t sm_le32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void sm_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = v;
    p[1] = v >> 8;
    p[2] = v >> 16;
    p[3] = v >> 24;
}

static uint32_t sm_crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffff;

    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) {
            c = (c >> 1) ^ (0xedb88320 & -(c & 1));
        }
    }
    return ~c;
}

/* the 16-bit ones'-complement sum (folded, not inverted) of bytes taken as big-endian words */
static uint16_t sm_sum16(const uint8_t *p, size_t n, uint32_t sum)
{
    for (size_t i = 0; i + 1 < n; i += 2) {
        sum += (uint32_t)p[i] << 8 | p[i + 1];
    }
    if (n & 1) {
        sum += (uint32_t)p[n - 1] << 8;
    }
    while (sum >> 16) {
        sum = (sum & 0xffff) + (sum >> 16);
    }
    return sum;
}

static void sm_phy_reset(SmscCore *c)
{
    memset(c->phy, 0, sizeof(c->phy));
    c->phy[0] = 0x3000;             /* BMCR: 100 Mb/s, auto-negotiation on */
    c->phy[2] = 0x0007;
    c->phy[3] = 0xc0c3;
    c->phy[4] = 0x01e1;             /* advertises 10/100, half/full */
    c->phy[17] = 0x0000;
    c->phy[18] = 0x00e1;            /* special modes: all capable, address 1 */
    c->phy[31] = 0x0040;
}

/* the PHY's view of the cable: status, partner and the interrupt sources it raises */
static void sm_phy_link(SmscCore *c, bool up)
{
    uint16_t bmsr = 0x7809;         /* 100FD/100HD/10FD/10HD capable, extended capability */

    if (c->phy[0] & 0x1000) {
        bmsr |= 0x0008;             /* can auto-negotiate */
    }
    if (up) {
        bmsr |= 0x0004 | 0x0020;    /* link, auto-negotiation complete */
        c->phy[5] = 0x45e1;         /* partner: 10/100 half/full, acknowledged */
        c->phy[6] = 0x0001;
        c->phy[17] |= 0x0002;       /* energy on */
        c->phy[31] = (c->phy[31] & ~0x001c) | (6 << 2) | 0x1000;   /* 100BASE-TX full duplex, done */
    } else {
        c->phy[5] = 0;
        c->phy[6] = 0;
        c->phy[17] &= ~0x0002;
        c->phy[31] &= ~(0x001c | 0x1000);
    }
    if (up != !!(c->phy[1] & 0x0004)) {
        c->phy[29] |= up ? (0x0040 | 0x0080) : 0x0010;     /* AN complete + energy on / link down */
    }
    c->phy[1] = bmsr;
}

static void sm_set_link(SmscCore *c, bool up)
{
    c->link = up;
    sm_phy_link(c, up);
}

static void sm_reset(SmscCore *c)
{
    bool link = c->link;

    memset(c, 0, sizeof(*c));
    c->reg[SM_ID_REV / 4] = SM_ID_REV_VALUE;
    c->reg[SM_ADDRH / 4] = 0x0000ffff;
    c->reg[SM_ADDRL / 4] = 0xffffffff;
    c->reg[SM_AFC_CFG / 4] = 0x00f830a1;
    sm_phy_reset(c);
    sm_set_link(c, link);
    c->phy[29] = 0;
}

static uint32_t sm_int_sts(const SmscCore *c)
{
    uint32_t s = c->int_latched;

    if (c->phy[29] & c->phy[30]) {
        s |= SM_INT_PHY;
    }
    return s;
}

/* what the interrupt endpoint has to say: INT_STS when one of INT_EP_CTL's enabled bits is set */
static bool sm_int_pending(const SmscCore *c, uint32_t *sts)
{
    *sts = sm_int_sts(c);
    return (*sts & c->reg[SM_INT_EP_CTL / 4] & 0x0003ffff) != 0;
}

static uint16_t sm_phy_read(SmscCore *c, int addr, int idx)
{
    uint16_t v;

    if (addr != SM_PHY_ADDR) {
        return 0xffff;              /* nobody there */
    }
    v = c->phy[idx];
    if (idx == 1) {
        sm_phy_link(c, c->link);
        v = c->phy[1];
    } else if (idx == 29) {
        c->phy[29] = 0;             /* read clears */
    }
    return v;
}

static void sm_phy_write(SmscCore *c, int addr, int idx, uint16_t v)
{
    if (addr != SM_PHY_ADDR) {
        return;
    }
    switch (idx) {
    case 0:
        if (v & 0x8000) {           /* reset: the defaults, the cable as it is */
            uint16_t im = c->phy[30];

            sm_phy_reset(c);
            c->phy[30] = im;
            c->phy[1] = 0;
            sm_phy_link(c, c->link);
            return;
        }
        c->phy[0] = v & ~0x0200;    /* restart of auto-negotiation: done at once */
        if (v & 0x0200) {
            c->phy[1] &= ~0x0004;
            sm_phy_link(c, c->link);
        }
        break;
    case 1: case 2: case 3: case 5: case 6: case 29: case 31:
        break;                      /* read-only */
    default:
        c->phy[idx] = v;
        break;
    }
}

static uint32_t sm_read(SmscCore *c, uint32_t off)
{
    if (off & 3 || off / 4 >= SM_REGS) {
        return 0;
    }
    switch (off) {
    case SM_INT_STS:
        return sm_int_sts(c);
    default:
        return c->reg[off / 4];
    }
}

static void sm_write(SmscCore *c, uint32_t off, uint32_t v)
{
    if (off & 3 || off / 4 >= SM_REGS) {
        return;
    }
    switch (off) {
    case SM_ID_REV:
    case SM_RX_FIFO_INF:
    case SM_TX_FIFO_INF:
        break;
    case SM_INT_STS:
        c->int_latched &= ~v;
        break;
    case SM_HW_CFG:
        /* the lite and soft resets end at once (simplified: the registers are kept) */
        c->reg[off / 4] = v & ~(SM_HW_CFG_LRST | SM_HW_CFG_SRST);
        break;
    case SM_PM_CTRL:
        if (v & SM_PM_PHY_RST) {
            uint16_t im = c->phy[30];

            sm_phy_reset(c);
            c->phy[30] = im;
            c->phy[1] = 0;
            sm_phy_link(c, c->link);
            c->phy[29] = 0;
        }
        c->reg[off / 4] = v & ~SM_PM_PHY_RST;
        break;
    case SM_E2P_CMD:
        /* no EEPROM: the command ends with its timeout */
        c->reg[off / 4] = (v & ~SM_E2P_BUSY) | ((v & SM_E2P_BUSY) ? SM_E2P_TIMEOUT : 0);
        break;
    case SM_MII_ADDR: {
        int addr = (v >> 11) & 0x1f, idx = (v >> 6) & 0x1f;

        if (v & SM_MII_BUSY) {
            if (v & SM_MII_WRITE) {
                sm_phy_write(c, addr, idx, c->reg[SM_MII_DATA / 4] & 0xffff);
            } else {
                c->reg[SM_MII_DATA / 4] = sm_phy_read(c, addr, idx);
            }
        }
        c->reg[off / 4] = v & ~SM_MII_BUSY;
        break;
    }
    default:
        c->reg[off / 4] = v;
        break;
    }
}

static void sm_mac(const SmscCore *c, uint8_t *mac)
{
    uint32_t l = c->reg[SM_ADDRL / 4], h = c->reg[SM_ADDRH / 4];

    mac[0] = l;
    mac[1] = l >> 8;
    mac[2] = l >> 16;
    mac[3] = l >> 24;
    mac[4] = h;
    mac[5] = h >> 8;
}

/* whether a frame from the network is taken (MAC_CR's filter) */
static bool sm_accept(const SmscCore *c, const uint8_t *f, size_t len)
{
    uint32_t cr = c->reg[SM_MAC_CR / 4];
    uint8_t mac[6];
    static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

    if (!(cr & SM_MAC_RXEN) || len < 14) {
        return false;
    }
    if (cr & (SM_MAC_PRMS | SM_MAC_RXALL)) {
        return true;
    }
    if (!memcmp(f, bcast, 6)) {
        return !(cr & SM_MAC_BCAST);
    }
    if (f[0] & 1) {
        if (cr & SM_MAC_MCPAS) {
            return true;
        }
        if (cr & SM_MAC_HPFILT) {
            /* Linux's smsc95xx_hash: ether_crc's (the big-endian CRC) top six bits pick one of 64 */
            uint32_t crc = 0xffffffff, bit;
            for (int i = 0; i < 6; i++) {
                uint8_t b = f[i];
                for (int k = 0; k < 8; k++, b >>= 1) {
                    crc = (crc << 1) ^ (((crc >> 31) ^ (b & 1)) ? 0x04c11db7 : 0);
                }
            }
            bit = (crc >> 26) & 0x3f;
            return (bit >= 32 ? c->reg[SM_HASHH / 4] >> (bit - 32) : c->reg[SM_HASHL / 4] >> bit) & 1;
        }
        return false;
    }
    sm_mac(c, mac);
    return !!memcmp(f, mac, 6) == !!(cr & SM_MAC_INVFILT);
}

/*
 * A received frame as it goes up the bulk IN pipe: status word, RXDOFF bytes, the frame (at
 * least 60 bytes), FCS, [checksum], padding to 4.  Returns the bytes written to `out`.
 */
static size_t sm_rx_pack(const SmscCore *c, const uint8_t *f, size_t len, uint8_t *out)
{
    uint32_t off = SM_HW_CFG_RXDOFF(c->reg[SM_HW_CFG / 4]);
    bool coe = c->reg[SM_COE_CR / 4] & SM_COE_RX_EN;
    size_t flen = len < 60 ? 60 : len, size, o = 4;
    uint32_t sts;
    uint32_t fcs;

    if (flen > SM_FRAME_MAX) {
        flen = SM_FRAME_MAX;
    }
    memset(out + 4, 0, off);
    o += off;
    memcpy(out + o, f, len < flen ? len : flen);
    if (len < flen) {
        memset(out + o + len, 0, flen - len);
    }
    fcs = sm_crc32(out + o, flen);
    sm_put_le32(out + o + flen, fcs);
    size = flen + 4;
    if (coe) {
        uint16_t sum = flen > 14 ? sm_sum16(out + o + 14, flen - 14, 0) : 0;

        out[o + size] = sum >> 8;          /* (read by the driver as a native u16: the sum of LE words) */
        out[o + size + 1] = sum;
        size += 2;
    }
    sts = (uint32_t)size << 16;
    if (f[0] & 1) {
        sts |= memcmp(f, "\xff\xff\xff\xff\xff\xff", 6) ? SM_RX_STS_MCAST : SM_RX_STS_BCAST;
    }
    if (((uint32_t)f[12] << 8 | f[13]) > 1500) {
        sts |= SM_RX_STS_FT;
    }
    sm_put_le32(out, sts);
    o += size;
    while ((o - 4) & 3) {      /* the next status word on 4 bytes: (size + RXDOFF) rounded up */
        out[o++] = 0;
    }
    return o;
}

/* bytes of an OUT transfer: whole frames are handed to `send` (end: the transfer ended) */
static void sm_tx(SmscCore *c, const uint8_t *data, size_t len, bool end,
                  void (*send)(void *, const uint8_t *, size_t), void *opaque)
{
    size_t at = 0;

    if (c->out_len + len > sizeof(c->out)) {
        c->out_len = 0;             /* lost sync: start again */
        if (len > sizeof(c->out)) {
            return;
        }
    }
    memcpy(c->out + c->out_len, data, len);
    c->out_len += len;
    while (c->out_len - at >= 8) {
        uint32_t a = sm_le32(c->out + at), b = sm_le32(c->out + at + 4);
        uint32_t size = a & SM_TX_A_SIZE, dofs = (a >> 16) & 0x1f;
        size_t need = 8 + dofs + size;

        if (c->out_len - at < need) {
            break;
        }
        if (a & SM_TX_A_FIRST) {
            c->tx_len = 0;
            c->tx_csum = (b & SM_TX_B_CSUM) && (c->reg[SM_COE_CR / 4] & SM_COE_TX_EN);
        }
        if (c->tx_len + size <= sizeof(c->tx)) {
            memcpy(c->tx + c->tx_len, c->out + at + 8 + dofs, size);
            c->tx_len += size;
        }
        if (a & SM_TX_A_LAST) {
            uint8_t *f = c->tx;
            uint32_t flen = c->tx_len;

            if (c->tx_csum && flen >= 4) {
                /* the preamble (Linux's smsc95xx_calc_csum_preamble): summing starts at its low
                 * half, the sum goes at its high half - offsets in the frame */
                uint32_t pre = sm_le32(f), start = pre & 0xffff, put = pre >> 16;

                f += 4;
                flen -= 4;
                if (start < flen && put + 2 <= flen) {
                    uint16_t sum = ~sm_sum16(f + start, flen - start, 0);

                    f[put] = sum >> 8;
                    f[put + 1] = sum;
                }
            }
            if ((c->reg[SM_MAC_CR / 4] & SM_MAC_TXEN) && (c->reg[SM_TX_CFG / 4] & SM_TX_CFG_ON) && flen) {
                send(opaque, f, flen);
            }
            c->tx_len = 0;
        }
        at += (need + 3) & ~(size_t)3;
        if (at > c->out_len) {
            at = c->out_len;
        }
    }
    memmove(c->out, c->out + at, c->out_len - at);
    c->out_len -= at;
    if (end) {
        c->out_len = 0;
    }
}

#ifndef SCRIBBLER_SMSC95XX_TEST

/* ---- the USB device and its network ---- */

#define TYPE_SCRIBBLER_SMSC95XX "scribbler-smsc95xx"
OBJECT_DECLARE_SIMPLE_TYPE(SmscState, SCRIBBLER_SMSC95XX)

#define SM_RXQ          32

typedef struct SmscFrame {
    uint16_t len;
    uint8_t data[SM_FRAME_MAX];
} SmscFrame;

struct SmscState {
    USBDevice dev;
    NICState *nic;
    NICConf conf;
    SmscCore c;
    SmscFrame rxq[SM_RXQ];
    int rx_head, rx_count;
    uint8_t burst[SM_RX_PER_FRAME * 12];
    uint32_t burst_len, burst_off;
    bool zlp_due;
};

static const USBDescIface sm_iface_hs = {
    .bInterfaceNumber   = 0,
    .bNumEndpoints      = 3,
    .bInterfaceClass    = 0xff,
    .bInterfaceSubClass = 0x00,
    .bInterfaceProtocol = 0xff,
    .eps = (USBDescEndpoint[]) {
        { .bEndpointAddress = USB_DIR_IN | 1, .bmAttributes = USB_ENDPOINT_XFER_BULK, .wMaxPacketSize = 512 },
        { .bEndpointAddress = USB_DIR_OUT | 2, .bmAttributes = USB_ENDPOINT_XFER_BULK, .wMaxPacketSize = 512 },
        { .bEndpointAddress = USB_DIR_IN | 3, .bmAttributes = USB_ENDPOINT_XFER_INT, .wMaxPacketSize = 16,
          .bInterval = 4 },
    },
};

static const USBDescIface sm_iface_fs = {
    .bInterfaceNumber   = 0,
    .bNumEndpoints      = 3,
    .bInterfaceClass    = 0xff,
    .bInterfaceSubClass = 0x00,
    .bInterfaceProtocol = 0xff,
    .eps = (USBDescEndpoint[]) {
        { .bEndpointAddress = USB_DIR_IN | 1, .bmAttributes = USB_ENDPOINT_XFER_BULK, .wMaxPacketSize = 64 },
        { .bEndpointAddress = USB_DIR_OUT | 2, .bmAttributes = USB_ENDPOINT_XFER_BULK, .wMaxPacketSize = 64 },
        { .bEndpointAddress = USB_DIR_IN | 3, .bmAttributes = USB_ENDPOINT_XFER_INT, .wMaxPacketSize = 16,
          .bInterval = 1 },
    },
};

static const USBDescDevice sm_device_hs = {
    .bcdUSB             = 0x0200,
    .bDeviceClass       = 0xff,
    .bDeviceProtocol    = 0xff,
    .bMaxPacketSize0    = 64,
    .bNumConfigurations = 1,
    .confs = (USBDescConfig[]) {
        { .bNumInterfaces = 1, .bConfigurationValue = 1, .bmAttributes = USB_CFG_ATT_ONE | USB_CFG_ATT_SELFPOWER,
          .bMaxPower = 1, .nif = 1, .ifs = &sm_iface_hs },
    },
};

static const USBDescDevice sm_device_fs = {
    .bcdUSB             = 0x0200,
    .bDeviceClass       = 0xff,
    .bDeviceProtocol    = 0xff,
    .bMaxPacketSize0    = 64,
    .bNumConfigurations = 1,
    .confs = (USBDescConfig[]) {
        { .bNumInterfaces = 1, .bConfigurationValue = 1, .bmAttributes = USB_CFG_ATT_ONE | USB_CFG_ATT_SELFPOWER,
          .bMaxPower = 1, .nif = 1, .ifs = &sm_iface_fs },
    },
};

static const USBDescStrings sm_strings = { "" };

static const USBDesc sm_desc = {
    .id = {
        .idVendor  = 0x0424,
        .idProduct = 0xec00,
        .bcdDevice = 0x0200,
    },
    .full = &sm_device_fs,
    .high = &sm_device_hs,
    .str  = sm_strings,
};

static bool sm_cable(SmscState *s)
{
    NetClientState *nc = qemu_get_queue(s->nic);

    return nc->peer && !nc->link_down;
}

static void sm_send(void *opaque, const uint8_t *f, size_t len)
{
    SmscState *s = opaque;

    qemu_send_packet(qemu_get_queue(s->nic), f, len);
}

static void sm_handle_control(USBDevice *dev, USBPacket *p, int request, int value, int index,
                              int length, uint8_t *data)
{
    SmscState *s = SCRIBBLER_SMSC95XX(dev);

    if (usb_desc_handle_control(dev, p, request, value, index, length, data) >= 0) {
        return;
    }
    switch (request) {
    case ((USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE) << 8) | 0xa1:
        if (length < 4) {
            p->status = USB_RET_STALL;
            return;
        }
        sm_put_le32(data, sm_read(&s->c, index));
        p->actual_length = 4;
        return;
    case ((USB_DIR_OUT | USB_TYPE_VENDOR | USB_RECIP_DEVICE) << 8) | 0xa0:
        if (length < 4) {
            p->status = USB_RET_STALL;
            return;
        }
        sm_write(&s->c, index, sm_le32(data));
        if (index == SM_MAC_CR && (s->c.reg[SM_MAC_CR / 4] & SM_MAC_RXEN)) {
            qemu_flush_queued_packets(qemu_get_queue(s->nic));
        }
        return;
    case ((USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE) << 8) | 0xa2:
        memset(data, 0, length);
        p->actual_length = length;
        return;
    default:
        p->status = USB_RET_STALL;
        return;
    }
}

/* the frames waiting, packed as one burst (HW_CFG.BCE: up to BURST_CAP packets; else one frame) */
static void sm_make_burst(SmscState *s, int mps)
{
    uint32_t cap = s->c.reg[SM_BURST_CAP / 4] * (uint32_t)mps;
    bool bce = s->c.reg[SM_HW_CFG / 4] & SM_HW_CFG_BCE;

    s->burst_len = 0;
    s->burst_off = 0;
    while (s->rx_count) {
        SmscFrame *f = &s->rxq[s->rx_head];
        uint8_t one[SM_RX_PER_FRAME];
        size_t n = sm_rx_pack(&s->c, f->data, f->len, one);

        if (s->burst_len && (!bce || s->burst_len + n > cap || s->burst_len + n > sizeof(s->burst))) {
            break;
        }
        memcpy(s->burst + s->burst_len, one, n);
        s->burst_len += n;
        s->rx_head = (s->rx_head + 1) % SM_RXQ;
        s->rx_count--;
    }
    qemu_flush_queued_packets(qemu_get_queue(s->nic));
}

static void sm_handle_data(USBDevice *dev, USBPacket *p)
{
    SmscState *s = SCRIBBLER_SMSC95XX(dev);
    int mps = p->ep->max_packet_size ? p->ep->max_packet_size : 512;

    switch (p->pid) {
    case USB_TOKEN_IN:
        if (p->ep->nr == 1) {
            size_t n;

            if (s->zlp_due) {
                s->zlp_due = false;     /* the burst ended on a whole packet: an empty one ends it */
                return;
            }
            if (!s->burst_len) {
                if (!s->rx_count || !(s->c.reg[SM_MAC_CR / 4] & SM_MAC_RXEN)) {
                    p->status = USB_RET_NAK;
                    return;
                }
                sm_make_burst(s, mps);
            }
            n = MIN(p->iov.size, s->burst_len - s->burst_off);
            usb_packet_copy(p, s->burst + s->burst_off, n);
            s->burst_off += n;
            if (s->burst_off == s->burst_len) {
                s->zlp_due = n == p->iov.size && n % mps == 0;
                s->burst_len = 0;
            }
            return;
        }
        if (p->ep->nr == 3) {
            uint32_t sts;
            uint8_t b[4];

            if (!sm_int_pending(&s->c, &sts)) {
                p->status = USB_RET_NAK;
                return;
            }
            sm_put_le32(b, sts);
            usb_packet_copy(p, b, MIN(p->iov.size, 4));
            return;
        }
        break;
    case USB_TOKEN_OUT:
        if (p->ep->nr == 2) {
            uint8_t buf[2048];
            size_t n = MIN(p->iov.size, sizeof(buf));

            usb_packet_copy(p, buf, n);
            sm_tx(&s->c, buf, n, n % mps != 0 || n == 0, sm_send, s);
            return;
        }
        break;
    }
    p->status = USB_RET_STALL;
}

static bool sm_can_receive(NetClientState *nc)
{
    SmscState *s = qemu_get_nic_opaque(nc);

    return (s->c.reg[SM_MAC_CR / 4] & SM_MAC_RXEN) && s->rx_count < SM_RXQ;
}

static ssize_t sm_receive(NetClientState *nc, const uint8_t *buf, size_t size)
{
    SmscState *s = qemu_get_nic_opaque(nc);
    SmscFrame *f;

    if (!sm_accept(&s->c, buf, size) || size > SM_FRAME_MAX) {
        return size;                /* not for us: gone */
    }
    if (s->rx_count == SM_RXQ) {
        return 0;                   /* full: QEMU keeps it until we flush */
    }
    f = &s->rxq[(s->rx_head + s->rx_count) % SM_RXQ];
    memcpy(f->data, buf, size);
    f->len = size;
    s->rx_count++;
    return size;
}

static void sm_link_changed(NetClientState *nc)
{
    SmscState *s = qemu_get_nic_opaque(nc);

    sm_set_link(&s->c, sm_cable(s));
}

static NetClientInfo sm_net_info = {
    .type = NET_CLIENT_DRIVER_NIC,
    .size = sizeof(NICState),
    .can_receive = sm_can_receive,
    .receive = sm_receive,
    .link_status_changed = sm_link_changed,
};

static void sm_handle_reset(USBDevice *dev)
{
    SmscState *s = SCRIBBLER_SMSC95XX(dev);

    s->c.link = sm_cable(s);
    sm_reset(&s->c);
    s->rx_head = s->rx_count = 0;
    s->burst_len = s->burst_off = 0;
    s->zlp_due = false;
}

static void sm_realize(USBDevice *dev, Error **errp)
{
    SmscState *s = SCRIBBLER_SMSC95XX(dev);

    usb_desc_init(dev);
    qemu_macaddr_default_if_unset(&s->conf.macaddr);
    s->nic = qemu_new_nic(&sm_net_info, &s->conf, object_get_typename(OBJECT(s)),
                          DEVICE(dev)->id, &DEVICE(dev)->mem_reentrancy_guard, s);
    qemu_format_nic_info_str(qemu_get_queue(s->nic), s->conf.macaddr.a);
    sm_handle_reset(dev);
}

static void sm_unrealize(USBDevice *dev)
{
    SmscState *s = SCRIBBLER_SMSC95XX(dev);

    qemu_del_nic(s->nic);
}

static const Property sm_properties[] = {
    DEFINE_NIC_PROPERTIES(SmscState, conf),
};

static const VMStateDescription sm_vmstate = {
    .name = TYPE_SCRIBBLER_SMSC95XX,
    .unmigratable = 1,
};

static void sm_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    USBDeviceClass *uc = USB_DEVICE_CLASS(klass);

    uc->realize        = sm_realize;
    uc->unrealize      = sm_unrealize;
    uc->product_desc   = "LAN9514 Ethernet";
    uc->usb_desc       = &sm_desc;
    uc->handle_reset   = sm_handle_reset;
    uc->handle_control = sm_handle_control;
    uc->handle_data    = sm_handle_data;
    uc->handle_attach  = usb_desc_attach;
    set_bit(DEVICE_CATEGORY_NETWORK, dc->categories);
    dc->desc = "the Raspberry Pi 3 Model B's Ethernet chip (LAN9514, 0424:ec00; smsc95xx)";
    dc->fw_name = "network";
    dc->vmsd = &sm_vmstate;
    device_class_set_props(dc, sm_properties);
}

static const TypeInfo sm_info = {
    .name          = TYPE_SCRIBBLER_SMSC95XX,
    .parent        = TYPE_USB_DEVICE,
    .instance_size = sizeof(SmscState),
    .class_init    = sm_class_init,
};

static void sm_register_types(void)
{
    type_register_static(&sm_info);
}

type_init(sm_register_types)

#else /* SCRIBBLER_SMSC95XX_TEST */

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t sent[4][SM_FRAME_MAX];
static size_t sent_len[4];
static int nsent;

static void collect(void *o, const uint8_t *f, size_t n)
{
    (void)o;
    memcpy(sent[nsent], f, n);
    sent_len[nsent++] = n;
}

static uint16_t mii(SmscCore *c, int idx)
{
    sm_write(c, SM_MII_ADDR, SM_PHY_ADDR << 11 | idx << 6 | SM_MII_BUSY);
    return sm_read(c, SM_MII_DATA);
}

int main(void)
{
    SmscCore c = { .link = true };
    uint8_t out[4096], f[128], cmd[2048];
    size_t n;
    const uint8_t mac[6] = { 0xb8, 0x27, 0xeb, 0x01, 0x02, 0x03 };

    sm_reset(&c);
    CHECK(sm_read(&c, SM_ID_REV) == 0xec000002, "ID_REV");
    /* Linux's reset: lite reset and PHY reset end at once */
    sm_write(&c, SM_HW_CFG, SM_HW_CFG_LRST);
    CHECK(!(sm_read(&c, SM_HW_CFG) & SM_HW_CFG_LRST), "LRST clears");
    sm_write(&c, SM_PM_CTRL, SM_PM_PHY_RST);
    CHECK(!(sm_read(&c, SM_PM_CTRL) & SM_PM_PHY_RST), "PHY_RST clears");
    /* no EEPROM */
    sm_write(&c, SM_E2P_CMD, SM_E2P_BUSY | 1);
    CHECK((sm_read(&c, SM_E2P_CMD) & (SM_E2P_BUSY | SM_E2P_TIMEOUT)) == SM_E2P_TIMEOUT, "EEPROM: timeout");
    /* the PHY */
    CHECK(mii(&c, 2) == 0x0007 && mii(&c, 3) == 0xc0c3, "PHY ID");
    CHECK((mii(&c, 1) & 0x0024) == 0x0024, "link up, AN complete: %x", mii(&c, 1));
    CHECK(mii(&c, 5) == 0x45e1, "partner");
    sm_write(&c, SM_MII_ADDR, 7 << 11 | 2 << 6 | SM_MII_BUSY);
    CHECK(sm_read(&c, SM_MII_DATA) == 0xffff, "no PHY at 7");
    /* PHY interrupt: IM bits 4/6, a link change raises INT_STS.PHY and the interrupt endpoint */
    sm_write(&c, SM_MII_DATA, 0x0050);
    sm_write(&c, SM_MII_ADDR, SM_PHY_ADDR << 11 | 30 << 6 | SM_MII_WRITE | SM_MII_BUSY);
    sm_write(&c, SM_INT_EP_CTL, SM_INT_PHY);
    (void)mii(&c, 29);
    uint32_t sts;
    CHECK(!sm_int_pending(&c, &sts), "nothing pending");
    sm_set_link(&c, false);
    CHECK(sm_int_pending(&c, &sts) && (sts & SM_INT_PHY), "link down: PHY interrupt");
    CHECK(mii(&c, 29) & 0x0010, "ISF link down");
    CHECK(!sm_int_pending(&c, &sts), "read ISF clears it");
    CHECK(!(mii(&c, 1) & 0x0004), "no link");
    sm_set_link(&c, true);
    CHECK(sm_int_pending(&c, &sts) && (mii(&c, 29) & 0x0040), "link up: AN complete");

    /* the address and the filter */
    sm_write(&c, SM_ADDRL, mac[0] | mac[1] << 8 | mac[2] << 16 | (uint32_t)mac[3] << 24);
    sm_write(&c, SM_ADDRH, mac[4] | mac[5] << 8);
    memset(f, 0, sizeof(f));
    memcpy(f, mac, 6);
    f[12] = 0x08;
    f[13] = 0x00;
    CHECK(!sm_accept(&c, f, 60), "receiver off: refused");
    sm_write(&c, SM_MAC_CR, SM_MAC_RXEN | SM_MAC_TXEN);
    CHECK(sm_accept(&c, f, 60), "ours");
    f[5] ^= 1;
    CHECK(!sm_accept(&c, f, 60), "someone else's");
    memset(f, 0xff, 6);
    CHECK(sm_accept(&c, f, 60), "broadcast");
    sm_write(&c, SM_MAC_CR, SM_MAC_RXEN | SM_MAC_TXEN | SM_MAC_BCAST);
    CHECK(!sm_accept(&c, f, 60), "broadcast refused");
    /* multicast 01:00:5e:00:00:fb (mDNS): Linux's hash bit, then the filter */
    {
        const uint8_t mc[6] = { 0x01, 0x00, 0x5e, 0x00, 0x00, 0xfb };
        uint32_t crc = 0xffffffff;
        for (int i = 0; i < 6; i++) {
            uint8_t b = mc[i];
            for (int k = 0; k < 8; k++, b >>= 1) {
                crc = (crc << 1) ^ (((crc >> 31) ^ (b & 1)) ? 0x04c11db7 : 0);
            }
        }
        uint32_t bit = (crc >> 26) & 0x3f;
        memcpy(f, mc, 6);
        sm_write(&c, SM_MAC_CR, SM_MAC_RXEN | SM_MAC_HPFILT);
        CHECK(!sm_accept(&c, f, 60), "hash empty");
        sm_write(&c, bit >= 32 ? SM_HASHH : SM_HASHL, 1u << (bit & 31));
        CHECK(sm_accept(&c, f, 60), "hash bit %u", bit);
    }

    /* receiving: status, RXDOFF 2, frame padded to 60, FCS, checksum, padding */
    sm_write(&c, SM_HW_CFG, 2 << 9);
    sm_write(&c, SM_COE_CR, SM_COE_RX_EN);
    memcpy(f, mac, 6);
    for (int i = 14; i < 42; i++) {
        f[i] = i;
    }
    n = sm_rx_pack(&c, f, 42, out);
    uint32_t st = sm_le32(out);
    CHECK((st >> 16 & 0x3fff) == 60 + 4 + 2, "length %u", st >> 16 & 0x3fff);
    CHECK(!memcmp(out + 6, f, 42) && out[6 + 42] == 0 && out[6 + 59] == 0, "frame after RXDOFF, padded");
    CHECK(sm_le32(out + 6 + 60) == sm_crc32(out + 6, 60), "FCS");
    {
        uint16_t sum = sm_sum16(out + 6 + 14, 46, 0);
        CHECK(out[6 + 64] == (sum >> 8) && out[6 + 65] == (sum & 0xff), "checksum");
    }
    CHECK(n == 4 + 2 + 66 + ((4 - (66 + 2) % 4) % 4), "aligned: %zu", n);
    CHECK((n - 4) % 4 == 0, "next status on 4");

    /* sending: A, B, preamble, frame; checksum put where the preamble says */
    nsent = 0;
    sm_write(&c, SM_TX_CFG, SM_TX_CFG_ON);
    sm_write(&c, SM_MAC_CR, SM_MAC_RXEN | SM_MAC_TXEN);
    sm_write(&c, SM_COE_CR, SM_COE_TX_EN);
    {
        uint8_t fr[60];
        memset(fr, 0, sizeof(fr));
        for (int i = 0; i < 60; i++) {
            fr[i] = i * 7;
        }
        fr[50] = fr[51] = 0;            /* the sum's place, its seed 0 */
        uint32_t pre = (50u << 16) | 34;   /* (insert << 16) | start, as Linux makes it */
        uint32_t len = 4 + 60;
        sm_put_le32(cmd, len | SM_TX_A_FIRST | SM_TX_A_LAST);
        sm_put_le32(cmd + 4, len | SM_TX_B_CSUM);
        sm_put_le32(cmd + 8, pre);
        memcpy(cmd + 12, fr, 60);
        sm_tx(&c, cmd, 40, false, collect, NULL);
        CHECK(nsent == 0, "not whole yet");
        sm_tx(&c, cmd + 40, 12 + 60 - 40, true, collect, NULL);
        CHECK(nsent == 1 && sent_len[0] == 60, "one frame of 60: %d %zu", nsent, sent_len[0]);
        CHECK(sm_sum16(sent[0] + 34, 60 - 34, 0) == 0xffff, "checksum makes the sum 0xffff");
        CHECK(!memcmp(sent[0], fr, 50), "data kept");
    }
    /* two frames in one transfer, the second offset by 2 and not summed; TX off: nothing goes */
    nsent = 0;
    sm_put_le32(cmd, 14 | SM_TX_A_FIRST | SM_TX_A_LAST);
    sm_put_le32(cmd + 4, 14);
    memset(cmd + 8, 0xaa, 14);
    sm_put_le32(cmd + 24, 14 | SM_TX_A_FIRST | SM_TX_A_LAST | (2u << 16));
    sm_put_le32(cmd + 28, 14);
    memset(cmd + 32, 0, 2);
    memset(cmd + 34, 0xbb, 14);
    sm_tx(&c, cmd, 48, true, collect, NULL);
    CHECK(nsent == 2 && sent[0][0] == 0xaa && sent[1][0] == 0xbb && sent_len[1] == 14, "two frames");
    sm_write(&c, SM_TX_CFG, 0);
    nsent = 0;
    sm_tx(&c, cmd, 48, true, collect, NULL);
    CHECK(nsent == 0, "TX off");

    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails != 0;
}
#endif
