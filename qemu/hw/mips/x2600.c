/*
 * FlashForge Creator 5 / Creator 5 Pro mainboard: Ingenic X2600, 512 MiB, eMMC, a 480 x 800
 * panel with a Goodix touch chip, and the printer's four controller boards on UARTs 2, 4, 5
 * and 7 (each a character device of the emulator: -serial, see below).
 *
 * The machine is one of the X2000 family (x2000.c, x2000_soc.c, x2000_msc.c, x2000_dpu.c,
 * x2000_touch.c) with the X2600's layout (x2600.h).
 *
 * Start.  The board's first-stage loader (Ingenic's U-Boot SPL 2013.07, at 0x4400 of the
 * eMMC like the X2000E's) starts Linux itself, with no U-Boot proper between: it reads the
 * "ota" partition (one line of text, "ota:kernel2" or "ota:kernel"), loads the legacy uImage
 * of partition kernel2 or kernel, and passes one of the two command lines it carries - the
 * one whose root= is rootfs2 or rootfs - with its "[mem-start---...---mem-end]" replaced by
 * the memory it found.  This machine does the same work in place of the SPL (whose own memory
 * controller set-up and efuse checks are not modelled): the GPT, the ota partition, the
 * uImage and the command line all come from the eMMC, and the clocks are left as the SPL
 * leaves them (below).  "-kernel FILE" (a uImage) and "-append" replace the eMMC's kernel and
 * command line.
 *
 * Linux is entered as the SPL enters it: a0 = argc, a1 = argv (argv[1..] are joined into the
 * command line by arch/mips/xburst2/core/prom.c), a2 = a3 = 0; the device tree is the one
 * built into the kernel.  The second core waits in reset until Linux releases it through the
 * core control unit, as on the chip.
 *
 * Serial ports: the console (UART0, the printer's debug header) is the emulator's first
 * -serial; UARTs 1..7 follow in order as the second to eighth, so that "-serial" number n is
 * /dev/ttySn for n >= 1: ttyS2 the mainboard's GD32 (460800), ttyS3 the RS-485 line, ttyS4 the
 * heater board (230400), ttyS5 the extruder board (460800), ttyS7 the level board (230400).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qapi/visitor.h"
#include "qemu/units.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/bswap.h"
#include "system/address-spaces.h"
#include "system/block-backend.h"
#include "system/cpu-timers.h"
#include "system/reset.h"
#include "hw/core/irq.h"
#include "qapi/error.h"
#include "x2600.h"
#include "../misc/scribbler_chip_lines.h"

#define EFUSE_WORDS     64              /* 2048 bits: the control register's word address has 6 bits */
#define EFUSE_NDATA     8               /* data registers: a read of up to 8 words (its length field has 3 bits) */

/* the Creator 5 machine: the X2000 family's, and how it starts */
typedef struct X2600State {
    X2000State parent;
    bool spl_run;                   /* spl=run: the SPL on the eMMC runs (else its work is done in its place) */
    uint32_t socid;                 /* the SoC information burnt into the efuse (20 bits) */
    MemoryRegion io_efuse, io_ddr_phy;
    uint32_t fuse[EFUSE_WORDS];     /* the efuse's bits, as words */
    uint32_t efuse_ctrl, efuse_cfg, efuse_state, efuse_data[EFUSE_NDATA];
    uint32_t phy[0x1000 / 4];       /* the memory PHY's registers as written */
    bool phy_pll, phy_zq, phy_wl, phy_calib;    /* its PLL locked; ZQ, write-levelling, read calibration done */
} X2600State;

#define X2600_MACHINE(obj) ((X2600State *)(obj))

const X2000Layout x2600_layout = {
    .gpio = X2600_GPIO, .gpio_port = 0x1000, .gpio_port_shadow = true,
    .tcu = X2600_WDT, .efuse = X2600_EFUSE,
    .nuart = 8, .ni2c = 4, .nmsc = 2, .irq_i2c0 = X2600_IRQ_I2C0,
    /*
     * Ingenic's X2600 UART driver (module_drivers/drivers/tty/serial/ingenic_uart.c) takes its
     * divisors from a table made for the 24 MHz crystal, whatever the clock framework says.
     */
    .uart_hz = X2000_EXT_HZ,
    .usb_host = X2600_USB, .irq_usb_host = X2600_IRQ_USB,
    .ram_max = 512 * MiB, .ram_high = X2600_RAM_HIGH,
    .pwm = X2600_PWM,
};

