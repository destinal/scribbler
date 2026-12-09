/*
 * Serial Wire Debug, as far as reading and writing a chip's flash needs it (docs/swd.md).
 *
 * A printer's board and its controller chips are separate emulators.  The two wires of a chip's
 * debug port (SWCLK, SWDIO) are pins of the board's computer, bit-banged by its system; the
 * debug port itself belongs to the chip.  So the model is in three parts:
 *
 *   SwdWire   the wire, on the board's side: takes SWCLK's rising edges with what the host
 *             drives on SWDIO, finds line resets, the JTAG-to-SWD sequence and requests, checks
 *             the request's parity, and drives SWDIO for the chip (ACK, read data, parity);
 *   SwdLink   one transaction at a time between the two emulators, through a small shared file
 *             (like the reset and supply lines: scribbler_chip_lines.h);
 *   SwdDp     the chip's side: an ARM SW-DP (DPv1) with one MEM-AP, whose memory accesses go to
 *             the chip's address space through two functions of the chip's model.
 *
 * Carrying whole transactions instead of single edges is what keeps a flash read fast; the
 * bits on the two pins are exact all the same, since everything the chip would put on SWDIO in
 * a transaction is known once its ACK is.
 *
 * Scope and sources: ARM Debug Interface v5 (IHI 0031) for the wire protocol, the DP and the
 * MEM-AP; ARMv7-M (DDI 0403) for the core's debug registers, which the chip's model handles.
 * Not modelled: JTAG, the SWO pin, WAIT (every access completes before the next request could
 * come), packed transfers, the pushed-compare modes, the overrun detection's data phase.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_MISC_SCRIBBLER_SWD_H
#define HW_MISC_SCRIBBLER_SWD_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define SWD_LINK_FILE   "world.swd"

#define SWD_ACK_OK      1
#define SWD_ACK_WAIT    2
#define SWD_ACK_FAULT   4
#define SWD_ACK_NONE    0       /* the chip does not drive the line: the host reads the pull-up */

/* what the wire hands the debug port */
enum {
    SWD_OP_LINE_RESET = 1,      /* 50 or more clocks with SWDIO high */
    SWD_OP_REQUEST,             /* arg: bit 0 APnDP, bit 1 RnW, bits 3-2 A[3:2].  Answer: ack; data for a read */
    SWD_OP_WDATA,               /* arg: the 32 bits of a write; extra: 1 if their parity bit was right */
};

/* ---------------------------------------------------------------- the debug port (chip's side) */

typedef struct SwdDp SwdDp;

typedef struct SwdTarget {
    void *opaque;
    /* an access of 1, 2 or 4 bytes to the chip's memory as its debug access port makes it; false: a bus error */
    bool (*mem_read)(void *opaque, uint32_t addr, unsigned size, uint32_t *val);
    bool (*mem_write)(void *opaque, uint32_t addr, unsigned size, uint32_t val);
} SwdTarget;

/* DP CTRL/STAT */
#define SWD_ORUNDETECT      (1u << 0)
#define SWD_STICKYORUN      (1u << 1)
#define SWD_STICKYCMP       (1u << 4)
#define SWD_STICKYERR       (1u << 5)
#define SWD_READOK          (1u << 6)
#define SWD_WDATAERR        (1u << 7)
#define SWD_CDBGRSTREQ      (1u << 26)
#define SWD_CDBGPWRUPREQ    (1u << 28)
#define SWD_CDBGPWRUPACK    (1u << 29)
#define SWD_CSYSPWRUPREQ    (1u << 30)
#define SWD_CSYSPWRUPACK    (1u << 31)
#define SWD_STICKY          (SWD_STICKYORUN | SWD_STICKYCMP | SWD_STICKYERR | SWD_WDATAERR)

/* MEM-AP CSW */
#define SWD_CSW_SIZE        7u
#define SWD_CSW_ADDRINC     (3u << 4)
#define SWD_CSW_DEVICEEN    (1u << 6)

struct SwdDp {
    SwdTarget t;
    uint32_t idcode;            /* DPIDR */
    uint32_t ap_idr;            /* the MEM-AP's IDR */
    uint32_t ap_base;           /* ... and its BASE: the chip's ROM table */
    uint32_t tar_wrap;          /* the address bits that TAR's increment carries through (mask) */

