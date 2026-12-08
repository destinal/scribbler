/*
 * Two loaders the FlashForge Creator 5's system re-programs its controller chips through, each
 * as a state machine over the bytes of the chip's serial line.  Nothing of QEMU's is used here:
 * the chips' models (gd32h737.c, n32g4xx.c) give the memory and the line, and the tests at the
 * end run by themselves:
 *
 *     cc -DCHIP_LOADERS_TEST -Wall -x c -o chip-loaders-test chip_loaders.c.inc && ./chip-loaders-test
 *
 * ---- RomIsp: the loader in a chip's ROM, on its USART ----
 * The GD32H737's (the Creator 5's mainboard chip; FlashForge's ISPCommand and OpenCreator's
 * installer flash it so).  GigaDevice's ROM loader is on USART0 (PA9/PA10) among others
 * [GigaDevice AN126 "Precautions for GD32H7xx BootLoader Operation" Rev 1.0, Foreword] and speaks
 * the protocol of ST's USART loader, which is what is modelled, from ST's application note
 * [AN3155 Rev 22 "How to use the USART protocol in the bootloader on STM32 MCUs"; section
 * numbers below are its]:
 *   - 0x7F first, by which a ROM measures the baud rate: answered ACK (0x79) [1].  The line here
 *     has no baud rate and no parity bit (the real one: 8 data bits, even parity).
 *   - then commands, each a code and its complement, answered ACK, or NACK (0x1F) when the
 *     second byte is not the complement [3]:
 *       00  Get             ACK, N = 11, the version, the 11 command codes, ACK [3.1]
 *       01  Get Version     ACK, the version, 00 00, ACK [3.2]
 *       02  Get ID          ACK, 01, two bytes, ACK [3.3]
 *       11  Read Memory     ACK; address (4 bytes, the high one first) and the XOR of them: ACK,
 *                           or NACK for an address that cannot be read; N and its complement:
 *                           ACK and N + 1 bytes [3.4]
 *       21  Go              ACK; address and XOR: ACK, and the program whose vector table is
 *                           there starts [3.5]
 *       31  Write Memory    ACK; address and XOR: ACK; N, N + 1 bytes, the XOR of all of those:
 *                           written, ACK [3.6].  N + 1 must be a multiple of 4 (NACK otherwise).
 *       43  Erase           ACK; FF 00: all of the flash; else N, N + 1 page numbers, their XOR
 *                           with N [3.7].  FF and another byte than 00: nothing erased, ACK
 *                           (the note of 3.7).
 *       44  Extended Erase  ACK; FF FF 00: all of the flash; else N (two bytes), N + 1 page
 *                           numbers of two bytes, the XOR of all [3.8]
 *       73  Write Unprotect, 92 Readout Unprotect: ACK, ACK, and the loader starts anew (a real
 *                           one resets the chip) [3.10, 3.12]
 *     A chip has either Erase or Extended Erase [Table 2, note 4]; Get names the one it has as
 *     its seventh command.
 * Choices of this model, where neither document says what a GD32H737 does (GigaDevice's own
 * description of its ISP protocol could not be had; the two flashers look at none of these
 * but the erase command):
 *   - the version 0x31, the commands of ST's version 3.1 with Extended Erase, pages of 4 KiB;
 *   - Get ID's two bytes are not a real chip's (given by the chip's model);
 *   - protection is not modelled: Write Protect (63) and Readout Protect (82) are refused with
 *     NACK, the two "unprotect" commands change nothing (a real Readout Unprotect of a
 *     protected chip erases the flash);
 *   - a byte that is no command's code is answered NACK at once: so a second 0x7F is, which
 *     is how both flashers find a loader that is already listening;
 *   - of Extended Erase's special codes only FFFF (everything) is taken: one bank;
 *   - writing clears bits, as flash does: a write over what was not erased gives the AND;
 *   - erasing and writing take no time.
 *
 * ---- FfStage: the upload of FlashForge's boot stage in the three Nations boards ----
 * What FlashForge's IAPCommand and OCFS's speak [OCFS cleanroom/CR4-iap.md, amendments A1 and
 * A2; "Creator 5: the N32 boards' boot stage - what the upload looks like on the wire", the
 * OCFS dirty room's description of 2026-12-04].  The boot stage itself was never read out of a
 * board: the requests are certain, what the board does with them is this model's choice where
 * marked (C):
 *   'C'      "take a program": 0x06 - also a second and a third one, as long as no frame came
 *   frames   1030 bytes: 01, the block's number (from 0, its low 8 bits), the count of valid
 *            bytes (2, little-endian, 1 to 1024), 1024 bytes, their CRC-16/XMODEM (2,
 *            little-endian).  Block n goes to the application's start + n * 1024.  0x06 when it
 *            is written.  (C): 0x15 for a wrong CRC, count or number, or a block beyond the
 *            flash; the block before again (its answer was lost): 0x06, not written twice; the
 *            application's area is erased when the first frame has come, not at 'C'.
 *   04       the end: 0x06, and the new program starts.  (C): only after a frame.
 *   'A'      (no upload begun, or begun and no frame yet) the program in the flash starts: 0x06
 * Everything else is dropped.  Times are the chip model's: its answers a millisecond after
 * the request, a frame that stops coming, an upload that is not gone on with (n32g4xx.c).
 *
 * ---- CrLoader: Creality's serial loader in their GD32F303 chips ----
 * What /usr/bin/mcu_util speaks at the printer's start (the K1 family, the KE, the CR-10 SE, the
 * Ender-5 Max, the Hi, the K2), and what gd32f303.c plays for those chips.  Read from one loader
 * only: the K1 mainboard's mcu0_120_G32, disassembled (docs/gd32-bootloader.md; the addresses
 * below are its).  The other chips' loaders (noz0, bed0, other boards) are not read: they are
 * taken to be the same but for their ID.
 *   - before the handshake only 0x75 counts, and is echoed (unframed); everything else is
 *     dropped [0x860].  The wait's end (about 16 s: the chip model's timer) is not here.
 *   - then frames: data and a check, the complement of the data's 8-bit sum.  A frame ends with
 *     its max + 1 bytes, or a second of silence after its last byte (cr_quiet(), the model's
 *     timer) when 2 bytes or more came; a lone byte then is a bad frame.  No time-out before the
 *     first byte [0x9ac].
 *   - commands, frames of 1 byte; a bad frame or a command above 3 is ignored [0xa0]:
 *       00  the version, 25 bytes in one frame: the loader's ID (12), '-', the 12 bytes at the
 *           program's 0x200 as they are (erased: ff)
 *       01  an upload: 75; the length, a frame of 4 bytes (little-endian; not range-checked) -
 *           75, or 1f for a bad frame, 5 tries in all, then back to the commands; chunks, frames
 *           of up to 2048 bytes, written one after another from the program's start in
 *           halfwords (an odd last byte is not written; the next chunk starts after it all the
 *           same) - 75, 20 when the length counted down to exactly 0 (more than the length:
 *           the count has wrapped, and the loader goes on asking), 1f for a bad chunk and the
 *           upload ends (back to the commands; mcu_util starts over with 01), 21 when the
 *           flash write failed 3 times
 *       02  start: 75 and, a second later, the program (the model's timer) - if it counts as
 *           one: '_' at its 0x204 and 0x208 [0x83c], nothing else checked; else 1f
 *       03  the page size: 02 (2 KiB)
 *       04, 05  only on a loader that passes its line on to a drive behind it (CrLoader.relay;
 *           the K2's nozzle chip, from the Hi's mcu_util 1.1.0.79, not read in any loader):
 *           04 is declined (1f, the drive behind is not modelled), 05 answered with a bare 75
 *     Answers are 1-byte frames (75 8a), each sent in one burst, as mcu_util needs.
 * The flash is written page by page, read-modify-write [0x534]: what the upload does not cover
 * keeps its old contents - CrLoader.write is given the bytes and where they go.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* ---- RomIsp ---- */

#define ISP_SYNC        0x7f
#define ISP_ACK         0x79
#define ISP_NACK        0x1f
#define ISP_MAX_PAGES   0x10000

typedef struct RomIsp {
    void *chip;
    /* what the loader says, onto the line */
    void (*out)(void *chip, const uint8_t *data, unsigned len);
    /* may LEN bytes at ADDR be read ('r'), written ('w'), a program there be started ('g')? */
    bool (*valid)(void *chip, uint32_t addr, unsigned len, int what);
    void (*read)(void *chip, uint32_t addr, uint8_t *data, unsigned len);
    bool (*write)(void *chip, uint32_t addr, const uint8_t *data, unsigned len);
    /* a page of the flash erased; PAGE < 0: all of it.  Pages the chip has not are not asked for */
    void (*erase)(void *chip, int page);
    /* the program whose vector table is at ADDR starts; the loader is left */
    void (*go)(void *chip, uint32_t addr);
    uint8_t version;                /* 0x31: 3.1 */
    uint8_t pid[2];
    bool extended;                  /* the chip has Extended Erase (0x44), not Erase (0x43) */
    unsigned pages;                 /* of the flash */

    int state;
    uint8_t cmd;
    uint32_t addr;
    unsigned got, want;
    uint8_t buf[2 + 2 * ISP_MAX_PAGES + 1];
} RomIsp;