#define UIMAGE_MAGIC    0x27051956
#define ARGV_AT         0x00e00000  /* below the kernel's load address (0x00f00000): the argument strings */
#define CMDLINE_MAX     1024
#define KERNEL_MAX      (64 * MiB)  /* a kernel partition read whole: FlashForge's are a few MiB (the GPT is the disk's, not trusted) */

/* the board's command line if the SPL on the eMMC has none (the one the printer runs with), for root partition N */
#define DEFAULT_CMDLINE \
    "console=ttyS0,115200n8 loglevel=8 [mem] init=/linuxrc root=/dev/mmcblk0p%d rootwait rootfstype=squashfs ro " \
    "lpj=11476992"

typedef struct GptPart {
    int number;                     /* 1.. */
    uint64_t start, len;            /* bytes */
} GptPart;

/* A partition of the eMMC's GPT, by name. */
static bool gpt_find(BlockBackend *blk, const char *name, GptPart *out)
{
    uint8_t h[92], e[128];
    uint64_t lba;
    uint32_t count, size, i;

    if (blk_pread(blk, 512, sizeof(h), h, 0) < 0 || memcmp(h, "EFI PART", 8)) {
        return false;
    }
    lba = ldq_le_p(h + 72);
    count = ldl_le_p(h + 80);
    size = ldl_le_p(h + 84);
    if (size < sizeof(e) || count > 1024) {
        return false;
    }
    for (i = 0; i < count; i++) {
        char label[37] = "";
        int k;

        if (blk_pread(blk, lba * 512 + (uint64_t)i * size, sizeof(e), e, 0) < 0) {
            return false;
        }
        for (k = 0; k < 36 && lduw_le_p(e + 56 + 2 * k); k++) {
            label[k] = lduw_le_p(e + 56 + 2 * k) < 0x80 ? lduw_le_p(e + 56 + 2 * k) : '?';
        }
        label[k] = 0;
        if (ldq_le_p(e + 32) && !strcmp(label, name)) {
            out->number = i + 1;
            out->start = ldq_le_p(e + 32) * 512;
            out->len = ldq_le_p(e + 40) >= ldq_le_p(e + 32) ? (ldq_le_p(e + 40) + 1 - ldq_le_p(e + 32)) * 512 : 0;
            return true;
        }
    }
    return false;
}

/*
 * The SPL's command line for the given root partition: the string in its first MiB that holds
 * "[mem-start" and "root=/dev/mmcblk0pN ".
 */
static char *spl_cmdline(BlockBackend *blk, int root)
{
    const size_t len = 1 * MiB;
    g_autofree uint8_t *buf = g_malloc0(len + 1);
    g_autofree char *want = g_strdup_printf("root=/dev/mmcblk0p%d ", root);
    size_t at;

    if (blk_pread(blk, 0, len, buf, 0) < 0) {
        return NULL;
    }
    for (at = 0; at < len; at++) {
        char *str = (char *)buf + at;
        size_t n = strnlen(str, len - at);

        if (n > 16 && n < CMDLINE_MAX && strstr(str, "[mem-start") && strstr(str, want)) {
            return g_strdup(str);
        }
        at += n;
    }
    return NULL;
}

/*
 * The memory part of the command line, as the SPL writes it for the memory it found:
 * "mem=236M@0x0 rmem=16M@0xec00000 rtos_size=4M@0xfc00000 mem=256M@0x30000000" for 512 MiB -
 * the low 256 MiB less 16 MiB reserved memory (rmem_manager.ko's, for the display and video
 * units) and 4 MiB for the rv32 core's program (rtos_size), and the high 256 MiB.
 */
static char *mem_args(X2000State *s)
{
    uint64_t ram = MACHINE(s)->ram_size, low = MIN(ram, 256 * MiB), mib = low / MiB;
    g_autofree char *high = ram > low ? g_strdup_printf(" mem=%" PRIu64 "M@0x%x", (ram - low) / MiB, X2600_RAM_HIGH)
                                      : g_strdup("");

    return g_strdup_printf("mem=%" PRIu64 "M@0x0 rmem=16M@0x%" PRIx64 " rtos_size=4M@0x%" PRIx64 "%s",
                           mib - 20, (mib - 20) * MiB, (mib - 4) * MiB, high);
}

/* puts the memory arguments in place of "[mem-start...mem-end]" (or "[mem]") of the template, as the SPL does */
static char *fill_cmdline(X2000State *s, const char *tmpl)
{
    const char *from = strchr(tmpl, '['), *to = from ? strchr(from, ']') : NULL;
    g_autofree char *mem = mem_args(s);
    g_autofree char *head = NULL;

    if (!from || !to) {
        return g_strdup(tmpl);
    }
    head = g_strndup(tmpl, from - tmpl);
    /* the blanks around the placeholder stay, as the SPL leaves them (seen with spl=run) */
    return g_strdup_printf("%s%s%s", head, mem, to + 1);
}