    bool fresh;                 /* after a line reset: only DPIDR may be read */
    bool locked;                /* something other than DPIDR was asked first after a line reset: deaf until the next */
    uint32_t ctrl_stat, select, dlcr;
    uint32_t rdbuff;            /* the last AP read's result, given with the next AP read or by RDBUFF */
    uint32_t resend;            /* the last read's data as sent */
    uint32_t csw, tar;
    /* a write whose data is still to come */
    bool w_pending, w_ap;
    unsigned w_a;
    /* counters, for the chip's own report */
    uint64_t n_requests, n_faults, n_mem_reads, n_mem_writes, n_mem_errors, n_line_resets;
};

static inline void swd_dp_power_on(SwdDp *dp)
{
    dp->fresh = false;
    dp->locked = true;          /* (the wire's side also waits for the JTAG-to-SWD sequence and a line reset) */
    dp->ctrl_stat = dp->select = dp->dlcr = 0;
    dp->rdbuff = dp->resend = 0;
    dp->csw = 0x23000002 | SWD_CSW_DEVICEEN;    /* 32-bit, no increment; the access as a debugger's (HPROT, MasterType) */
    dp->tar = 0;
    dp->w_pending = false;
}

static inline void swd_dp_init(SwdDp *dp, const SwdTarget *t, uint32_t idcode, uint32_t ap_idr, uint32_t ap_base, uint32_t tar_wrap)
{
    memset(dp, 0, sizeof(*dp));
    dp->t = *t;
    dp->idcode = idcode;
    dp->ap_idr = ap_idr;
    dp->ap_base = ap_base;
    dp->tar_wrap = tar_wrap;
    swd_dp_power_on(dp);
}

static inline unsigned swd_ap_size(const SwdDp *dp)
{
    unsigned sz = dp->csw & SWD_CSW_SIZE;

    return sz > 2 ? 4 : 1u << sz;          /* (a size the access port has not: taken as 32 bits) */
}

static inline void swd_ap_advance(SwdDp *dp)
{
    if ((dp->csw & SWD_CSW_ADDRINC) == (1u << 4)) {
        uint32_t next = dp->tar + swd_ap_size(dp);

        dp->tar = (dp->tar & ~dp->tar_wrap) | (next & dp->tar_wrap);
    }
}

/* the debug domain must have been asked to power up before an access port works */
static inline bool swd_ap_powered(const SwdDp *dp)
{
    return dp->ctrl_stat & SWD_CDBGPWRUPACK;
}

static inline uint32_t swd_mem_read(SwdDp *dp, uint32_t addr)
{
    unsigned size = swd_ap_size(dp), lane = (addr & 3 & ~(size - 1)) * 8;
    uint32_t v = 0;

    dp->n_mem_reads++;
    if (!swd_ap_powered(dp) || !dp->t.mem_read(dp->t.opaque, addr & ~(size - 1), size, &v)) {
        dp->ctrl_stat |= SWD_STICKYERR;
        dp->n_mem_errors++;
        return 0;
    }
    return size == 4 ? v : (v & (size == 1 ? 0xff : 0xffff)) << lane;       /* in its byte lanes */
}

static inline void swd_mem_write(SwdDp *dp, uint32_t addr, uint32_t val)
{
    unsigned size = swd_ap_size(dp), lane = (addr & 3 & ~(size - 1)) * 8;

    dp->n_mem_writes++;
    if (size != 4) {
        val = (val >> lane) & (size == 1 ? 0xff : 0xffff);
    }
    if (!swd_ap_powered(dp) || !dp->t.mem_write(dp->t.opaque, addr & ~(size - 1), size, val)) {
        dp->ctrl_stat |= SWD_STICKYERR;
        dp->n_mem_errors++;
    }
}

/* an AP register read: (bank << 4 | A) of the selected AP */
static inline uint32_t swd_ap_read(SwdDp *dp, unsigned reg)
{
    uint32_t v;

    if (dp->select >> 24) {
        return 0;                               /* no such access port: its registers read as zero */
    }
    switch (reg) {
    case 0x00: return dp->csw;
    case 0x04: return dp->tar;
    case 0x0c:
        v = swd_mem_read(dp, dp->tar);
        if (!(dp->ctrl_stat & SWD_STICKYERR)) {
            swd_ap_advance(dp);
        }
        return v;
    case 0x10: case 0x14: case 0x18: case 0x1c:            /* BD0-3: the four words at TAR's 16 bytes */
        {
            uint32_t keep = dp->csw;

            dp->csw = (dp->csw & ~SWD_CSW_SIZE) | 2;
            v = swd_mem_read(dp, (dp->tar & ~0xfu) | (reg & 0xc));
            dp->csw = keep;
            return v;
        }
    case 0xf4: return 0;                        /* CFG: little-endian */
    case 0xf8: return dp->ap_base;
    case 0xfc: return dp->ap_idr;
    }
    return 0;
}