enum { ISP_S_SYNC, ISP_S_CMD, ISP_S_COMP, ISP_S_ADDR, ISP_S_RM_LEN, ISP_S_WM, ISP_S_ER_N, ISP_S_ER_ALL,
       ISP_S_ER_PAGES, ISP_S_EE_N, ISP_S_EE_SPECIAL, ISP_S_EE_PAGES };

static inline void isp_put(RomIsp *r, uint8_t b)
{
    r->out(r->chip, &b, 1);
}

static inline uint8_t isp_xor(const uint8_t *p, unsigned n)
{
    uint8_t x = 0;

    while (n--) {
        x ^= *p++;
    }
    return x;
}

/* the commands as Get lists them */
static inline unsigned isp_commands(const RomIsp *r, uint8_t out[11])
{
    static const uint8_t list[11] = { 0x00, 0x01, 0x02, 0x11, 0x21, 0x31, 0x43, 0x63, 0x73, 0x82, 0x92 };

    memcpy(out, list, sizeof(list));
    out[6] = r->extended ? 0x44 : 0x43;
    return sizeof(list);
}

static inline bool isp_known(const RomIsp *r, uint8_t b)
{
    uint8_t list[11];
    unsigned n = isp_commands(r, list), i;

    for (i = 0; i < n; i++) {
        if (list[i] == b) {
            return true;
        }
    }
    return false;
}

/* the loader as a reset leaves it: waiting for 0x7F */
static inline void rom_isp_reset(RomIsp *r)
{
    r->state = ISP_S_SYNC;
    r->got = r->want = 0;
}

static inline void isp_command(RomIsp *r)
{
    uint8_t a[16];
    unsigned n;

    switch (r->cmd) {
    case 0x00:
        a[0] = ISP_ACK;
        n = isp_commands(r, a + 3);
        a[1] = n;                       /* the bytes that follow, less one: the version and the codes */
        a[2] = r->version;
        a[3 + n] = ISP_ACK;
        r->out(r->chip, a, n + 4);
        break;
    case 0x01:
        a[0] = ISP_ACK;
        a[1] = r->version;
        a[2] = a[3] = 0;
        a[4] = ISP_ACK;
        r->out(r->chip, a, 5);
        break;
    case 0x02:
        a[0] = ISP_ACK;
        a[1] = 1;
        a[2] = r->pid[0];
        a[3] = r->pid[1];
        a[4] = ISP_ACK;
        r->out(r->chip, a, 5);
        break;
    case 0x11:
    case 0x21:
    case 0x31:
        isp_put(r, ISP_ACK);
        r->got = 0;
        r->state = ISP_S_ADDR;
        break;
    case 0x43:
        isp_put(r, ISP_ACK);
        r->state = ISP_S_ER_N;
        break;
    case 0x44:
        isp_put(r, ISP_ACK);
        r->got = 0;
        r->state = ISP_S_EE_N;
        break;
    case 0x73:
    case 0x92:
        /* nothing is protected: nothing to undo; the chip "resets" into the loader */
        a[0] = a[1] = ISP_ACK;
        r->out(r->chip, a, 2);
        rom_isp_reset(r);
        break;
    default:                            /* 63, 82: protection is not modelled */
        isp_put(r, ISP_NACK);
        break;
    }
}

static inline void isp_erase_pages(RomIsp *r, const uint8_t *list, unsigned n, unsigned width)
{
    unsigned i;

    for (i = 0; i < n; i++) {
        unsigned page = width == 2 ? list[2 * i] << 8 | list[2 * i + 1] : list[i];

        if (page < r->pages) {
            r->erase(r->chip, page);
        }
    }
}

/* a byte from the printer */
static inline void rom_isp_byte(RomIsp *r, uint8_t b)
{
    switch (r->state) {
    case ISP_S_SYNC:
        if (b == ISP_SYNC) {
            isp_put(r, ISP_ACK);
            r->state = ISP_S_CMD;
        }
        break;
    case ISP_S_CMD:
        if (!isp_known(r, b)) {
            isp_put(r, ISP_NACK);
            break;
        }
        r->cmd = b;
        r->state = ISP_S_COMP;
        break;
    case ISP_S_COMP:
        r->state = ISP_S_CMD;
        if (b != (uint8_t)~r->cmd) {
            isp_put(r, ISP_NACK);
            break;
        }
        isp_command(r);
        break;
    case ISP_S_ADDR:
        r->buf[r->got++] = b;
        if (r->got < 5) {
            break;
        }
        r->state = ISP_S_CMD;
        r->addr = (uint32_t)r->buf[0] << 24 | r->buf[1] << 16 | r->buf[2] << 8 | r->buf[3];
        if (isp_xor(r->buf, 5) || !r->valid(r->chip, r->addr, 1, r->cmd == 0x11 ? 'r' : r->cmd == 0x31 ? 'w' : 'g')) {
            isp_put(r, ISP_NACK);
            break;
        }
        isp_put(r, ISP_ACK);
        r->got = 0;
        if (r->cmd == 0x11) {
            r->state = ISP_S_RM_LEN;
        } else if (r->cmd == 0x31) {
            r->state = ISP_S_WM;
        } else {
            rom_isp_reset(r);
            r->go(r->chip, r->addr);
        }
        break;
    case ISP_S_RM_LEN:
        r->buf[r->got++] = b;
        if (r->got < 2) {
            break;
        }
        r->state = ISP_S_CMD;
        if ((r->buf[0] ^ r->buf[1]) != 0xff || !r->valid(r->chip, r->addr, r->buf[0] + 1, 'r')) {
            isp_put(r, ISP_NACK);
            break;
        }
        {
            unsigned n = r->buf[0] + 1;

            r->buf[0] = ISP_ACK;
            r->read(r->chip, r->addr, r->buf + 1, n);
            r->out(r->chip, r->buf, n + 1);
        }
        break;
    case ISP_S_WM:
        r->buf[r->got++] = b;
        if (r->got < (unsigned)r->buf[0] + 3) {         /* N, N + 1 bytes, the XOR */
            break;
        }
        r->state = ISP_S_CMD;
        if (isp_xor(r->buf, r->got) || (r->buf[0] + 1) % 4 || !r->valid(r->chip, r->addr, r->buf[0] + 1, 'w') ||
            !r->write(r->chip, r->addr, r->buf + 1, r->buf[0] + 1)) {
            isp_put(r, ISP_NACK);
            break;
        }
        isp_put(r, ISP_ACK);
        break;
    case ISP_S_ER_N:
        if (b == 0xff) {
            r->state = ISP_S_ER_ALL;
            break;
        }
        r->buf[0] = b;
        r->got = 1;
        r->want = b + 3;                                /* N, N + 1 pages, the XOR */
        r->state = ISP_S_ER_PAGES;
        break;
    case ISP_S_ER_ALL:
        r->state = ISP_S_CMD;
        if (b == 0x00) {
            r->erase(r->chip, -1);
        }
        isp_put(r, ISP_ACK);
        break;
    case ISP_S_ER_PAGES:
        r->buf[r->got++] = b;
        if (r->got < r->want) {
            break;
        }
        r->state = ISP_S_CMD;
        if (isp_xor(r->buf, r->got)) {
            isp_put(r, ISP_NACK);
            break;
        }
        isp_erase_pages(r, r->buf + 1, r->buf[0] + 1, 1);
        isp_put(r, ISP_ACK);
        break;
    case ISP_S_EE_N:
        r->buf[r->got++] = b;
        if (r->got < 2) {
            break;
        }
        if ((r->buf[0] << 8 | r->buf[1]) >= 0xfff0) {
            r->state = ISP_S_EE_SPECIAL;
            break;
        }
        r->want = 2 + 2 * ((r->buf[0] << 8 | r->buf[1]) + 1) + 1;
        r->state = ISP_S_EE_PAGES;
        break;
    case ISP_S_EE_SPECIAL:
        r->state = ISP_S_CMD;
        if (b != (r->buf[0] ^ r->buf[1]) || r->buf[1] != 0xff) {
            isp_put(r, ISP_NACK);                       /* a wrong sum; a bank of its own, a reserved code */
            break;
        }
        r->erase(r->chip, -1);
        isp_put(r, ISP_ACK);
        break;
    case ISP_S_EE_PAGES:
        r->buf[r->got++] = b;
        if (r->got < r->want) {
            break;
        }
        r->state = ISP_S_CMD;
        if (isp_xor(r->buf, r->got)) {
            isp_put(r, ISP_NACK);
            break;
        }
        isp_erase_pages(r, r->buf + 2, (r->buf[0] << 8 | r->buf[1]) + 1, 2);
        isp_put(r, ISP_ACK);
        break;
    }
}