/* A legacy uImage (uncompressed, as FlashForge's are) into memory; its entry point, or 0. */
static uint32_t load_uimage_buf(const uint8_t *img, size_t len, const char *what)
{
    uint32_t size, load, ep;

    if (len < 64 || ldl_be_p(img) != UIMAGE_MAGIC) {
        error_report("%s: not a uImage", what);
        return 0;
    }
    size = ldl_be_p(img + 12);
    load = ldl_be_p(img + 16);
    ep = ldl_be_p(img + 20);
    if (img[31] != 0) {
        error_report("%s: compressed uImage (type %u) not supported", what, img[31]);
        return 0;
    }
    if (size > len - 64) {
        error_report("%s: uImage cut short (%u bytes of %u)", what, (unsigned)(len - 64), size);
        return 0;
    }
    address_space_write(&address_space_memory, load & 0x1fffffff, MEMTXATTRS_UNSPECIFIED, img + 64, size);
    return ep;
}

/*
 * The clock unit as the Creator 5's SPL leaves it, for the kernel's clock driver (clk-x2600.c) to
 * read: every register the SPL writes, with the value it leaves there.  SEEN: the SPL on the
 * stock eMMC run by spl=run (2026-12-05; its console's lines "CPA_CPAPCR:03004909",
 * "CPM_CPMPCR:04b04909", "CPM_CPEPCR:01905109", "CPM_CPCCR:9a0b5410" - bit 3, "on", follows
 * "enable" in the CPM's model).  So APLL 1152 MHz (the CPU, lpj=11476992), MPLL 1800 MHz, EPLL
 * 300 MHz; L2 576, AHB0 360, AHB2 300, APB 150 MHz; the memory at MPLL / 2 = 900 MHz.  The
 * dividers of the devices the SPL sets (MAC PHY, SSI, LCD pixel, MSC0, PWM, SFC, MSC1), all
 * clock gates open (CLKGR0/1 0), and 0xe0 bit 31: the SD pins at 1.8 V ("Set SD voltage").
 * The PWM's divider is the SPL's (APLL / 16); the kernel's PWM driver sets its own (x2000_soc.c).
 * No device in the emulator runs at a clock's pace (the UARTs' divisors come from a table for
 * the 24 MHz crystal); the kernel's view is the printer's.
 */
static void x2600_spl_clocks(X2000State *s)
{
    static const struct { hwaddr reg; uint32_t val; } set[] = {
        { 0x00, 0x9a0b5410 },       /* CPCCR: CPU on APLL, the buses on MPLL; dividers - 1: APB 11, AHB2 5, AHB0 4, L2 1, CPU 0 */
        { 0x10, 0x03004901 },       /* CPAPCR: m 48, n 1, od1 1, od0 1, on */
        { 0x14, 0x04b04901 },       /* CPMPCR: m 75 */
        { 0x18, 0x01905101 },       /* CPEPCR: m 25, od1 2 */
        { 0x20, 0 }, { 0x28, 0 },   /* CLKGR0, CLKGR1 */
        { 0x2c, 0xa0000001 },       /* DDRCDR: MPLL / 2 */
        { 0x54, 0x6800000f }, { 0x5c, 0x6800000f }, { 0x64, 0x6800000f },   /* MACPHYCDR, SSICDR, LPCDR */
        { 0x68, 0x60200011 },       /* MSC0CDR */
        { 0x6c, 0x2800000f }, { 0x74, 0x6800000f },                         /* PWMCDR, SFCCDR */
        { 0xa4, 0x40000000 },       /* MSC1CDR */
        { 0xe0, 0x80000000 },       /* the SD pins' supply: 1.8 V */
    };
    int i;

    for (i = 0; i < ARRAY_SIZE(set); i++) {
        s->cpm[set[i].reg >> 2] = set[i].val;
    }
}

/*
 * The console UART as the SPL leaves it (SEEN, its writes with spl=run): 115200 baud from the
 * 24 MHz crystal, 8N1, FIFOs and unit on, the scratch register and Ingenic's three registers
 * behind the 16550's.  The kernel's early console (arch/mips/xburst2/soc-x2600/serial.c) prints on
 * the first of UARTs 0..3 whose line control register is not 0, and on none if all are.
 */