static inline void swd_ap_write(SwdDp *dp, unsigned reg, uint32_t val)
{
    if (dp->select >> 24) {
        return;
    }
    switch (reg) {
    case 0x00:
        /* kept: DbgSwEnable, Prot, AddrInc, Size; DeviceEn reads 1; a transfer is never in progress */
        dp->csw = (val & (0xff000000u | SWD_CSW_ADDRINC | SWD_CSW_SIZE)) | SWD_CSW_DEVICEEN;
        break;
    case 0x04:
        dp->tar = val;
        break;
    case 0x0c:
        swd_mem_write(dp, dp->tar, val);
        if (!(dp->ctrl_stat & SWD_STICKYERR)) {
            swd_ap_advance(dp);
        }
        break;
    case 0x10: case 0x14: case 0x18: case 0x1c:
        {
            uint32_t keep = dp->csw;

            dp->csw = (dp->csw & ~SWD_CSW_SIZE) | 2;
            swd_mem_write(dp, (dp->tar & ~0xfu) | (reg & 0xc), val);
            dp->csw = keep;
        }
        break;
    }
}

static inline void swd_dp_line_reset(SwdDp *dp)
{
    /* the wire's state only: the registers keep their values (CTRL/STAT, SELECT, the access port's) */
    dp->fresh = true;
    dp->locked = false;
    dp->w_pending = false;
    dp->dlcr = 0;
    dp->n_line_resets++;
}

/* A request's eight bits have come (parity right).  Returns the ACK; *data for a read answered OK. */
static inline unsigned swd_dp_request(SwdDp *dp, unsigned arg, uint32_t *data)
{
    bool ap = arg & 1, rnw = arg & 2;
    unsigned a = (arg >> 2 & 3) << 2;

    dp->w_pending = false;
    dp->n_requests++;
    if (dp->locked) {
        return SWD_ACK_NONE;
    }
    if (dp->fresh) {
        if (ap || !rnw || a != 0) {
            dp->locked = true;                  /* after a line reset the first thing must be a read of DPIDR */
            return SWD_ACK_NONE;
        }
        dp->fresh = false;
    }
    /* with a sticky flag set, only DPIDR and CTRL/STAT can be read and ABORT written */
    if ((dp->ctrl_stat & SWD_STICKY) &&
        !(!ap && rnw && (a == 0 || (a == 4 && !(dp->select & 1)))) && !(!ap && !rnw && a == 0)) {
        dp->n_faults++;
        return SWD_ACK_FAULT;
    }
    if (!rnw) {
        dp->w_pending = true;
        dp->w_ap = ap;
        dp->w_a = a;
        return SWD_ACK_OK;
    }
    if (ap) {
        /* posted: this read's answer is the one before's result; its own comes with the next, or from RDBUFF */
        *data = dp->rdbuff;
        dp->rdbuff = swd_ap_read(dp, (dp->select & 0xf0) | a);
        dp->ctrl_stat = (dp->ctrl_stat & ~SWD_READOK) | (dp->ctrl_stat & SWD_STICKYERR ? 0 : SWD_READOK);
    } else {
        switch (a) {
        case 0x0: *data = dp->idcode; break;
        case 0x4: *data = dp->select & 1 ? dp->dlcr : dp->ctrl_stat; break;
        case 0x8: *data = dp->resend; break;
        default: *data = dp->rdbuff; break;
        }
    }
    if (ap || a != 0x8) {
        dp->resend = *data;
    }
    return SWD_ACK_OK;
}