/*
 * ---- a flash that is being written, kept in its file as it goes ----
 * A loader that takes a program piece by piece has the chip's flash changed from the first
 * piece on, and a chip that loses its power in the middle holds exactly that: what was written
 * so far, not the program it had.  So does the chip's file (the printer's chip-flash/<chip>.bin):
 * chip_flash_part() puts each piece into the file in place the moment the flash has it, with the
 * empty mark <file>.partial beside it from before the first piece - an emulator that is stopped
 * or killed between two pieces leaves the file and the mark as the chip would be.  The mark
 * goes when the loader has a whole program and has written the file whole, in one step (the
 * launcher's history of whole programs: runner.rs CHIP_FLASH, flashhist.rs).
 * fresh: the area was erased before this piece - the file begins anew.  A piece beyond the
 * file's end is preceded by erased bytes (ff).  Plain C files: nothing here is a database.
 */
#ifndef CHIP_FLASH_FOPEN
#include <stdio.h>
#define CHIP_FLASH_FOPEN fopen
#endif

static inline bool chip_flash_part(const char *path, uint32_t at, const uint8_t *data, uint32_t len, bool fresh)
{
    char mark[4096];
    FILE *f;
    long size;
    bool ok;

    if (!path || strlen(path) + 9 > sizeof(mark)) {
        return false;
    }
    memcpy(mark, path, strlen(path));
    memcpy(mark + strlen(path), ".partial", 9);
    f = CHIP_FLASH_FOPEN(mark, "ab");               /* the mark first: from here on the file is no whole program */
    if (!f) {
        return false;
    }
    fclose(f);
    f = fresh ? NULL : CHIP_FLASH_FOPEN(path, "r+b");
    if (!f) {
        f = CHIP_FLASH_FOPEN(path, "w+b");
    }
    if (!f) {
        return false;
    }
    ok = !fseek(f, 0, SEEK_END) && (size = ftell(f)) >= 0;
    while (ok && (uint32_t)size < at) {
        static const uint8_t erased[256] = {
            [0 ... 255] = 0xff
        };
        uint32_t n = at - (uint32_t)size < sizeof(erased) ? at - (uint32_t)size : sizeof(erased);

        ok = fwrite(erased, 1, n, f) == n;
        size += n;
    }
    ok = ok && !fseek(f, at, SEEK_SET) && (!len || fwrite(data, 1, len, f) == len);
    return !fclose(f) && ok;
}

/* ---- FfStage ---- */

#define FF_ACK          0x06
#define FF_NAK          0x15
#define FF_SOH          0x01
#define FF_EOT          0x04
#define FF_BLOCK        1024
#define FF_FRAME        (4 + FF_BLOCK + 2)

/* what a byte makes the boot stage do */
enum {
    FF_NOTHING,
    FF_SAY_ACK,                     /* answer 0x06 */
    FF_SAY_NAK,                     /* answer 0x15 */
    FF_START,                       /* 'A': answer 0x06, the program starts */
    FF_END,                         /* the upload's end: answer 0x06, the new program starts */
};

typedef struct FfStage {
    void *chip;
    /* the application's area erased (the first frame has come) */
    void (*erase)(void *chip);
    /* a block's 1024 bytes to the application's start + BLOCK * 1024; false: the flash ends before */
    bool (*write)(void *chip, uint32_t block, const uint8_t *data);
    bool upload;                    /* 'C' was taken: frames may come */
    uint32_t blocks;                /* frames written */
    uint32_t valid;                 /* the last one's count of valid bytes */
    unsigned got;                   /* bytes of the frame coming in */
    uint8_t frame[FF_FRAME];
} FfStage;

/* CRC-16/XMODEM: polynomial 0x1021, from 0, not reflected ("123456789": 0x31C3) */
static inline uint16_t ff_crc16(const uint8_t *p, unsigned n)
{
    uint16_t crc = 0;
    int i;

    while (n--) {
        crc ^= *p++ << 8;
        for (i = 0; i < 8; i++) {
            crc = crc & 0x8000 ? crc << 1 ^ 0x1021 : crc << 1;
        }
    }
    return crc;
}

/* as after a reset: no upload */
static inline void ff_stage_reset(FfStage *f)
{
    f->upload = false;
    f->blocks = f->valid = 0;
    f->got = 0;
}

/* how long the program written so far is */
static inline uint32_t ff_stage_length(const FfStage *f)
{
    return f->blocks ? (f->blocks - 1) * FF_BLOCK + f->valid : 0;
}

static inline int ff_frame(FfStage *f)
{
    unsigned number = f->frame[1], count = f->frame[2] | f->frame[3] << 8;
    unsigned crc = f->frame[4 + FF_BLOCK] | f->frame[4 + FF_BLOCK + 1] << 8;

    if (crc != ff_crc16(f->frame + 4, FF_BLOCK) || count < 1 || count > FF_BLOCK) {
        return FF_SAY_NAK;
    }
    if (f->blocks && number == ((f->blocks - 1) & 0xff) && number != (f->blocks & 0xff)) {
        return FF_SAY_ACK;                              /* the one before again: its answer was lost */
    }
    if (number != (f->blocks & 0xff)) {
        return FF_SAY_NAK;
    }
    if (!f->blocks) {
        f->erase(f->chip);
    }
    if (!f->write(f->chip, f->blocks, f->frame + 4)) {
        return FF_SAY_NAK;
    }
    f->blocks++;
    f->valid = count;
    return FF_SAY_ACK;
}

/* a byte from the printer while the boot stage has the line */
static inline int ff_stage_byte(FfStage *f, uint8_t b)
{
    if (f->got) {
        f->frame[f->got++] = b;
        if (f->got < FF_FRAME) {
            return FF_NOTHING;
        }
        f->got = 0;
        return ff_frame(f);
    }
    if (b == 'A' && !f->blocks) {
        f->upload = false;
        return FF_START;
    }
    if (b == 'C' && !f->blocks) {
        f->upload = true;
        return FF_SAY_ACK;
    }
    if (f->upload && b == FF_SOH) {
        f->frame[f->got++] = b;
        return FF_NOTHING;
    }
    if (f->upload && b == FF_EOT && f->blocks) {
        f->upload = false;
        return FF_END;
    }
    return FF_NOTHING;
}

/* a frame stopped coming: what came of it is dropped (FF_SAY_NAK), or there was none (FF_NOTHING) */
static inline int ff_stage_quiet(FfStage *f)
{
    if (!f->got) {
        return FF_NOTHING;
    }
    f->got = 0;
    return FF_SAY_NAK;
}

/* ---- CrLoader ---- */

#define CR_HELLO        0x75            /* the handshake, and "OK" */
#define CR_DONE         0x20            /* the last chunk is written */
#define CR_BAD          0x1f            /* a bad frame; no program to start */
#define CR_FAIL         0x21            /* the flash would not take a chunk */
#define CR_PAGE_KIB     0x02            /* the answer to 03 */
#define CR_CHUNK        2048            /* the receive buffer: a chunk's most */
#define CR_LEN_TRIES    5
#define CR_WRITE_TRIES  3

enum { CR_WAIT, CR_CMD, CR_LEN, CR_DATA, CR_GOING };

/* what cr_byte() and cr_quiet() ask of the chip's model */
enum {
    CR_NOTHING,
    CR_SHOOK,                           /* the handshake: the wait's timer is not needed now */
    CR_GO,                              /* 02 was answered 75: the program starts a second from now */
};

typedef struct CrLoader {
    void *chip;
    /* what the loader says: one burst */
    void (*out)(void *chip, const uint8_t *data, unsigned len);
    /* the program's bytes from AT (0: its start, 0x08003000 on the chip) */
    void (*read)(void *chip, uint32_t at, uint8_t *data, unsigned len);
    /* LEN bytes (even) of a chunk to the program's AT, over what is there; false: not written */
    bool (*write)(void *chip, uint32_t at, const uint8_t *data, unsigned len);
    /* the length has counted down to 0 (20 sent) */
    void (*done)(void *chip);
    char id[12];                        /* "mcu0_120_G32" */
    bool relay;                         /* commands 04 and 05 (see above) */

    int phase;
    unsigned got, max;                  /* bytes of the frame coming in, and its most (data) */
    uint8_t *dst;                       /* where its data go */
    uint8_t check;                      /* the last byte of a frame that came whole */
    uint8_t cmd;
    uint8_t lenbuf[4];                  /* kept from one upload to the next, as the loader's is */
    int len_tries;
    uint32_t left, at;                  /* the length's count down, where the next chunk goes */
    uint8_t buf[CR_CHUNK + 1];
} CrLoader;