static void x2600_spl_console(void)
{
    static const struct { hwaddr reg; uint32_t val; } set[] = {
        { 0x20, 0xfc }, { 0x24, 0x10 }, { 0x28, 0 },
        { 0x04, 0 }, { 0x08, 0xef }, { 0x0c, 0x03 },
        { 0x0c, 0x83 }, { 0x04, 0 }, { 0x00, 13 }, { 0x0c, 0x03 }, { 0x08, 0x17 }, { 0x1c, 0xa9 },
    };
    int i;

    for (i = 0; i < ARRAY_SIZE(set); i++) {
        uint32_t v = cpu_to_le32(set[i].val);

        address_space_write(&address_space_memory, X2000_UART + set[i].reg, MEMTXATTRS_UNSPECIFIED, &v, 4);
    }
}

/* ---- spl=run: the boot ROM's hand-over to the SPL on the eMMC ---- */

#define SPL_EMMC_OFFSET 0x4400
#define SPL_MAGIC       0x4d53504c      /* "LPSM" on the disk */
#define SPL_LOAD        0x80001000u
#define SPL_ENTRY       (SPL_LOAD + 0x800)
#define SPL_STACK       SPL_LOAD
#define SPL_MAX         0x7000          /* what lies between the load address and the end of the ROM's 32 KiB */

static bool x2600_rom_boot(X2000State *s)
{
    uint8_t head[512];
    g_autofree uint8_t *spl = NULL;
    uint32_t len;

    if (s->cpm[0xcc >> 2] == 0x42575302) {      /* software asked for USB boot mode */
        return false;
    }
    if (!s->emmc || blk_pread(s->emmc, SPL_EMMC_OFFSET, sizeof(head), head, 0) < 0 || ldl_le_p(head) != SPL_MAGIC) {
        return false;
    }
    len = ldl_le_p(head + 4) * 512;
    if (len <= 0x800 || len > SPL_MAX) {
        return false;
    }
    spl = g_malloc(len);
    if (blk_pread(s->emmc, SPL_EMMC_OFFSET, len, spl, 0) < 0) {
        return false;
    }
    address_space_write(&address_space_memory, SPL_LOAD & 0x1fffffff, MEMTXATTRS_UNSPECIFIED, spl, len);
    cpu_set_pc(CPU(s->cpu[0]), (int32_t)SPL_ENTRY);
    s->cpu[0]->env.active_tc.gpr[29] = (int32_t)SPL_STACK;
    info_report("creator5: boot ROM: the SPL from the eMMC (%u bytes) at %#x", len, SPL_ENTRY);
    return true;
}

static bool x2600_boot(X2000State *s)
{
    MachineState *ms = MACHINE(s);
    g_autofree uint8_t *img = NULL;
    g_autofree char *tmpl = NULL, *line = NULL;
    size_t len = 0;
    uint32_t ep, argv[2], at = ARGV_AT;
    CPUMIPSState *env = &s->cpu[0]->env;

    if (X2600_MACHINE(s)->spl_run) {
        return x2600_rom_boot(s);
    }
    x2600_spl_clocks(s);
    x2600_spl_console();
    if (ms->kernel_filename) {
        gsize n;

        if (!g_file_get_contents(ms->kernel_filename, (gchar **)&img, &n, NULL)) {
            error_report("cannot read the kernel '%s'", ms->kernel_filename);
            exit(1);
        }
        len = n;
        if (!(ep = load_uimage_buf(img, len, ms->kernel_filename))) {
            exit(1);
        }
        tmpl = g_strdup_printf(DEFAULT_CMDLINE, 4);
    } else {
        GptPart ota, kernel, root;
        char sel[16] = "";
        bool second;

        if (!s->emmc) {
            warn_report("no eMMC (-drive if=sd) and no -kernel: nothing to start");
            return false;
        }
        if (!gpt_find(s->emmc, "ota", &ota) || blk_pread(s->emmc, ota.start, sizeof(sel) - 1, sel, 0) < 0) {
            warn_report("the eMMC has no GPT with an 'ota' partition: nothing to start");
            return false;
        }
        second = !strncmp(sel, "ota:kernel2", 11);
        if (!gpt_find(s->emmc, second ? "kernel2" : "kernel", &kernel) ||
            !gpt_find(s->emmc, second ? "rootfs2" : "rootfs", &root)) {
            warn_report("the eMMC lacks the kernel or root partitions the 'ota' partition names");
            return false;
        }
        if (kernel.len > KERNEL_MAX) {
            warn_report("the eMMC's kernel partition is larger than a kernel (%" PRIu64 " MiB): nothing started",
                        kernel.len / MiB);
            return false;
        }
        len = kernel.len;
        img = g_malloc(len);
        if (blk_pread(s->emmc, kernel.start, len, img, 0) < 0 || !(ep = load_uimage_buf(img, len, "eMMC kernel"))) {
            return false;
        }
        tmpl = spl_cmdline(s->emmc, root.number);
        if (!tmpl) {
            tmpl = g_strdup_printf(DEFAULT_CMDLINE, root.number);
        }
    }
    line = ms->kernel_cmdline && *ms->kernel_cmdline ? g_strdup(ms->kernel_cmdline) : fill_cmdline(s, tmpl);
    info_report("creator5: Linux at %#x, command line: %s", ep, line);

    /* argv[0] (empty), argv[1] (the whole line), then the vector */
    argv[0] = cpu_to_le32(0x80000000u | at);
    address_space_write(&address_space_memory, at, MEMTXATTRS_UNSPECIFIED, "", 1);
    at += 4;
    argv[1] = cpu_to_le32(0x80000000u | at);
    address_space_write(&address_space_memory, at, MEMTXATTRS_UNSPECIFIED, line, strlen(line) + 1);
    at = ROUND_UP(at + strlen(line) + 1, 4);
    address_space_write(&address_space_memory, at, MEMTXATTRS_UNSPECIFIED, argv, sizeof(argv));

    env->active_tc.gpr[4] = 2;
    env->active_tc.gpr[5] = (int32_t)(0x80000000u | at);
    env->active_tc.gpr[6] = 0;
    env->active_tc.gpr[7] = 0;
    env->CP0_Status &= ~(1 << CP0St_ERL);      /* the SPL runs with it clear */
    cpu_set_pc(CPU(s->cpu[0]), (int32_t)ep);
    return true;
}