/* the data of the write that was acknowledged */
static inline void swd_dp_wdata(SwdDp *dp, uint32_t val, bool parity_ok)
{
    if (!dp->w_pending) {
        return;
    }
    dp->w_pending = false;
    if (!parity_ok) {
        dp->ctrl_stat |= SWD_WDATAERR;          /* the write is not done */
        return;
    }
    if (dp->w_ap) {
        swd_ap_write(dp, (dp->select & 0xf0) | dp->w_a, val);
        return;
    }
    switch (dp->w_a) {
    case 0x0:                                   /* ABORT: clears the sticky flags */
        dp->ctrl_stat &= ~((val & 2 ? SWD_STICKYCMP : 0) | (val & 4 ? SWD_STICKYERR : 0) |
                           (val & 8 ? SWD_WDATAERR : 0) | (val & 16 ? SWD_STICKYORUN : 0));
        break;
    case 0x4:
        if (dp->select & 1) {
            dp->dlcr = val & 0x300;             /* the turnaround's length: kept, one period is what is played */
        } else {
            uint32_t rw = SWD_ORUNDETECT | 0xc | 0xf00 | 0xfff000 | SWD_CDBGRSTREQ | SWD_CDBGPWRUPREQ | SWD_CSYSPWRUPREQ;

            dp->ctrl_stat = (dp->ctrl_stat & ~rw) | (val & rw);
            /* the power domains answer at once; no debug reset is there to acknowledge */
            dp->ctrl_stat = (dp->ctrl_stat & ~(SWD_CDBGPWRUPACK | SWD_CSYSPWRUPACK)) |
                            (val & SWD_CDBGPWRUPREQ ? SWD_CDBGPWRUPACK : 0) | (val & SWD_CSYSPWRUPREQ ? SWD_CSYSPWRUPACK : 0);
        }
        break;
    case 0x8:
        dp->select = val & 0xff0000f1u;
        break;
    }
}

/* the three operations by number, as they come over the link */
static inline unsigned swd_dp_op(SwdDp *dp, unsigned op, uint32_t arg, uint32_t extra, uint32_t *data)
{
    switch (op) {
    case SWD_OP_LINE_RESET: swd_dp_line_reset(dp); return SWD_ACK_OK;
    case SWD_OP_REQUEST: return swd_dp_request(dp, arg, data);
    case SWD_OP_WDATA: swd_dp_wdata(dp, arg, extra & 1); return SWD_ACK_OK;
    }
    return SWD_ACK_NONE;
}

/* ---------------------------------------------------------------- the link between the two emulators */

/*
 * One transaction at a time.  The board fills op, arg, extra and t_ns and then counts `asked` up;
 * the chip does it, fills ack and data and sets `done` to `asked`.  `there`: a chip's emulator
 * serves the file (it counts up while it does); `power`: how often the chip's debug port has
 * lost its power (the wire then waits for the JTAG-to-SWD sequence again).  Every word is read
 * and written atomically.
 */
typedef struct SwdLink {
    uint32_t there;
    uint32_t power;
    uint32_t asked, done;
    uint32_t op, arg, extra;
    uint32_t ack, data;
    uint32_t t_lo, t_hi;            /* the board's time, ns */
} SwdLink;

/* ---------------------------------------------------------------- the wire (board's side) */

typedef unsigned (*SwdXfer)(void *opaque, unsigned op, uint32_t arg, uint32_t extra, uint32_t *data);

typedef struct SwdWire {
    SwdXfer xfer;
    void *opaque;
    bool selected;              /* the JTAG-to-SWD sequence has come since the chip's power-on */
    unsigned ones;              /* clocks with SWDIO high in a row */
    int seq_n;                  /* bits of a possible JTAG-to-SWD sequence taken (-1: none under way) */
    uint32_t seq;
    enum { SWD_W_IDLE, SWD_W_REQ, SWD_W_TRN_ACK, SWD_W_ACK, SWD_W_RDATA, SWD_W_TRN_W, SWD_W_WDATA, SWD_W_TRN_END } st;
    unsigned n;                 /* bits of the phase done */
    uint32_t req, data, ack;
    unsigned par;
    bool rnw;
    bool bad;                   /* a request with a wrong parity, stop or park bit came: deaf until a line reset */
    /* SWDIO from the chip's side, valid after each clock: driven or let go (the pull-up then has it) */
    bool drive, level;
} SwdWire;

static inline void swd_wire_init(SwdWire *w, SwdXfer xfer, void *opaque)
{
    memset(w, 0, sizeof(*w));
    w->xfer = xfer;
    w->opaque = opaque;
    w->seq_n = -1;
}

/* the chip's debug port lost its power: it is a JTAG port again until the sequence comes */
static inline void swd_wire_power_on(SwdWire *w)
{
    w->selected = false;
    w->st = SWD_W_IDLE;
    w->drive = false;
    w->ones = 0;
    w->seq_n = -1;
    w->bad = false;
}

static inline unsigned swd_parity(uint32_t v)
{
    v ^= v >> 16;
    v ^= v >> 8;
    v ^= v >> 4;
    return (0x6996 >> (v & 0xf)) & 1;
}