static inline uint8_t cr_sum(const uint8_t *p, unsigned n)
{
    uint8_t sum = 0;

    while (n--) {
        sum += *p++;
    }
    return 0xff - sum;
}

static inline void cr_answer(CrLoader *l, uint8_t v)
{
    uint8_t a[2] = { v, 0xff - v };

    l->out(l->chip, a, 2);
}

static inline void cr_frame(CrLoader *l, uint8_t *dst, unsigned max)
{
    l->dst = dst;
    l->max = max;
    l->got = 0;
}

/* as after a reset: waiting for the handshake */
static inline void cr_reset(CrLoader *l)
{
    l->phase = CR_WAIT;
    cr_frame(l, &l->cmd, 1);
}

/* a frame is coming in: the model times its silence */
static inline bool cr_pending(const CrLoader *l)
{
    return l->phase != CR_WAIT && l->phase != CR_GOING && l->got;
}

/* whether the program counts as one: '_' at its 0x204 and 0x208 */
static inline bool cr_valid(CrLoader *l)
{
    uint8_t a, b;

    l->read(l->chip, 0x204, &a, 1);
    l->read(l->chip, 0x208, &b, 1);
    return a == '_' && b == '_';
}

static inline void cr_version(CrLoader *l)
{
    uint8_t v[26];

    memcpy(v, l->id, 12);
    v[12] = '-';
    l->read(l->chip, 0x200, v + 13, 12);
    v[25] = cr_sum(v, 25);
    l->out(l->chip, v, 26);
}

/* a frame has ended: N data bytes, or -1 for a bad one */
static inline int cr_framed(CrLoader *l, int n)
{
    int tries;

    switch (l->phase) {
    case CR_CMD:
        cr_frame(l, &l->cmd, 1);
        if (n != 1) {
            return CR_NOTHING;
        }
        switch (l->cmd) {
        case 0x00:
            cr_version(l);
            break;
        case 0x01:
            cr_answer(l, CR_HELLO);
            l->phase = CR_LEN;
            l->len_tries = CR_LEN_TRIES;
            cr_frame(l, l->lenbuf, 4);
            break;
        case 0x02:
            if (!cr_valid(l)) {
                cr_answer(l, CR_BAD);
                break;
            }
            cr_answer(l, CR_HELLO);
            l->phase = CR_GOING;
            return CR_GO;
        case 0x03:
            cr_answer(l, CR_PAGE_KIB);
            break;
        case 0x04:
            if (l->relay) {
                cr_answer(l, CR_BAD);
            }
            break;
        case 0x05:
            if (l->relay) {
                uint8_t hello = CR_HELLO;

                l->out(l->chip, &hello, 1);
            }
            break;
        }
        return CR_NOTHING;
    case CR_LEN:
        if (n < 0) {
            cr_answer(l, CR_BAD);
            if (--l->len_tries) {
                cr_frame(l, l->lenbuf, 4);
            } else {
                l->phase = CR_CMD;
                cr_frame(l, &l->cmd, 1);
            }
            return CR_NOTHING;
        }
        l->left = l->lenbuf[0] | l->lenbuf[1] << 8 | l->lenbuf[2] << 16 | (uint32_t)l->lenbuf[3] << 24;
        l->at = 0;
        cr_answer(l, CR_HELLO);
        l->phase = CR_DATA;
        cr_frame(l, l->buf, CR_CHUNK);
        return CR_NOTHING;
    case CR_DATA:
        if (n < 0) {
            cr_answer(l, CR_BAD);           /* the upload ends: commands again */
            l->phase = CR_CMD;
            cr_frame(l, &l->cmd, 1);
            return CR_NOTHING;
        }
        for (tries = 0; tries < CR_WRITE_TRIES; tries++) {
            if (l->write(l->chip, l->at, l->buf, n & ~1u)) {
                break;
            }
        }
        if (tries == CR_WRITE_TRIES) {
            cr_answer(l, CR_FAIL);
            l->phase = CR_CMD;
            cr_frame(l, &l->cmd, 1);
            return CR_NOTHING;
        }
        l->at += n;
        l->left -= n;
        if (!l->left) {
            cr_answer(l, CR_DONE);
            l->phase = CR_CMD;
            cr_frame(l, &l->cmd, 1);
            l->done(l->chip);
            return CR_NOTHING;
        }
        cr_answer(l, CR_HELLO);
        cr_frame(l, l->buf, CR_CHUNK);
        return CR_NOTHING;
    }
    return CR_NOTHING;
}

/* a byte from the printer while the loader runs */
static inline int cr_byte(CrLoader *l, uint8_t b)
{
    if (l->phase == CR_GOING) {
        return CR_NOTHING;
    }
    if (l->phase == CR_WAIT) {
        if (b != CR_HELLO) {
            return CR_NOTHING;
        }
        l->out(l->chip, &b, 1);
        l->phase = CR_CMD;
        cr_frame(l, &l->cmd, 1);
        return CR_SHOOK;
    }
    if (l->got < l->max) {
        l->dst[l->got] = b;
    } else {
        l->check = b;
    }
    if (++l->got <= l->max) {
        return CR_NOTHING;
    }
    /* whole: max bytes and the check */
    return cr_framed(l, cr_sum(l->dst, l->max) == l->check ? (int)l->max : -1);
}

/* a second of silence after a frame's last byte */
static inline int cr_quiet(CrLoader *l)
{
    unsigned n = l->got;
    uint8_t check;

    if (!cr_pending(l)) {
        return CR_NOTHING;
    }
    if (n < 2) {
        return cr_framed(l, -1);
    }
    /* the last byte is the check; when it is right, it is cleared where it lay (the loader's buffer) */
    check = l->dst[n - 1];
    if (cr_sum(l->dst, n - 1) != check) {
        return cr_framed(l, -1);
    }
    l->dst[n - 1] = 0;
    return cr_framed(l, n - 1);
}


#ifdef CHIP_LOADERS_TEST
/*
 * The tests.  Vectors: OCFS cleanroom/CR4-iap.md "Test vectors" (the images iap-16, iap-1500,
 * iap-2048 and their frames' CRCs; exchanges A and B) and CR5-isp.md's 5 to 8 (isp-16,
 * isp-1501), and the byte sequences of AN3155's sections 3.1 to 3.8.
 */
#include <stdio.h>
#include <stdlib.h>

static int failed;
#define CHECK(cond, ...) do { if (!(cond)) { failed++; printf("FAILED (line %d): ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* a chip: 64 KiB of flash at 0x08000000 in pages of 4 KiB, 256 bytes of RAM at 0x20000000 */
typedef struct TestChip {
    uint8_t flash[0x10000], ram[256];
    uint8_t out[4096];
    unsigned nout;
    uint32_t went;
    int erased_all, erased_pages;
    uint32_t app;                   /* the boot stage's: where block 0 goes, in the flash */
} TestChip;

static void t_out(void *chip, const uint8_t *data, unsigned len)
{
    TestChip *c = chip;

    memcpy(c->out + c->nout, data, len);
    c->nout += len;
}

static uint8_t *t_at(TestChip *c, uint32_t addr, unsigned len, int what)
{
    if (addr >= 0x08000000 && addr - 0x08000000 + len <= sizeof(c->flash)) {
        return c->flash + (addr - 0x08000000);
    }
    if (addr >= 0x20000000 && addr - 0x20000000 + len <= sizeof(c->ram)) {
        return c->ram + (addr - 0x20000000);
    }
    return NULL;
}

static bool t_valid(void *chip, uint32_t addr, unsigned len, int what)
{
    return t_at(chip, addr, len, what) != NULL;
}

static void t_read(void *chip, uint32_t addr, uint8_t *data, unsigned len)
{
    memcpy(data, t_at(chip, addr, len, 'r'), len);
}

static bool t_write(void *chip, uint32_t addr, const uint8_t *data, unsigned len)
{
    uint8_t *p = t_at(chip, addr, len, 'w');
    unsigned i;

    for (i = 0; i < len; i++) {
        p[i] = addr >= 0x20000000 ? data[i] : p[i] & data[i];
    }
    return true;
}