/*
 * The efuse (0x13480000), as Ingenic's SPL (arch/mips/cpu/xburst2/x2600/check_socid.c) and kernel
 * (arch/mips/xburst2/soc-x2600/check_id.c) read it:
 *   0x00 CTRL   bits 26-21 the first word, 18-16 the words less one, 8 power down, 1 write, 0 read
 *   0x04 CFG    read timing (kept)
 *   0x08 STATE  bit 0: the read is done
 *   0x0c + 4n   DATA: the words read
 * A read is done at once.  Programming (bit 1) is not modelled: nothing is burnt, the bit reads done.
 *
 * What is burnt: the SoC information only (words 0x1a-0x1b; the chip id and the rest blank).  It is
 * 20 bits written twice from fuse byte 0x6b: bits 19-16 the chip (1: X2600E, 3: X2600H), 15 the
 * memory's type (1: DDR3), 14-11 its maker, 10-7 its size.  The SPL picks its memory set - and so
 * the memory Linux is told of - by type and size (check_socid() and get_ddr_params() of the SPL;
 * its four sets: X2600M-DDR2 64 MiB, X2600E-DDR3 256 MiB, X2600H-DDR3L 512 MiB, X2600N-DDR3
 * 128 MiB).  Without a valid id it falls back to the set the burning tool writes into its header,
 * blank on the Creator 5's eMMC, and then to the last set, 128 MiB.
 *
 * The Creator 5 has 512 MiB: a real one's /proc/meminfo (2026-12-05: MemTotal 483964 kB, HighTotal
 * 262144 kB) is the SPL's 512 MiB set, 236 MiB low and 256 MiB at 0x30000000.  Its fuse itself has
 * not been read, so its id is inferred: the one that picks that set.  The default id follows the
 * machine's memory: 0x38200 (X2600H, DDR3, size 4: the SPL's 512 MiB set) with 512 MiB, 0x18000
 * (X2600E, DDR3, size 0: its 256 MiB set) with 256 MiB or less - so that what the SPL tells Linux
 * is the memory there is.  The "socid" property sets another id (the memory stays what -m says).
 */
#define EFUSE_SOCINFO   0x1a

#define SOCID_X2600H_512M   0x38200
#define SOCID_X2600E_256M   0x18000

static void x2600_efuse_burn(X2600State *x)
{
    if (!x->socid) {
        x->socid = MACHINE(x)->ram_size <= 256 * MiB ? SOCID_X2600E_256M : SOCID_X2600H_512M;
    }
    memset(x->fuse, 0, sizeof(x->fuse));
    x->fuse[EFUSE_SOCINFO] = (x->socid & 0xff) << 24;
    x->fuse[EFUSE_SOCINFO + 1] = (x->socid >> 8 & 0xfff) | x->socid << 12;
}