/*
 * A rising edge of SWCLK.  driven: the host drives SWDIO, at the level `bit`.  Afterwards
 * w->drive and w->level are what the chip does with SWDIO until the next rising edge.
 */
static inline void swd_wire_clock(SwdWire *w, bool driven, bool bit)
{
    bool host = driven && !w->drive;        /* (both driving: the chip's phase, the host's level is not taken) */

    /* a line reset, whatever else is going on: 50 clocks with SWDIO high */
    if (host && bit) {
        if (++w->ones >= 50) {
            if (w->ones == 50) {
                w->st = SWD_W_IDLE;
                w->drive = false;
                w->seq_n = -1;
                w->bad = false;
                if (w->selected) {
                    uint32_t d;

                    w->xfer(w->opaque, SWD_OP_LINE_RESET, 0, 0, &d);
                }
            }
            return;                         /* (the clocks high beyond the 50th are the reset still) */
        }
    } else if (host) {
        /* the JTAG-to-SWD sequence follows 50 or more clocks high: 16 bits 0xE79E, the low bit first */
        if (w->ones >= 50 && w->seq_n < 0) {
            w->seq_n = 0;
            w->seq = 0;
        }
        w->ones = 0;
    }
    if (!host) {
        w->seq_n = -1;
    } else if (w->seq_n >= 0) {
        w->seq |= (uint32_t)bit << w->seq_n;
        if (++w->seq_n == 16) {
            w->seq_n = -1;
            if (w->seq == 0xe79e) {
                w->selected = true;         /* (the line reset that must follow is counted from its last ones) */
                w->st = SWD_W_IDLE;
                return;
            }
        }
    }
    if (!w->selected || w->bad) {
        w->drive = false;
        return;
    }

    switch (w->st) {
    case SWD_W_IDLE:
        if (host && bit) {                  /* the start bit */
            w->st = SWD_W_REQ;
            w->req = 1;
            w->n = 1;
        }
        break;
    case SWD_W_REQ:
        if (!host) {
            w->st = SWD_W_IDLE;
            break;
        }
        w->req |= (uint32_t)bit << w->n;
        if (++w->n < 8) {
            break;
        }
        /* start, APnDP, RnW, A2, A3, parity, stop (0), park (1) */
        w->st = SWD_W_IDLE;
        w->ack = SWD_ACK_NONE;
        if (!(w->req & 0x40) && (w->req & 0x80) && swd_parity(w->req >> 1 & 0xf) == (w->req >> 5 & 1)) {
            w->rnw = w->req & 4;
            w->data = 0;
            w->ack = w->xfer(w->opaque, SWD_OP_REQUEST, w->req >> 1 & 0xf, 0, &w->data);
        } else {
            w->bad = true;                  /* not a request: the port answers nothing more until a line reset */
        }
        if (w->ack != SWD_ACK_NONE) {
            w->st = SWD_W_TRN_ACK;
        }
        break;
    case SWD_W_TRN_ACK:                     /* the turnaround; from now the chip has the line */
        w->st = SWD_W_ACK;
        w->n = 0;
        w->drive = true;
        w->level = w->ack & 1;
        break;
    case SWD_W_ACK:
        if (++w->n < 3) {
            w->level = w->ack >> w->n & 1;
        } else if (w->ack == SWD_ACK_OK && w->rnw) {
            w->st = SWD_W_RDATA;
            w->n = 0;
            w->level = w->data & 1;
        } else {
            w->drive = false;               /* turnaround: the host's line again */
            w->st = w->ack == SWD_ACK_OK ? SWD_W_TRN_W : SWD_W_TRN_END;
        }
        break;
    case SWD_W_RDATA:
        if (++w->n < 32) {
            w->level = w->data >> w->n & 1;
        } else if (w->n == 32) {
            w->level = swd_parity(w->data);
        } else {
            w->drive = false;
            w->st = SWD_W_TRN_END;
        }
        break;
    case SWD_W_TRN_W:
        w->st = SWD_W_WDATA;
        w->n = 0;
        w->data = 0;
        break;
    case SWD_W_WDATA:
        if (w->n < 32) {
            w->data |= (uint32_t)(host && bit) << w->n;
            w->n++;
        } else {
            uint32_t d;

            w->xfer(w->opaque, SWD_OP_WDATA, w->data, swd_parity(w->data) == (host && bit), &d);
            w->st = SWD_W_IDLE;
        }
        break;
    case SWD_W_TRN_END:
        w->st = SWD_W_IDLE;
        break;
    }
}

#endif