static void t_erase(void *chip, int page)
{
    TestChip *c = chip;

    if (page < 0) {
        memset(c->flash, 0xff, sizeof(c->flash));
        c->erased_all++;
    } else {
        memset(c->flash + page * 0x1000, 0xff, 0x1000);
        c->erased_pages++;
    }
}

static void t_go(void *chip, uint32_t addr)
{
    ((TestChip *)chip)->went = addr;
}

/* bytes to the loader; what it said is in c->out */
static void isp_say(RomIsp *r, TestChip *c, const char *hex)
{
    c->nout = 0;
    while (*hex) {
        unsigned v;

        if (*hex == ' ') {
            hex++;
            continue;
        }
        sscanf(hex, "%2x", &v);
        rom_isp_byte(r, v);
        hex += 2;
    }
}

static bool said(TestChip *c, const char *hex)
{
    unsigned n = 0;

    while (*hex) {
        unsigned v;

        if (*hex == ' ') {
            hex++;
            continue;
        }
        sscanf(hex, "%2x", &v);
        if (n >= c->nout || c->out[n] != v) {
            return false;
        }
        n++;
        hex += 2;
    }
    return n == c->nout;
}

/* Write Memory of LEN bytes (a multiple of 4) at ADDR, as a flasher sends it; true: both ACKs and the last one */
static bool isp_write(RomIsp *r, TestChip *c, uint32_t addr, const uint8_t *data, unsigned len)
{
    uint8_t a[5] = { addr >> 24, addr >> 16, addr >> 8, addr }, x = len - 1;
    unsigned i;

    a[4] = isp_xor(a, 4);
    c->nout = 0;
    rom_isp_byte(r, 0x31);
    rom_isp_byte(r, 0xce);
    for (i = 0; i < 5; i++) {
        rom_isp_byte(r, a[i]);
    }
    rom_isp_byte(r, len - 1);
    for (i = 0; i < len; i++) {
        rom_isp_byte(r, data[i]);
        x ^= data[i];
    }
    rom_isp_byte(r, x);
    return c->nout == 3 && c->out[0] == ISP_ACK && c->out[1] == ISP_ACK && c->out[2] == ISP_ACK;
}

static void test_isp(void)
{
    TestChip *c = calloc(1, sizeof(*c));
    RomIsp *r = calloc(1, sizeof(*r));
    uint8_t img[1504];
    unsigned i;

    r->chip = c;
    r->out = t_out;
    r->valid = t_valid;
    r->read = t_read;
    r->write = t_write;
    r->erase = t_erase;
    r->go = t_go;
    r->version = 0x31;
    r->pid[0] = 0x04;
    r->pid[1] = 0x37;
    r->extended = true;
    r->pages = 16;
    rom_isp_reset(r);
    memset(c->flash, 0x5a, sizeof(c->flash));

    /* before the 0x7F nothing is answered [AN3155 1] */
    isp_say(r, c, "00 ff 31");
    CHECK(c->nout == 0, "a loader that has not heard 0x7F says nothing");
    isp_say(r, c, "7f");
    CHECK(said(c, "79"), "0x7F is answered ACK");
    isp_say(r, c, "7f");
    CHECK(said(c, "1f"), "a second 0x7F is answered NACK (both flashers take it as connected)");
    /* Get [3.1]: ACK, N = 11, the version, 00 01 02 11 21 31 44 63 73 82 92, ACK */
    isp_say(r, c, "00 ff");
    CHECK(said(c, "79 0b 31 00 01 02 11 21 31 44 63 73 82 92 79"), "Get: 12 bytes between the ACKs, Extended Erase the seventh command");
    isp_say(r, c, "00 fe");
    CHECK(said(c, "1f"), "a command whose second byte is not its complement: NACK");
    isp_say(r, c, "01 fe");
    CHECK(said(c, "79 31 00 00 79"), "Get Version [3.2]");
    isp_say(r, c, "02 fd");
    CHECK(said(c, "79 01 04 37 79"), "Get ID [3.3]: N = 1 and two bytes");
    /* CR5's vector 5: 44 BB, FF FF 00 */
    isp_say(r, c, "43 bc");
    CHECK(said(c, "1f 1f"), "Erase (0x43) is not a command of a chip with Extended Erase: each byte NACK");
    isp_say(r, c, "44 bb ff ff 00");
    CHECK(said(c, "79 79") && c->erased_all == 1 && c->flash[0] == 0xff && c->flash[0xffff] == 0xff, "Extended Erase, FF FF 00: everything");
    isp_say(r, c, "44 bb ff ff 01");
    CHECK(said(c, "79 1f") && c->erased_all == 1, "... with a wrong sum: NACK, nothing erased");
    isp_say(r, c, "44 bb ff fe 01");
    CHECK(said(c, "79 1f"), "... bank 1 alone (FF FE 01): not this chip's");
    /* 31 CE, 08 00 00 00 08, 0F + 16 bytes + checksum */
    isp_say(r, c, "31 ce 08 00 00 00 08 0f 00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 0f");
    CHECK(said(c, "79 79 79") && c->flash[0] == 0 && c->flash[15] == 15 && c->flash[16] == 0xff, "Write Memory: isp-16 at 0x08000000");
    /* 11 EE, 08 00 00 00 08, 0F F0 */
    isp_say(r, c, "11 ee 08 00 00 00 08 0f f0");
    CHECK(said(c, "79 79 79 00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f"), "Read Memory: the 16 bytes back");
    isp_say(r, c, "11 ee 08 00 00 00 09");
    CHECK(said(c, "79 1f"), "an address with a wrong sum: NACK");
    isp_say(r, c, "11 ee 08 00 00 00 08 0f f1");
    CHECK(said(c, "79 79 1f"), "a count whose complement is wrong: NACK");
    isp_say(r, c, "11 ee 10 00 00 00 10");
    CHECK(said(c, "79 1f"), "an address the chip has nothing at: NACK");
    isp_say(r, c, "31 ce 08 00 01 00 09 02 11 22 33 02");
    CHECK(said(c, "79 79 1f") && c->flash[0x100] == 0xff, "Write Memory of 3 bytes (not a multiple of 4): NACK");
    isp_say(r, c, "31 ce 08 00 01 00 09 03 11 22 33 44 00");
    CHECK(said(c, "79 79 1f") && c->flash[0x100] == 0xff, "Write Memory with a wrong sum: NACK, nothing written");
    isp_say(r, c, "31 ce 08 00 00 00 08 03 f0 ff ff ff 0c");
    CHECK(said(c, "79 79 79") && c->flash[0] == 0 && c->flash[1] == 1, "a write over what was not erased can only clear bits");
    isp_say(r, c, "31 ce 20 00 00 10 30 03 de ad be ef 21");
    CHECK(said(c, "79 79 79") && c->ram[0x10] == 0xde && c->ram[0x13] == 0xef, "Write Memory to the RAM");
    /* CR5's vector 7: isp-1501, byte i = (7 i + 3) mod 256: five writes of 256 and one of 224 (221 and three 0xFF) */
    isp_say(r, c, "44 bb ff ff 00");
    memset(img, 0xff, sizeof(img));
    for (i = 0; i < 1501; i++) {
        img[i] = 7 * i + 3;
    }
    for (i = 0; i < 6; i++) {
        CHECK(isp_write(r, c, 0x08000000 + 256 * i, img + 256 * i, i < 5 ? 256 : 224), "isp-1501: write %u", i);
    }
    CHECK(!memcmp(c->flash, img, 1504) && c->flash[1500] == (uint8_t)(7 * 1500 + 3) && c->flash[1501] == 0xff && c->flash[1504] == 0xff,
          "isp-1501: the chip holds the image and FF FF FF after it");
    isp_say(r, c, "11 ee 08 00 05 00 0d dc 23");
    CHECK(c->nout == 3 + 221 && !memcmp(c->out + 3, img + 0x500, 221), "the last read-back, 221 bytes (not rounded up)");
    /* pages: 4 KiB each; 0 and 2 */
    memset(c->flash, 0x11, sizeof(c->flash));
    isp_say(r, c, "44 bb 00 01 00 00 00 02 03");
    CHECK(said(c, "79 79") && c->erased_pages == 2 && c->flash[0] == 0xff && c->flash[0x1000] == 0x11 && c->flash[0x2fff] == 0xff &&
          c->flash[0x3000] == 0x11, "Extended Erase of pages 0 and 2 [3.8]");
    isp_say(r, c, "44 bb 00 00 00 01 00");
    CHECK(said(c, "79 1f") && c->flash[0x1000] == 0x11, "... with a wrong sum: NACK");
    isp_say(r, c, "63 9c");
    CHECK(said(c, "1f"), "Write Protect: refused (protection is not modelled)");
    isp_say(r, c, "82 7d");
    CHECK(said(c, "1f"), "Readout Protect: refused");
    isp_say(r, c, "92 6d");
    CHECK(said(c, "79 79") && c->flash[0x1000] == 0x11, "Readout Unprotect: two ACKs, nothing erased (nothing was protected)");
    isp_say(r, c, "00 ff");
    CHECK(c->nout == 0, "... and the loader waits for 0x7F again");
    isp_say(r, c, "7f 73 8c");
    CHECK(said(c, "79 79 79"), "Write Unprotect: two ACKs");
    /* Go [3.5] */
    isp_say(r, c, "7f 21 de 08 00 00 00 08");
    CHECK(said(c, "79 79 79") && c->went == 0x08000000, "Go: ACK, ACK, and the program at 0x08000000 starts");
    isp_say(r, c, "00 ff");
    CHECK(c->nout == 0, "... the loader is left");

    /* a chip with Erase (0x43): CR5's vector 6, and pages by number [3.7] */
    r->extended = false;
    rom_isp_reset(r);
    memset(c->flash, 0x22, sizeof(c->flash));
    c->erased_all = c->erased_pages = 0;
    isp_say(r, c, "7f 00 ff");
    CHECK(said(c, "79 79 0b 31 00 01 02 11 21 31 43 63 73 82 92 79"), "Get of a chip with Erase: 0x43 the seventh command");
    isp_say(r, c, "43 bc ff 01");
    CHECK(said(c, "79 79") && c->erased_all == 0, "Erase, FF and not 00 after it: ACK, nothing erased (AN3155 3.7's note)");
    isp_say(r, c, "43 bc 01 01 03 03");
    CHECK(said(c, "79 79") && c->erased_pages == 2 && c->flash[0] == 0x22 && c->flash[0x1000] == 0xff && c->flash[0x3000] == 0xff,
          "Erase of pages 1 and 3");
    isp_say(r, c, "43 bc ff 00");
    CHECK(said(c, "79 79") && c->erased_all == 1 && c->flash[0] == 0xff, "Erase, FF 00: everything");
    isp_say(r, c, "44 bb");
    CHECK(said(c, "1f 1f"), "Extended Erase is not this chip's");
    free(r);
    free(c);
}