static uint64_t x2600_efuse_read(void *opaque, hwaddr addr, unsigned size)
{
    X2600State *x = opaque;

    switch (addr) {
    case 0x00: return x->efuse_ctrl;
    case 0x04: return x->efuse_cfg;
    case 0x08: return x->efuse_state;
    }
    if (addr >= 0x0c && addr < 0x0c + 4 * EFUSE_NDATA) {
        return x->efuse_data[(addr - 0x0c) / 4];
    }
    qemu_log_mask(LOG_UNIMP, "x2600 efuse: read %#" HWADDR_PRIx "\n", addr);
    return 0;
}

static void x2600_efuse_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    X2600State *x = opaque;
    unsigned at = val >> 21 & 0x3f, n = (val >> 16 & 7) + 1, i;

    switch (addr) {
    case 0x00:
        x->efuse_ctrl = val;
        x->efuse_state = 0;
        if ((val & 1) && !(val & (1 << 8))) {
            for (i = 0; i < n; i++) {
                x->efuse_data[i] = at + i < EFUSE_WORDS ? x->fuse[at + i] : 0;
            }
            x->efuse_state |= 1;
        }
        if (val & 2) {
            qemu_log_mask(LOG_UNIMP, "x2600 efuse: programming not modelled (nothing burnt)\n");
            x->efuse_state |= 2;
        }
        return;
    case 0x04:
        x->efuse_cfg = val;
        return;
    }
    if (addr >= 0x0c && addr < 0x0c + 4 * EFUSE_NDATA) {
        x->efuse_data[(addr - 0x0c) / 4] = val;
        return;
    }
    qemu_log_mask(LOG_UNIMP, "x2600 efuse: write %#" HWADDR_PRIx " = %#" PRIx64 "\n", addr, val);
}

static const MemoryRegionOps x2600_efuse_ops = {
    .read = x2600_efuse_read, .write = x2600_efuse_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

/*
 * The memory PHY (0x13011000; Ingenic's "innophy" of the X2600), at the level of the SPL's memory
 * set-up (arch/mips/cpu/xburst2/ddr_innophy_x2600.c, register places in asm/ddr_innophy.h).  Every
 * register keeps what was written; what the SPL waits for comes as from a PHY whose steps
 * succeed:
 *   0x14c PLL_CTRL written      -> 0x180 PLL_LOCK bit 2: the PHY's PLL locked
 *   0x050 ZQ_CALIB_EN bit 5     -> 0x1ac ZQ_CALIB_DONE = 1
 *   0x008 TRAINING_CTRL bit 2   -> 0x188 WL_DONE = 3 (write levelling, both bytes)
 *   0x008 TRAINING_CTRL bit 0   -> 0x184 CALIB_DONE = 3 (read DQS calibration, both bytes),
 *                                  0x1a4 CALIB_ERR without its error bit 6
 * Each at once.  The memory itself works from the start: what the training finds (the delay
 * registers) is not modelled - they read what was written, 0 at first.  The controller's side
 * (0x134f0000, 0x13012000) is the X2000E's model (x2000_soc.c), whose places the X2600 shares.
 */
#define PHY_TRAINING    0x008
#define PHY_ZQ_EN       0x050
#define PHY_PLL_CTRL    0x14c
#define PHY_PLL_LOCK    0x180
#define PHY_CALIB_DONE  0x184
#define PHY_WL_DONE     0x188
#define PHY_CALIB_ERR   0x1a4
#define PHY_ZQ_DONE     0x1ac

static uint64_t x2600_phy_read(void *opaque, hwaddr addr, unsigned size)
{
    X2600State *x = opaque;
    uint32_t v = x->phy[addr >> 2];

    switch (addr & ~3) {
    case PHY_PLL_LOCK: v = x->phy_pll ? v | 4 : v & ~4u; break;
    case PHY_CALIB_DONE: v = x->phy_calib ? 3 : 0; break;
    case PHY_WL_DONE: v = x->phy_wl ? 3 : 0; break;
    case PHY_CALIB_ERR: v &= ~(1u << 6); break;
    case PHY_ZQ_DONE: v = x->phy_zq; break;
    }
    return extract64(v, (addr & 3) * 8, size * 8);
}

static void x2600_phy_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    X2600State *x = opaque;
    hwaddr r = addr & ~3;
    uint32_t v = deposit64(x->phy[addr >> 2], (addr & 3) * 8, size * 8, val);

    x->phy[addr >> 2] = v;
    switch (r) {
    case PHY_PLL_CTRL: x->phy_pll = true; break;
    case PHY_ZQ_EN: x->phy_zq |= v >> 5 & 1; break;
    case PHY_TRAINING:
        x->phy_wl |= v >> 2 & 1;
        x->phy_calib |= v & 1;
        break;
    }
}