static void s_erase(void *chip)
{
    TestChip *c = chip;

    memset(c->flash + c->app, 0xff, sizeof(c->flash) - c->app);
    c->erased_all++;
}

static bool s_write(void *chip, uint32_t block, const uint8_t *data)
{
    TestChip *c = chip;

    if (c->app + (block + 1) * FF_BLOCK > sizeof(c->flash)) {
        return false;
    }
    memcpy(c->flash + c->app + block * FF_BLOCK, data, FF_BLOCK);
    return true;
}

/* frame NUMBER of an image, as the flashers make it */
static void make_frame(uint8_t out[FF_FRAME], const uint8_t *img, unsigned len, unsigned block)
{
    unsigned n = len - block * FF_BLOCK < FF_BLOCK ? len - block * FF_BLOCK : FF_BLOCK;
    uint16_t crc;

    memset(out, 0xff, FF_FRAME);
    out[0] = FF_SOH;
    out[1] = block;
    out[2] = n;
    out[3] = n >> 8;
    memcpy(out + 4, img + block * FF_BLOCK, n);
    crc = ff_crc16(out + 4, FF_BLOCK);
    out[4 + FF_BLOCK] = crc;
    out[4 + FF_BLOCK + 1] = crc >> 8;
}

/* the frame to the boot stage; what the last byte made it do */
static int send_frame(FfStage *f, const uint8_t *frame, unsigned n)
{
    int did = FF_NOTHING;
    unsigned i;

    for (i = 0; i < n; i++) {
        did = ff_stage_byte(f, frame[i]);
        if (i < n - 1 && i < FF_FRAME - 1 && did != FF_NOTHING) {
            return -1;                                  /* an answer inside a frame */
        }
    }
    return did;
}

static void test_stage(void)
{
    TestChip *c = calloc(1, sizeof(*c));
    FfStage *f = calloc(1, sizeof(*f));
    uint8_t img[0x10000], fr[FF_FRAME];
    unsigned i;

    f->chip = c;
    f->erase = s_erase;
    f->write = s_write;
    ff_stage_reset(f);
    c->app = 0x4000;                                    /* (as the N32G430's: 16 KiB of boot stage, 48 of application) */
    memset(c->flash, 0x33, sizeof(c->flash));

    CHECK(ff_crc16((const uint8_t *)"123456789", 9) == 0x31c3, "CRC-16/XMODEM of \"123456789\" is 0x31C3");
    /* iap-16: 00 01 ... 0F; frame 0 begins 01 00 10 00, CRC 8e 7e, its last 6 bytes ff ff ff ff 8e 7e */
    for (i = 0; i < 16; i++) {
        img[i] = i;
    }
    make_frame(fr, img, 16, 0);
    CHECK(!memcmp(fr, "\x01\x00\x10\x00", 4) && !memcmp(fr + 1024, "\xff\xff\xff\xff\x8e\x7e", 6), "iap-16's frame");
    /* iap-1500: byte i = (7 i + 3) mod 256; frames 01 00 00 04 ... e2 7b and 01 01 dc 01 ... 61 46 */
    for (i = 0; i < 1500; i++) {
        img[i] = 7 * i + 3;
    }
    make_frame(fr, img, 1500, 0);
    CHECK(!memcmp(fr, "\x01\x00\x00\x04", 4) && !memcmp(fr + 1024, "\xe7\xee\xf5\xfc\xe2\x7b", 6), "iap-1500's frame 0");
    make_frame(fr, img, 1500, 1);
    CHECK(!memcmp(fr, "\x01\x01\xdc\x01", 4) && !memcmp(fr + 1024, "\xff\xff\xff\xff\x61\x46", 6), "iap-1500's frame 1");

    /* exchange A with iap-1500: C, two frames, EOT */
    CHECK(ff_stage_byte(f, 'x') == FF_NOTHING && ff_stage_byte(f, FF_SOH) == FF_NOTHING && ff_stage_byte(f, FF_EOT) == FF_NOTHING && !f->got,
          "without an upload begun, bytes other than A and C are dropped");
    CHECK(ff_stage_byte(f, 'C') == FF_SAY_ACK && ff_stage_byte(f, 'C') == FF_SAY_ACK && f->upload, "C is answered 0x06, a second one too");
    CHECK(c->erased_all == 0 && c->flash[0x4000] == 0x33, "C alone erases nothing");
    make_frame(fr, img, 1500, 0);
    CHECK(send_frame(f, fr, FF_FRAME) == FF_SAY_ACK && c->erased_all == 1 && f->blocks == 1, "frame 0: the application's area erased, 0x06");
    CHECK(ff_stage_byte(f, 'C') == FF_NOTHING && ff_stage_byte(f, 'A') == FF_NOTHING, "after a frame C and A are dropped");
    make_frame(fr, img, 1500, 1);
    CHECK(send_frame(f, fr, FF_FRAME) == FF_SAY_ACK && f->blocks == 2 && ff_stage_length(f) == 1500, "frame 1: 0x06; 1500 bytes in all");
    CHECK(ff_stage_byte(f, FF_EOT) == FF_END && !f->upload, "the end: 0x06 and the program starts");
    CHECK(!memcmp(c->flash + 0x4000, img, 1500) && c->flash[0x4000 + 1500] == 0xff && c->flash[0x3fff] == 0x33 && c->flash[0xffff] == 0xff,
          "the flash: the image at the application's start, the boot stage untouched, the rest erased");

    /* exchange B's other side: a bad frame is answered 0x15; the same one again goes through */
    ff_stage_reset(f);
    CHECK(ff_stage_byte(f, 'C') == FF_SAY_ACK, "a new upload");
    make_frame(fr, img, 1500, 0);
    fr[100] ^= 1;
    CHECK(send_frame(f, fr, FF_FRAME) == FF_SAY_NAK && f->blocks == 0, "a frame with a wrong CRC: 0x15");
    fr[100] ^= 1;
    CHECK(send_frame(f, fr, FF_FRAME) == FF_SAY_ACK && f->blocks == 1, "... sent again: 0x06");
    /* its answer lost: the flasher sends frame 0 again */
    CHECK(send_frame(f, fr, FF_FRAME) == FF_SAY_ACK && f->blocks == 1, "the frame before again: 0x06, not counted twice");
    /* a frame cut short: nothing until the chip's model says the line is quiet */
    make_frame(fr, img, 1500, 1);
    CHECK(send_frame(f, fr, 500) == FF_NOTHING && f->got == 500, "half a frame: no answer");
    CHECK(ff_stage_quiet(f) == FF_SAY_NAK && f->got == 0 && ff_stage_quiet(f) == FF_NOTHING, "the line quiet within a frame: 0x15, the part dropped");
    CHECK(send_frame(f, fr, FF_FRAME) == FF_SAY_ACK && f->blocks == 2, "the whole frame after it: 0x06");
    make_frame(fr, img, 4096, 3);
    CHECK(send_frame(f, fr, FF_FRAME) == FF_SAY_NAK && f->blocks == 2, "a frame with the wrong number: 0x15");
    fr[2] = 0x01;
    fr[3] = 0x04;                                       /* 1025 valid bytes */
    fr[1] = 2;
    CHECK(send_frame(f, fr, FF_FRAME) == FF_SAY_NAK, "a count of more than 1024: 0x15");
    CHECK(ff_stage_byte(f, FF_EOT) == FF_END, "the end");

    /* iap-2048 at the N32G430's start: both frames 01 0n 00 04 ... e0 c2; then on to the end of the flash and beyond */
    ff_stage_reset(f);
    for (i = 0; i < sizeof(img); i++) {
        img[i] = i;
    }
    make_frame(fr, img, 2048, 1);
    CHECK(!memcmp(fr, "\x01\x01\x00\x04", 4) && !memcmp(fr + 1024, "\xfc\xfd\xfe\xff\xe0\xc2", 6), "iap-2048's frame 1");
    CHECK(ff_stage_byte(f, 'C') == FF_SAY_ACK, "a new upload");
    for (i = 0; i < 48; i++) {
        make_frame(fr, img, sizeof(img), i);
        CHECK(send_frame(f, fr, FF_FRAME) == FF_SAY_ACK, "block %u of 48", i);
    }
    make_frame(fr, img, sizeof(img), 48);
    CHECK(send_frame(f, fr, FF_FRAME) == FF_SAY_NAK && f->blocks == 48, "a block beyond the flash: 0x15");
    CHECK(!memcmp(c->flash + 0x4000, img, 48 * 1024), "48 KiB written");

    /* 'A' with an upload begun and no frame yet: the old program starts */
    ff_stage_reset(f);
    CHECK(ff_stage_byte(f, 'C') == FF_SAY_ACK && ff_stage_byte(f, 'A') == FF_START && !f->upload, "C and then A: the program in the flash starts");
    CHECK(ff_stage_byte(f, 'A') == FF_START, "A: 0x06 and the program starts");
    free(f);
    free(c);
}

/* the wrap of the block number, with a write that only counts */
static uint32_t wrap_blocks;

static void wrap_erase(void *chip)
{
}

static bool wrap_write(void *chip, uint32_t block, const uint8_t *data)
{
    /* iap-wrap: byte i = (29 i + 5) mod 256 */
    if (block != wrap_blocks || data[0] != (uint8_t)(29 * (block * FF_BLOCK) + 5)) {
        return false;
    }
    wrap_blocks++;
    return true;
}

static void test_wrap(void)
{
    FfStage *f = calloc(1, sizeof(*f));
    static uint8_t img[300 * FF_BLOCK + 100];
    uint8_t fr[FF_FRAME];
    unsigned i;

    f->erase = wrap_erase;
    f->write = wrap_write;
    ff_stage_reset(f);
    for (i = 0; i < sizeof(img); i++) {
        img[i] = 29 * i + 5;
    }
    make_frame(fr, img, sizeof(img), 300);
    CHECK(!memcmp(fr, "\x01\x2c\x64\x00", 4) && !memcmp(fr + 1028, "\xd9\x5f", 2), "iap-wrap's last frame: 01 2c 64 00, CRC d9 5f");
    ff_stage_byte(f, 'C');
    for (i = 0; i < 301; i++) {
        make_frame(fr, img, sizeof(img), i);
        if (send_frame(f, fr, FF_FRAME) != FF_SAY_ACK) {
            break;
        }
    }
    CHECK(i == 301 && wrap_blocks == 301 && ff_stage_length(f) == sizeof(img), "iap-wrap: 301 frames, numbers 0-255 then 0-44, each at its place");
    free(f);
}

static void test_part(void)
{
    static const char *path = "./chip-loaders-test-part.bin", *mark = "./chip-loaders-test-part.bin.partial";
    uint8_t img[3000], back[4096];
    FILE *f;
    size_t n;
    int i;

    for (i = 0; i < (int)sizeof(img); i++) {
        img[i] = i * 7 + 1;
    }
    remove(path);
    remove(mark);
    /* an old whole program in the file; a new one comes in blocks of 1 KiB and stops after the second */
    f = fopen(path, "wb");
    memset(back, 0x11, sizeof(back));
    fwrite(back, 1, sizeof(back), f);
    fclose(f);
    CHECK(chip_flash_part(path, 0, img, 1024, true), "the first block is kept");
    f = fopen(mark, "rb");
    CHECK(f != NULL, "the mark stands from the first block on");
    if (f) {
        fclose(f);
    }
    CHECK(chip_flash_part(path, 1024, img + 1024, 1024, false), "the second block is kept");
    f = fopen(path, "rb");
    n = f ? fread(back, 1, sizeof(back), f) : 0;
    if (f) {
        fclose(f);
    }
    CHECK(n == 2048 && !memcmp(back, img, 2048), "killed here, the file holds the two blocks and nothing of the old program (%zu bytes)", n);
    /* a piece further on (a loader that writes by address): erased bytes in between */
    CHECK(chip_flash_part(path, 2500, img + 2500, 500, false), "a piece beyond the end is kept");
    f = fopen(path, "rb");
    n = f ? fread(back, 1, sizeof(back), f) : 0;
    if (f) {
        fclose(f);
    }
    CHECK(n == 3000 && back[2048] == 0xff && back[2499] == 0xff && !memcmp(back + 2500, img + 2500, 500) && !memcmp(back, img, 2048),
          "the gap reads erased, the pieces as written (%zu bytes)", n);
    /* an erase of everything: the file begins anew, empty */
    CHECK(chip_flash_part(path, 0, NULL, 0, true), "an erased flash is kept");
    f = fopen(path, "rb");
    n = f ? fread(back, 1, sizeof(back), f) : 1;
    if (f) {
        fclose(f);
    }
    CHECK(n == 0, "an erased flash is an empty file");
    remove(path);
    remove(mark);
}

/* Creality's loader: a program area of 16 KiB */
typedef struct TestCr {
    uint8_t app[0x4000];
    uint8_t out[64];
    unsigned nout, writes, dones;
    bool refuse;                    /* the flash takes nothing */
} TestCr;

static void cr_t_out(void *chip, const uint8_t *data, unsigned len)
{
    TestCr *c = chip;

    if (c->nout + len <= sizeof(c->out)) {
        memcpy(c->out + c->nout, data, len);
    }
    c->nout += len;
}

static void cr_t_read(void *chip, uint32_t at, uint8_t *data, unsigned len)
{
    memcpy(data, ((TestCr *)chip)->app + at, len);
}

static bool cr_t_write(void *chip, uint32_t at, const uint8_t *data, unsigned len)
{
    TestCr *c = chip;

    c->writes++;
    if (c->refuse || at + len > sizeof(c->app)) {
        return false;
    }
    memcpy(c->app + at, data, len);
    return true;
}

static void cr_t_done(void *chip)
{
    ((TestCr *)chip)->dones++;
}

/* bytes to the loader (a frame's check made for it with "!": "00!" is 00 ff); what came back is in c->out */
static int cr_say(CrLoader *l, TestCr *c, const uint8_t *data, unsigned n, bool check)
{
    int r = CR_NOTHING, x;
    unsigned i;

    c->nout = 0;
    for (i = 0; i < n; i++) {
        x = cr_byte(l, data[i]);
        r = x != CR_NOTHING ? x : r;
    }
    if (check) {
        x = cr_byte(l, cr_sum(data, n));
        r = x != CR_NOTHING ? x : r;
    }
    return r;
}

static int cr_cmd(CrLoader *l, TestCr *c, uint8_t cmd)
{
    return cr_say(l, c, &cmd, 1, true);
}

static bool cr_said(TestCr *c, const uint8_t *want, unsigned n)
{
    return c->nout == n && !memcmp(c->out, want, n);
}

static const uint8_t cr_ok[2] = { 0x75, 0x8a }, cr_bad[2] = { 0x1f, 0xe0 }, cr_done[2] = { 0x20, 0xdf };