static const MemoryRegionOps x2600_phy_ops = {
    .read = x2600_phy_read, .write = x2600_phy_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

static void x2600_soc_reset(void *opaque)
{
    X2600State *x = opaque;

    x->efuse_ctrl = x->efuse_cfg = x->efuse_state = 0;
    memset(x->efuse_data, 0, sizeof(x->efuse_data));
    memset(x->phy, 0, sizeof(x->phy));
    x->phy_pll = x->phy_zq = x->phy_wl = x->phy_calib = false;
}

#define C5_NRST     (1 * 32 + 17)
#define C5_BOOT0    (1 * 32 + 18)

/*
 * The two lines' levels into the file the mainboard chip's emulator looks at
 * (../misc/scribbler_chip_lines.h; gd32h737.c).  The file is in the folder the emulators run
 * in, beside the chips' "world"; it is made when a line first leaves its rest, so a board
 * started by hand that never touches the pins leaves no file behind.
 */
static void x2600_chip_lines(X2000State *s)
{
    static ChipLines *lines;
    static bool low;
    uint32_t level = s->gpio[C5_NRST / 32].level;
    bool nrst = level >> C5_NRST % 32 & 1, boot0 = level >> C5_BOOT0 % 32 & 1;

    if (!lines) {
        if (nrst && !boot0) {
            return;
        }
        lines = cpu_clock_share_file(CHIP_LINES_FILE, sizeof(ChipLines));
        if (!lines) {
            warn_report_once("creator5: cannot share %s: the mainboard chip does not see its reset and BOOT0 lines", CHIP_LINES_FILE);
            return;
        }
    }
    qatomic_set(&lines->boot0, boot0);
    if (!nrst && !low) {
        qatomic_set(&lines->pulses, qatomic_read(&lines->pulses) + 1);
    }
    low = !nrst;
    qatomic_set(&lines->nrst_low, low);
}

static void x2600_chip_line(void *opaque, int n, int level)
{
    x2600_chip_lines(opaque);
}

/* the SoC's reset: its pins are inputs again, the nets at rest */
static void x2600_chip_lines_reset(void *opaque)
{
    x2600_chip_lines(opaque);
}

static void x2600_init(MachineState *ms)
{
    X2000State *s = X2000_MACHINE(ms);
    qemu_irq *lines_irq;

    x2000_init(ms);
    /* the efuse and the memory PHY: the X2600's own, over the X2000E's places (x2000_soc.c) */
    x2600_efuse_burn(X2600_MACHINE(s));
    memory_region_init_io(&X2600_MACHINE(s)->io_efuse, OBJECT(s), &x2600_efuse_ops, s, "x2600.efuse", 0x100);
    memory_region_add_subregion(get_system_memory(), X2600_EFUSE, &X2600_MACHINE(s)->io_efuse);
    memory_region_init_io(&X2600_MACHINE(s)->io_ddr_phy, OBJECT(s), &x2600_phy_ops, s, "x2600.ddr-phy", 0x1000);
    memory_region_add_subregion_overlap(get_system_memory(), X2000_DDR_PHY + 0x1000, &X2600_MACHINE(s)->io_ddr_phy, 1);
    qemu_register_reset(x2600_soc_reset, s);
    /*
     * The touch chip (FlashForge's gt9xx_touch.sh: I2C bus 0, interrupt PC07, reset PC08,
     * 800 x 480 in its module's options).  Its driver is a module FlashForge's start-up loads;
     * the device tree has no node for it.  It reports in the panel's own 480 x 800 frame: the
     * touch screens on it (GrumpyScreen, LVGL with display_rotate: 1) turn its points with
     * the picture, so the window's point (X, Y) must come as (Y, 799 - X) - what a 480 x 800
     * frame with the window's turn of 90 gives (x2000_touch.c).  Reported in the window's
     * 800 x 480 frame, no tap landed.
     */
    x2000_gt9xx_init(s, s->i2c[0], 2 * 32 + 7, -1, 0x14, 480, 800);
    /*
     * PC06 high.  FlashForge's kernel hands its messages to the consoles only while this pin
     * reads high: console_unlock() looks at it (jzgpio_sta_get(2, 6)) on its first five calls
     * and, low, skips every console for good - no console output at all, the early one
     * included, though the kernel runs on.  Seen in the Creator 5's 5.10.186 #6 (console_unlock
     * at 0x80093f20); the pin is presumably a strap or the debug cable's.  Here it is held high,
     * so the console works as on a bench printer.
     */
    qemu_set_irq(s->gpio_in[2 * 32 + 6], 1);
    /*
     * The mainboard chip's reset and boot pin (GD32H737: NRST on PB17, BOOT0 on PB18; Linux's
     * GPIO 49 and 50 - OpenCreator's config-docs/CREATOR5_LIVE_MCU_FLASH.md; FlashForge's
     * ISPCommand and OCFS's drive them through /sys/class/gpio).  While the X2600 does not
     * drive them the nets rest where the chip runs its program: the reset high (the chip's own
     * pull-up on NRST), BOOT0 low (inferred: a board that left it floating would start the
     * chip's ROM loader at random).  Their levels - as outputs and as inputs - go to the chip's
     * emulator through a file both share (x2600_chip_lines()).
     */
    qemu_set_irq(s->gpio_in[C5_NRST], 1);
    qemu_set_irq(s->gpio_in[C5_BOOT0], 0);
    s->gpio[C5_NRST / 32].watch |= 1u << C5_NRST % 32 | 1u << C5_BOOT0 % 32;
    lines_irq = qemu_allocate_irqs(x2600_chip_line, s, 2);
    s->gpio_out[C5_NRST] = lines_irq[0];
    s->gpio_out[C5_BOOT0] = lines_irq[1];
    qemu_register_reset(x2600_chip_lines_reset, s);
}

static char *x2600_get_spl(Object *obj, Error **errp)
{
    return g_strdup(X2600_MACHINE(obj)->spl_run ? "run" : "played");
}

/* (not object_class_property_add_uint32_ptr: that takes one value's address for the whole class, not an offset) */
static void x2600_get_socid(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &X2600_MACHINE(obj)->socid, errp);
}

static void x2600_set_socid(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    uint32_t id;

    if (!visit_type_uint32(v, name, &id, errp)) {
        return;
    }
    if (id > 0xfffff) {
        error_setg(errp, "socid: 20 bits (0 to 0xfffff)");
        return;
    }
    X2600_MACHINE(obj)->socid = id;
}

static void x2600_set_spl(Object *obj, const char *value, Error **errp)
{
    if (strcmp(value, "run") && strcmp(value, "played")) {
        error_setg(errp, "spl: run or played");
        return;
    }
    X2600_MACHINE(obj)->spl_run = !strcmp(value, "run");
}

static void creator5_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    X2000MachineClass *xc = X2000_MACHINE_CLASS(oc);

    mc->desc = "FlashForge Creator 5 mainboard (Ingenic X2600)";
    mc->init = x2600_init;
    mc->default_ram_size = 512 * MiB;
    mc->default_ram_id = "x2600.ram";
    xc->soc = &x2600_layout;
    xc->boot = x2600_boot;
    xc->console_uart = 0;
    /*
     * The 480 x 800 panel on its side, the other way round from the K1's: what is drawn for it
     * stands a quarter turn counter-clockwise in the frame buffer (OpenCreator's boot logo,
     * gen-bootlogo.py; GrumpyScreen's display_rotate: 1), so the window turns it clockwise.
     */
    xc->rotate = 90;
    /*
     * The buzzer: PWM channel 13, on PC12 (the device tree's pwm13_pc; FlashForge's cmd_pwm and
     * OpenCreator's beeper call it "pc12").  Seen: cmd_pwm set_wc pc12 wrote channel 13's WCFG.
     */
    xc->buzzer_pwm = 13 + 1;
    object_class_property_add_str(oc, "spl", x2600_get_spl, x2600_set_spl);
    object_class_property_set_description(oc, "spl",
        "How Linux is started: played (default) - the SPL's work is done in its place; "
        "run - the boot ROM hands over to the SPL on the eMMC (0x4400), which sets clocks and memory up and starts Linux itself");
    object_class_property_add(oc, "socid", "uint32", x2600_get_socid, x2600_set_socid, NULL, NULL);
    object_class_property_set_description(oc, "socid",
        "The SoC information burnt into the efuse (20 bits; 0, the default: by the memory - 0x38200, an X2600H with "
        "512 MiB of DDR3, with -m 512M; 0x18000, an X2600E with 256 MiB, with -m 256M or less. The SPL picks its memory set by it)");
}


static const TypeInfo x2600_types[] = {
    {
        .name = MACHINE_TYPE_NAME("creator5"),
        .parent = TYPE_X2000_MACHINE,
        .instance_size = sizeof(X2600State),
        .class_init = creator5_class_init,
    },
};

DEFINE_TYPES(x2600_types)