static void test_cr(void)
{
    static CrLoader l;
    static TestCr c;
    static uint8_t prog[5000];
    uint8_t b, v[26], len4[4];
    unsigned i;

    memset(&c, 0, sizeof(c));
    memset(c.app, 0x11, 6000);                  /* an old program, 6000 bytes */
    memset(c.app + 6000, 0xff, sizeof(c.app) - 6000);
    memcpy(c.app + 0x200, "mcu0_004_000", 12);
    l.chip = &c;
    l.out = cr_t_out;
    l.read = cr_t_read;
    l.write = cr_t_write;
    l.done = cr_t_done;
    memcpy(l.id, "mcu0_120_G32", 12);
    cr_reset(&l);

    /* before the handshake only 0x75 counts */
    CHECK(cr_say(&l, &c, (const uint8_t *)"\x00\xff\x03\xfc\x02\xfd", 6, false) == CR_NOTHING && c.nout == 0, "commands before the handshake are dropped");
    b = 0x75;
    CHECK(cr_say(&l, &c, &b, 1, false) == CR_SHOOK && cr_said(&c, &b, 1), "the handshake is echoed unframed");
    CHECK(!cr_pending(&l), "no frame waits after the handshake");

    /* the version: the loader's ID, '-', the program's 12 bytes at 0x200 */
    cr_cmd(&l, &c, 0x00);
    memcpy(v, "mcu0_120_G32-mcu0_004_000", 25);
    v[25] = cr_sum(v, 25);
    CHECK(cr_said(&c, v, 26), "00: 25 bytes and their check, in one burst (%u bytes)", c.nout);
    cr_cmd(&l, &c, 0x03);
    CHECK(cr_said(&c, (const uint8_t *)"\x02\xfd", 2), "03: 02, a 2 KiB page");
    c.app[0x208] = '0';
    CHECK(cr_cmd(&l, &c, 0x02) == CR_NOTHING && cr_said(&c, cr_bad, 2), "02 without '_' at 0x208: 1f");
    c.app[0x208] = '_';
    cr_cmd(&l, &c, 0x04);
    CHECK(c.nout == 0, "04 is ignored");
    cr_cmd(&l, &c, 0x05);
    CHECK(c.nout == 0, "05 is ignored");
    cr_cmd(&l, &c, 0x07);
    CHECK(c.nout == 0, "a command above 3 is ignored");
    CHECK(cr_say(&l, &c, (const uint8_t *)"\x00\x00", 2, false) == CR_NOTHING && c.nout == 0, "a bad check is ignored");
    b = 0x00;
    cr_say(&l, &c, &b, 1, false);
    CHECK(cr_pending(&l), "a lone byte waits for the silence");
    c.nout = 0;
    cr_quiet(&l);
    CHECK(c.nout == 0 && !cr_pending(&l), "a lone byte and a second of silence: a bad frame, ignored");

    /* an upload of 4097 bytes over the old program: 2048, 2048, then 1 byte that ends with the silence */
    for (i = 0; i < sizeof(prog); i++) {
        prog[i] = i * 13 + 5;
    }
    cr_cmd(&l, &c, 0x01);
    CHECK(cr_said(&c, cr_ok, 2), "01: 75");
    len4[0] = 4097 & 0xff;
    len4[1] = 4097 >> 8;
    len4[2] = len4[3] = 0;
    cr_say(&l, &c, len4, 4, true);
    CHECK(cr_said(&c, cr_ok, 2), "the length: 75");
    cr_say(&l, &c, prog, 2048, true);
    CHECK(cr_said(&c, cr_ok, 2) && !cr_pending(&l), "a whole chunk ends with its 2049th byte: 75");
    cr_say(&l, &c, prog + 2048, 2048, true);
    CHECK(cr_said(&c, cr_ok, 2), "the second chunk: 75");
    cr_say(&l, &c, prog + 4096, 1, true);
    CHECK(c.nout == 0 && cr_pending(&l), "a short chunk waits for the silence");
    cr_quiet(&l);
    CHECK(cr_said(&c, cr_done, 2) && c.dones == 1, "the silence ends it, and the count is 0: 20");
    CHECK(!memcmp(c.app, prog, 4096), "the two whole chunks are written");
    CHECK(c.app[4096] == 0x11, "the odd last byte is not written (halfwords)");
    CHECK(c.app[4097] == 0x11 && c.app[5999] == 0x11 && c.app[6000] == 0xff, "past the upload the old program is kept");

    /* a bad chunk ends the upload: the bytes after it are commands */
    cr_cmd(&l, &c, 0x01);
    len4[0] = 0x00;
    len4[1] = 0x10;
    cr_say(&l, &c, len4, 4, true);
    prog[0] ^= 1;
    cr_say(&l, &c, prog, 2048, false);
    cr_byte(&l, cr_sum(prog + 1, 2047));        /* (the check of what was meant) */
    prog[0] ^= 1;
    CHECK(c.nout == 2 && !memcmp(c.out + c.nout - 2, cr_bad, 2), "a bad chunk: 1f");
    cr_cmd(&l, &c, 0x00);
    CHECK(c.nout == 26, "and the upload is over: 00 is a command again");

    /* a bad length frame five times: 1f each, then commands again */
    cr_cmd(&l, &c, 0x01);
    for (i = 0; i < 5; i++) {
        cr_say(&l, &c, (const uint8_t *)"\x01\x02\x03\x04\x00", 5, false);
        CHECK(cr_said(&c, cr_bad, 2), "bad length %u: 1f", i);
    }
    cr_cmd(&l, &c, 0x03);
    CHECK(cr_said(&c, (const uint8_t *)"\x02\xfd", 2), "after five bad lengths, commands again");

    /* a lone byte of a chunk and silence: a bad chunk */
    cr_cmd(&l, &c, 0x01);
    len4[0] = 0x10;
    len4[1] = 0;
    cr_say(&l, &c, len4, 4, true);
    b = 0x42;
    cr_say(&l, &c, &b, 1, false);
    c.nout = 0;
    cr_quiet(&l);
    CHECK(cr_said(&c, cr_bad, 2), "a lone chunk byte and silence: 1f");

    /* more than the length: the count wraps, and the loader asks for more */
    cr_cmd(&l, &c, 0x01);
    len4[0] = 100;
    cr_say(&l, &c, len4, 4, true);
    cr_say(&l, &c, prog, 200, true);
    cr_quiet(&l);
    CHECK(cr_said(&c, cr_ok, 2) && l.phase == CR_DATA, "200 bytes for a length of 100: 75, and it waits for more");

    /* a short length frame (2 bytes and the check): the rest of the length is what lay there */
    cr_reset(&l);
    b = 0x75;
    cr_say(&l, &c, &b, 1, false);
    cr_cmd(&l, &c, 0x01);
    cr_say(&l, &c, (const uint8_t *)"\x06\x00", 2, true);
    cr_quiet(&l);
    CHECK(cr_said(&c, cr_ok, 2) && l.left == 6, "a short length frame: 75, the length %u", (unsigned)l.left);

    /* a program that counts: '_' at 0x204 and 0x208 */
    memcpy(prog + 0x200, "mcu0_005_000", 12);
    cr_say(&l, &c, prog + 0x200, 6, true);
    cr_quiet(&l);
    CHECK(cr_said(&c, cr_done, 2), "6 bytes for a length of 6: 20");
    memcpy(c.app + 0x200, "mcu0_005_000", 12);
    CHECK(cr_cmd(&l, &c, 0x02) == CR_GO && cr_said(&c, cr_ok, 2), "02 with '_' at 0x204 and 0x208: 75, and it starts");
    CHECK(cr_cmd(&l, &c, 0x00) == CR_NOTHING && c.nout == 0, "once going, nothing more is answered");

    /* a flash that takes nothing: 3 tries, then 21 */
    cr_reset(&l);
    b = 0x75;
    cr_say(&l, &c, &b, 1, false);
    cr_cmd(&l, &c, 0x01);
    len4[0] = 4;
    cr_say(&l, &c, len4, 4, true);
    c.refuse = true;
    c.writes = 0;
    cr_say(&l, &c, prog, 4, true);
    cr_quiet(&l);
    CHECK(cr_said(&c, (const uint8_t *)"\x21\xde", 2) && c.writes == 3, "a write that fails 3 times: 21 (%u tries)", c.writes);
    c.refuse = false;

    /* 04 and 05 on a loader that passes its line on */
    l.relay = true;
    cr_cmd(&l, &c, 0x04);
    CHECK(cr_said(&c, cr_bad, 2), "04 on a relay: declined, 1f");
    cr_cmd(&l, &c, 0x05);
    CHECK(c.nout == 1 && c.out[0] == 0x75, "05 on a relay: a bare 75");
}

int main(void)
{
    test_part();
    test_cr();
    test_isp();
    test_stage();
    test_wrap();
    printf(failed ? "%d FAILED\n" : "chip loaders: all passed\n", failed);
    return failed != 0;
}
#endif
