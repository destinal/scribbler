/*
 * Creality's printer mainboards with the Allwinner T113-i (two Cortex-A7): the Creality Hi's,
 * the K2's, the K3's.  What differs between them is the machine's properties.
 *
 * The chip's first-stage loader (boot0) is not part of Creality's firmware updates, so the
 * machine plays it: "-bios FILE" is the update's boot package ("uboot": Allwinner's TOC1 with
 * U-Boot, OP-TEE and the device tree).  Each part goes where its header says, and the first
 * processor starts in OP-TEE, in the secure world, with U-Boot as where to go on from there
 * - what boot0 does once it has set the memory up.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/datadir.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/core/loader.h"
#include "hw/arm/machines-qom.h"
#include "hw/char/serial-mm.h"
#include "chardev/char-fe.h"
#include "hw/i2c/i2c.h"
#include "hw/i2c/allwinner-i2c.h"
#include "qapi/visitor.h"
#include "ui/input.h"
#include "hw/intc/arm_gic.h"
#include "hw/misc/unimp.h"
#include "../misc/scribbler_sound.h"
#include "hw/sd/allwinner-sdhost.h"
#include "hw/sd/sd.h"
#include "system/block-backend.h"
#include "system/blockdev.h"
#include "hw/timer/allwinner-a10-pit.h"
#include "hw/usb/hcd-ehci.h"
#include "hw/usb/hcd-ohci.h"
#include "system/address-spaces.h"
#include "system/reset.h"
#include "system/runstate.h"
#include "system/device_tree.h"
#include <libfdt.h>
#include <math.h>
#include "migration/vmstate.h"
#include "ui/console.h"
#include "ui/pixel_ops.h"
#include "qemu/timer.h"
#include "system/system.h"
#include "target/arm/cpu.h"
#include "target/arm/cpu-qom.h"
#include "target/arm/gtimer.h"
#include "target/arm/arm-powerctl.h"
#include "hw/misc/scribbler_jpeg.h"
#include "t113_dma.h"
#include "t113_spi.h"
#include "t113_ledc.h"
#include "t113_can.h"
#include "t113_g2d.h"

#define T113_NCPU       2
#define T113_RAM_BASE   0x40000000u
#define T113_NSPI       224

/* where things are (the chip's manual; the same in the board's device tree) */
#define T113_PIO        0x02000000u
#define T113_CCU        0x02001000u
#define T113_RTC        0x07090000u
#define T113_IOMMU      0x02010000u
#define T113_TIMER      0x02050000u
#define T113_WDT        0x020500a0u     /* the watchdog, in the timer block */
#define T113_TWD        0x07020800u     /* the secure watchdog */
#define T113_SID        0x03006000u     /* the chip's identity and fuses */
#define T113_LEDC       0x02008000u     /* the LED strip controller */
#define T113_CAN0       0x02504000u     /* two CAN controllers, 0x400 apart */
#define T113_G2D        0x05410000u     /* the 2D accelerator */
#define T113_TWI0       0x02502000u     /* four I2C buses, 0x400 apart; the touch chip is on one of them */
#define T113_DMA        0x03002000u
#define T113_MMC0       0x04020000u     /* an SD card's, on the boards that have one */
#define T113_SPI0       0x04025000u     /* the SPI-NAND flash chip's, on the boards that start from one */
#define T113_UART0      0x02500000u     /* six of them, 0x400 apart */
#define T113_UART_HZ    50000000        /* their clock: APB1, 600 MHz / 12 as the printers' kernel has it (clk_summary) */
#define T113_MMC1       0x04021000u     /* the Wi-Fi chip's (SDIO) */
#define T113_VE         0x01c0e000u     /* the video engine */
#define T113_VE_SPI     66
#define T113_MMC2       0x04022000u     /* the eMMC's controller */
#define T113_DE         0x05000000u     /* display engine: 4 MiB of registers */
#define T113_TCON       0x05460000u     /* its timing controllers */
#define T113_DSI        0x05450000u     /* the MIPI-DSI host, and at 0x1000 its line drivers */
#define T113_R_CPUCFG   0x07000400u     /* where each processor is to start (0x1c4, 0x1c8) */
#define T113_CPUCFG     0x09010000u     /* the processors' reset lines */
#define T113_EHCI1      0x04200000u     /* the USB socket: high speed, and at 0x400 the slower kind */
#define T113_EHCI0      0x04101000u     /* the same for the other USB port, when that is switched to "host" */
#define T113_GIC_DIST   0x03021000u
#define T113_GIC_CPU    0x03022000u
#define T113_GIC_HYP    0x03024000u
#define T113_GIC_VCPU   0x03026000u

/* shared interrupts, as the device tree counts them (without the GIC's first 32) */
#define T113_IRQ_UART0  2
#define T113_IRQ_LEDC   20
#define T113_IRQ_CAN0   21              /* the second controller's follows */
#define T113_IRQ_G2D    89
#define T113_IRQ_TWI0   9               /* the four buses' follow one another */
#define T113_IRQ_SPI0   15
#define T113_IRQ_MMC0   40
#define T113_IRQ_DMA    50
#define T113_DRQ_SPI0   22              /* SPI0's request line at the DMA controller */
#define T113_IRQ_EHCI0  30
#define T113_IRQ_OHCI0  31
#define T113_IRQ_EHCI1  33
#define T113_IRQ_OHCI1  34
#define T113_IRQ_MMC1   41
#define T113_IRQ_MMC2   42
#define T113_IRQ_PB     69              /* the pins of port B; each further port two on */
#define T113_IRQ_TIMER0 59
#define T113_IRQ_LCD     90
#define T113_IRQ_DSI     92
#define T113_IRQ_TIMER1 60
#define T113_IRQ_WDT    63

/* each processor's own */
#define T113_PPI_MAINT  9
#define T113_PPI_HYP    10
#define T113_PPI_VIRT   11
#define T113_PPI_SEC    13
#define T113_PPI_PHYS   14

/* what boot0 says it started from (U-Boot's header; the names of Allwinner's spare_head.h) */
#define T113_STORAGE_EMMC 2
#define T113_STORAGE_SPI_NAND 5

/* where boot0 leaves the kernel's device tree for U-Boot (found by trying: U-Boot looks nowhere else) */
#define T113_DTB_ADDR   0x43200000u

#define PIO_PORTS        7               /* A (not there on this chip) to G */
#define T113_DE_SIZE     0x400000

/*
 * One machine for every printer mainboard with this chip, "creality-t113"; what differs
 * between the printers is given as its properties (t113_machine_class_init has the list):
 * the panel (dots, how it is connected, what it says it is, how it sits in the printer) and
 * what hangs on the RS-485 line and on which UART that is.  "creality-hi" is the same machine
 * with the Creality Hi's values (t113_hi_instance_init).
 */
#define TYPE_T113_MACHINE MACHINE_TYPE_NAME("creality-t113")
OBJECT_DECLARE_SIMPLE_TYPE(T113State, T113_MACHINE)

struct T113State {
    MachineState parent_obj;

    ARMCPU *cpu[T113_NCPU];
    DeviceState *gic;
    MemoryRegion ccu, sram, rom, rtc;
    uint32_t ccu_regs[0x1000 / 4];
    uint32_t rtc_regs[0x400 / 4];
    int64_t rtc_offset;                 /* the RTC's seconds less those of the machine's clock */
    bool rtc_set;                       /* the RTC has been started: it keeps its time and registers through a reset */
    uint32_t optee_entry, uboot_entry;

    /* the watchdog (t113_wdt_write()) */
    MemoryRegion wdt;
    uint32_t wdt_regs[8];
    QEMUTimer *wdt_timer;
    int64_t wdt_start;                  /* when it last began to count */
    qemu_irq wdt_irq;
    MemoryRegion twd;                   /* the secure watchdog (t113_twd_write()) */
    uint32_t twd_regs[0x400 / 4];

    MemoryRegion iommu, cpucfg, r_cpucfg;
    uint32_t cpucfg_regs[0x100 / 4], r_cpucfg_regs[0x400 / 4];
    uint32_t iommu_regs[0x400 / 4];
    /* the printer's own, from the machine's properties */
    uint32_t screen_w, screen_h;        /* the panel's dots */
    bool panel_dsi;                     /* the panel hangs on the MIPI-DSI host, not on the RGB pins */
    uint8_t panel_id[3];                /* what a DSI panel answers when asked who it is (registers 0xda, 0xdb, 0xdc) */
    int32_t rs485_uart;                 /* which UART is the RS-485 line; -1: none */
    char *rs485_boards;                 /* a file describing the boards on it (t113_rs485.c) */
    char *rs485_unit;                   /* the character device that is the line to a unit in an emulator of its own */
    bool rs485_hi;                      /* ... or the Creality Hi's boards, which are built in */
    bool debug_uart;                    /* the unused second UART switched on in the device tree */
    uint32_t rotate;                    /* the window shows the picture turned clockwise by 0, 90, 180 or 270 degrees */
    char *rs485_store;                  /* a file for what the motor drives are told to keep (t113_rs485.c) */
    char *eeprom;                       /* the file that keeps the mainboard's memory chip (t113_bl24c16_init()) */
    char *cfs, *cfs_link, *cfs_store;   /* filament boxes on the RS-485 line: their description; the file they share with the
                                         * machine; the file that keeps how they were left */
    bool storage_nand;                  /* it starts from a SPI-NAND chip (and has an SD card), not from an eMMC */
    bool no_wifi;                       /* no Wi-Fi chip that is modelled here on the second SD controller */
    bool wifi_rtl8189fs;                /* a Realtek RTL8189FS there instead of the AIC8800DC */
    uint32_t touch_twi;                 /* which I2C bus the touch chip is on */
    uint32_t touch_pin;                 /* ... and which pin its interrupt line (port * 32 + pin) */
    /*
     * usb-power: USB devices whose 5 V a pin switches (the cameras: Creality's usb_host_5v.sh and
     * *_cam_power.sh switch them so that the system finds them after its hotplug handling is up).
     * A device is plugged in while its pin is at its "on" level, or while the pin is not an
     * output - unless the level is "driven-low" / "driven-high": then only while the chip drives
     * it so (the board holds the switch off).  A "sense" pin reads high while the 5 V is on (the
     * K2's OTG port, whose role follows PG7).
     */
    struct {
        uint32_t pin;
        int sense;                      /* port * 32 + pin, or -1 */
        bool on_high, driven, on;
        char dev[32];
    } usb_power[4];
    int n_usb_power;
    char *usb_power_text;
    uint32_t eeprom_twi;                /* which I2C bus the mainboard's small memory chip is on */
    uint32_t chip_id;                   /* what the chip says it is (the SID's first word); 0: no SID is made */
    bool has_ledc;                      /* the board uses the chip's LED strip controller */
    int32_t can;                        /* which of the chip's two CAN controllers the board uses; -1: none */
    uint32_t console_uart;              /* the UART that is the system's console: the first -serial (0, the default) */
    uint32_t sd_slot;                   /* storage=nand: the SD controller the card is on (0 or 1; 1: its card detect is PF6) */
    char *rv_control_id;                /* the line to the emulator of the chip's own RISC-V core (t113_c906.c) */
    CharFrontend rv_control;
    bool rv_run;                        /* that core is out of reset */
    MemoryRegion sid;
    T113Ledc *ledc;
    T113Can *can_dev;
    bool has_g2d;                       /* the 2D accelerator is made (the SPARKX i7's screen program draws through it) */
    T113G2d *g2d;
    T113Dma *dma;
    T113Spi *spi;

    /* the PWM channels, of which one drives the buzzer (t113_buzzer_update()) */
    MemoryRegion pwm;
    uint32_t pwm_regs[0x400 / 4];
    int32_t buzzer_pwm;                 /* the buzzer's channel; -1: none */
    int buzzer_hz, buzzer_duty;         /* what it was last told to do */
    int32_t backlight_pwm;              /* the PWM channel that dims the panel's backlight (t113_backlight()); -1: none */
    uint32_t backlight_pin;             /* ... the pin that switches it on */
    bool backlight_low;                 /* ... lit while the channel's line is low */

    /* the thermal sensor (t113_ths_tick()) */
    MemoryRegion ths;
    uint32_t ths_regs[0x100 / 4];
    QEMUTimer *ths_timer;
    qemu_irq ths_irq;
    double ths_temp;                    /* the chip's temperature, degrees Celsius */
    int64_t ths_at;                     /* when it was last brought up to date (virtual ns) */

    /* the pins */
    MemoryRegion pio;
    uint32_t pio_regs[0x400 / 4];
    uint32_t pin_level[PIO_PORTS];      /* what is put on each pin from outside */
    qemu_irq pio_irq[PIO_PORTS];
    qemu_irq *pin_in;                   /* PIO_PORTS * 32: to put a level on a pin */

    /* the screen */
    MemoryRegion de, tcon;
    uint32_t de_regs[T113_DE_SIZE / 4];
    uint32_t tcon_regs[0x12000 / 4];
    QemuConsole *con;
    QEMUTimer *frame;
    qemu_irq lcd_irq;
    MemoryRegion dsi;
    uint32_t dsi_regs[0x2000 / 4];
    qemu_irq dsi_irq;
    int64_t frame_at;                   /* when the picture now being sent began */
    bool dsi_debug;

    /* the video engine */
    MemoryRegion ve;
    uint32_t ve_regs[0x1000 / 4];
    uint8_t ve_quant[2][64];            /* [1] for brightness, [0] for colour */
    uint32_t ve_ram[512], ve_ram_at;    /* the Huffman tables, as the program lays them out */
    qemu_irq ve_irq;
};

/*
 * The screen.  The display engine composes its layers and the timing controller sends the
 * picture to the panel; here the picture is made of the two layers Creality's programs use,
 * as the kernel's driver sets them up: a video layer (the start-up animation) and over it
 * the drawn one, as transparent as its pixels say.  Neither is scaled or moved; all other
 * registers keep what is written.
 * The timing controller reports the start of each picture (60 a second), which the driver
 * waits for when it changes anything.
 */
/*
 * A layer's registers, in words: 0 attributes (bit 0: shown; bits 1-2: how transparent, 0 by
 * each pixel's own value, 1 by bits 24-31 here; bits 8-12: pixel format), 1 size (height - 1
 * << 16 | width - 1), 3.. bytes a line, then where in memory - for the video layer three of
 * each (brightness and two colours), for the other one.
 */
#define DE_VI           0x102000        /* mixer 0, channel 0: video */
#define DE_UI           0x103000        /* mixer 0, channel 1: the drawn picture, over the video */
#define TCON_LCD        0x1000          /* the panel's controller within T113_TCON */
#define TCON_GCTL       (TCON_LCD + 0x00)   /* bit 31: on */
#define TCON_GINT0      (TCON_LCD + 0x04)   /* bit 31: tell about each picture; bit 15: one began */

static uint64_t t113_de_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;

    return s->de_regs[addr / 4];
}

static void t113_de_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;

    s->de_regs[addr / 4] = value;
}

static void t113_lcd_irq(T113State *s)
{
    uint32_t v = s->tcon_regs[TCON_GINT0 / 4];

    qemu_set_irq(s->lcd_irq, (v & BIT(31)) && (v & BIT(15)));
}

static uint64_t t113_tcon_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;

    return s->tcon_regs[addr / 4];
}

static void t113_tcon_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;

    s->tcon_regs[addr / 4] = value;
    if (addr == TCON_GINT0) {
        t113_lcd_irq(s);
    }
}

static const MemoryRegionOps t113_de_ops = {
    .read = t113_de_read,
    .write = t113_de_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

static const MemoryRegionOps t113_tcon_ops = {
    .read = t113_tcon_read,
    .write = t113_tcon_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

/*
 * The MIPI-DSI host (the K2's panel hangs on it; the Hi's is on the RGB pins and leaves this
 * alone).  From the driver of Allwinner's vendor kernel for this chip family (disp2,
 * lowlevel_v2x/de_dsi.c, "version 40"; the copy in github.com/rvboards/linux_kernel_for_d1).
 * The host runs a small programme of "instructions"; writing bit 0 of 0x10 starts it, and
 * 0x48 says which instruction follows which (four bits each, by the number of the one before):
 *   LPDT (4) after the idle state (0): the packet at 0x300, of (0x200 & 0xff) + 1 bytes, goes
 *     to the panel in low-power mode; when a turn of the bus follows it (TBA, 1), the panel's
 *     answer is at 0x240, its length less one in bits 16-20 of 0x200 and bit 25 set there;
 *   NOP (6) or HSC (2): the picture - goes on until stopped, and each picture's start sets bit
 *     2 of the flags in 0x04 (high half; the low half says which flags interrupt; a flag is
 *     cleared by writing it).
 * Bit 0 of 0x10 reads 1 while the programme runs: the picture's goes on, a packet's is over
 * at once here.  All other registers, and the line drivers' at 0x1000, keep what is written.
 *
 * The panel, a Sitronix ST7701S (Creality's "st7701_9bit_mipi_tjc_480_800"): commands written
 * are taken and forgotten; read, it says who it is - registers 0xda, 0xdb, 0xdc a byte each,
 * the three together as 0x04 - the bytes the printer's device tree lists as lcd_id_1..3.
 * What it answers to any other read is not known here: a zero.
 */
#define DSI_GINT0       0x04
#define DSI_CTL0        0x10
#define DSI_SIZE0       0x18
#define DSI_SIZE1       0x1c
#define DSI_JUMP        0x48
#define DSI_CMD_CTL     0x200
#define DSI_CMD_RX      0x240
#define DSI_LINE        0x2e0
#define DSI_CMD_TX      0x300

static uint8_t dsi_ecc(uint32_t h)
{
    static const uint32_t rows[6] = { 0xf12cb7, 0xf2555b, 0x749a6d, 0xb8e38e, 0xdf03f0, 0xeffc00 };
    uint8_t ecc = 0;
    int i;

    for (i = 0; i < 6; i++) {
        ecc |= (ctpop32(h & rows[i]) & 1) << i;
    }
    return ecc;
}

static uint16_t dsi_crc(const uint8_t *p, int n)
{
    uint16_t c = 0xffff;
    int bit;

    while (n--) {
        c ^= *p++;
        for (bit = 0; bit < 8; bit++) {
            c = c & 1 ? (c >> 1) ^ 0x8408 : c >> 1;
        }
    }
    return c;
}

static void t113_dsi_irq(T113State *s)
{
    uint32_t v = s->dsi_regs[DSI_GINT0 / 4];

    qemu_set_irq(s->dsi_irq, ((v >> 16) & v & 0xffff) != 0);
}

static bool t113_dsi_video(T113State *s)
{
    int first = s->dsi_regs[DSI_JUMP / 4] & 0xf;

    return (s->dsi_regs[0] & 1) && (s->dsi_regs[DSI_CTL0 / 4] & 1) && (first == 6 || first == 2);
}

/* the panel's answer to a read of one of its registers: how many bytes */
static int t113_panel_read(T113State *s, uint8_t reg, uint8_t *out)
{
    const uint8_t *id = s->panel_id;

    switch (reg) {
    case 0x04:
        memcpy(out, id, 3);
        return 3;
    case 0xda: case 0xdb: case 0xdc:
        out[0] = id[reg - 0xda];
        return 1;
    default:
        out[0] = 0;
        return 1;
    }
}

static void t113_dsi_start(T113State *s)
{
    uint32_t *r = s->dsi_regs, jump = r[DSI_JUMP / 4];
    uint8_t tx[256], rx[32] = { 0 }, data[16];
    int n = (r[DSI_CMD_CTL / 4] & 0xff) + 1, i, len;
    bool turn = ((jump >> 16) & 0xf) == 7 && ((jump >> 28) & 0xf) == 1;

    if ((jump & 0xf) != 4) {
        return;                         /* the picture's programme: it runs on (t113_dsi_video) */
    }
    for (i = 0; i < n; i++) {
        tx[i] = r[(DSI_CMD_TX + i) / 4] >> (i % 4 * 8);
    }
    if (s->dsi_debug) {
        g_autoptr(GString) hex = g_string_new(NULL);

        for (i = 0; i < n; i++) {
            g_string_append_printf(hex, "%02x", tx[i]);
        }
        fprintf(stderr, "dsi %12.6f > %s%s\n", qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 1e9, hex->str, turn ? "  (read)" : "");
    }
    r[DSI_CTL0 / 4] &= ~1u;             /* sent */
    r[DSI_CMD_CTL / 4] |= BIT(9);
    if (!turn) {
        return;
    }
    /* 0x06: read a register (DCS); 0x04, 0x14, 0x24: the same asked the "generic" way */
    if (tx[0] != 0x06 && (tx[0] & 0xcf) != 0x04) {
        return;                         /* nothing asked: nothing comes back */
    }
    len = t113_panel_read(s, tx[1], data);
    if (len <= 2) {
        rx[0] = (tx[0] == 0x06 ? 0x20 : 0x10) | len;
        rx[1] = data[0];
        rx[2] = len == 2 ? data[1] : 0;
        rx[3] = dsi_ecc(rx[0] | rx[1] << 8 | rx[2] << 16);
        n = 4;
    } else {
        rx[0] = tx[0] == 0x06 ? 0x1c : 0x1a;
        rx[1] = len;
        rx[3] = dsi_ecc(rx[0] | rx[1] << 8);
        memcpy(rx + 4, data, len);
        stw_le_p(rx + 4 + len, dsi_crc(data, len));
        n = 4 + len + 2;
    }
    for (i = 0; i < 32; i += 4) {
        r[(DSI_CMD_RX + i) / 4] = ldl_le_p(rx + i);
    }
    r[DSI_CMD_CTL / 4] = (r[DSI_CMD_CTL / 4] & ~(0x1fu << 16)) | (n - 1) << 16 | BIT(25);
    if (s->dsi_debug) {
        fprintf(stderr, "dsi %12.6f < %02x%02x%02x%02x...\n", qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 1e9, rx[0], rx[1], rx[2], rx[3]);
    }
}

static uint64_t t113_dsi_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;
    uint32_t v = s->dsi_regs[addr / 4];

    if ((addr & ~3) == DSI_LINE && t113_dsi_video(s)) {
        /*
         * The line being sent.  The host counts from the start of the vertical sync pulse,
         * and tells of a picture ("vertical blanking", t113_frame) when its last line is
         * out: at sync + back porch + lines.  Inferred from the driver's arithmetic, which
         * adds the front porch to this count, takes the whole from it when it is more, and
         * wants the result - lines into the blanking - under ten or so when it is told.
         */
        uint32_t size0 = s->dsi_regs[DSI_SIZE0 / 4], size1 = s->dsi_regs[DSI_SIZE1 / 4];
        uint32_t total = (size1 >> 16) & 0x1fff;
        uint32_t shown_by = (size0 & 0xfff) + ((size0 >> 16) & 0xfff) + (size1 & 0xfff);
        int64_t gone = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->frame_at;

        if (total) {
            v = (v & ~0x1fffu) | (shown_by + (uint32_t)(gone * total * 60 / NANOSECONDS_PER_SECOND)) % total;
        }
    }
    return extract64(v, (addr & 3) * 8, size * 8);
}

static void t113_dsi_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;
    uint32_t *reg = &s->dsi_regs[addr / 4], was = *reg, v = deposit64(was, (addr & 3) * 8, size * 8, value);

    switch (addr & ~3) {
    case DSI_GINT0:
        /* a flag written as 1 is cleared (the driver writes back what it read, with the flag) */
        *reg = (v & 0xffff) | (was & ~v & 0xffff0000);
        t113_dsi_irq(s);
        return;
    case DSI_CMD_CTL:
        /* "sent", "an answer is there", "too long an answer": cleared by writing them */
        *reg = (v & ~(BIT(9) | BIT(25) | BIT(26))) | (was & ~v & (BIT(9) | BIT(25) | BIT(26)));
        return;
    case DSI_CTL0:
        *reg = v;
        if ((v & ~was) & 1) {
            t113_dsi_start(s);
        }
        return;
    }
    *reg = v;
}

static const MemoryRegionOps t113_dsi_ops = {
    .read = t113_dsi_read,
    .write = t113_dsi_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
};

static void t113_frame(void *opaque)
{
    T113State *s = opaque;

    s->frame_at = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    if (t113_dsi_video(s)) {
        s->dsi_regs[DSI_GINT0 / 4] |= BIT(16 + 2);
        t113_dsi_irq(s);
    }
    if (s->tcon_regs[TCON_GCTL / 4] & BIT(31)) {
        s->tcon_regs[TCON_GINT0 / 4] |= BIT(15);
        t113_lcd_irq(s);
    }
    timer_mod(s->frame, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + NANOSECONDS_PER_SECOND / 60);
}

/*
 * Starting the second processor.  The firmware (OP-TEE, asked by the kernel) writes where it
 * is to begin into the "soft entry" register of its number and lets go of its reset line: a
 * bit for each processor in the first register here.  On the chip the processor then runs
 * the boot ROM, which jumps to that address, still in the secure world; here it starts there.
 */
static uint64_t t113_cpucfg_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;

    return s->cpucfg_regs[addr / 4];
}

static void t113_cpucfg_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;
    uint32_t was = s->cpucfg_regs[addr / 4];
    int i;

    s->cpucfg_regs[addr / 4] = value;
    for (i = 1; addr == 0 && i < T113_NCPU; i++) {
        if ((value & ~was) & BIT(i)) {
            arm_set_cpu_on(arm_cpu_mp_affinity(s->cpu[i]), s->r_cpucfg_regs[(0x1c4 + i * 4) / 4], 0, 3, false);
        } else if ((was & ~value) & BIT(i)) {
            arm_set_cpu_off(arm_cpu_mp_affinity(s->cpu[i]));
        }
    }
}

static uint64_t t113_r_cpucfg_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;

    return s->r_cpucfg_regs[addr / 4];
}

static void t113_r_cpucfg_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;

    s->r_cpucfg_regs[addr / 4] = value;
}

static const MemoryRegionOps t113_cpucfg_ops = {
    .read = t113_cpucfg_read,
    .write = t113_cpucfg_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

static const MemoryRegionOps t113_r_cpucfg_ops = {
    .read = t113_r_cpucfg_read,
    .write = t113_r_cpucfg_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

/*
 * The pins.  Each port has 0x30 bytes of registers: what each pin is for (four bits a pin;
 * 0 input, 1 output, 14 interrupt), then at 0x10 the levels.  From 0x200 each port has 0x20
 * bytes for its interrupts: when a pin asks (four bits a pin: 0 rising, 1 falling, 2 while
 * high, 3 while low, 4 any change), at 0x10 which pins may, at 0x14 which have.  Read back,
 * the levels are what the chip drives on its outputs and what is put on the others from
 * outside; nothing outside pulls a pin up, so an unconnected input reads 0.
 */
static bool t113_pin_is_output(T113State *s, int port, int pin)
{
    return ((s->pio_regs[(port * 0x30 + (pin / 8) * 4) / 4] >> (pin % 8 * 4)) & 0xf) == 1;
}

static uint32_t t113_pio_levels(T113State *s, int port)
{
    uint32_t v = 0;
    int pin;

    for (pin = 0; pin < 32; pin++) {
        uint32_t from = t113_pin_is_output(s, port, pin) ? s->pio_regs[(port * 0x30 + 0x10) / 4] : s->pin_level[port];

        v |= from & BIT(pin);
    }
    return v;
}

static void t113_pio_irqs(T113State *s, int port)
{
    uint32_t *e = &s->pio_regs[(0x200 + port * 0x20) / 4];
    int pin;

    for (pin = 0; pin < 32; pin++) {        /* a pin that asks while high or low goes on asking */
        int how = (e[pin / 8] >> (pin % 8 * 4)) & 0xf;
        bool level = s->pin_level[port] & BIT(pin);

        if ((how == 2 && level) || (how == 3 && !level)) {
            e[5] |= BIT(pin);
        }
    }
    qemu_set_irq(s->pio_irq[port], (e[5] & e[4]) != 0);
}

static void t113_pin_set(void *opaque, int n, int level)
{
    T113State *s = opaque;
    int port = n / 32, pin = n % 32;
    uint32_t *e = &s->pio_regs[(0x200 + port * 0x20) / 4];
    int how = (e[pin / 8] >> (pin % 8 * 4)) & 0xf;
    bool was = s->pin_level[port] & BIT(pin);

    s->pin_level[port] = deposit32(s->pin_level[port], pin, 1, !!level);
    if (was != !!level && (how == 4 || (how == 0 && level) || (how == 1 && !level))) {
        e[5] |= BIT(pin);
    }
    t113_pio_irqs(s, port);
}

/*
 * The buzzer.  Not one of Creality's Allwinner printers has a sound card (the codec is
 * "disabled" in every device tree); what they have is a buzzer that the screen's programs
 * drive from Linux through sysfs, in one of two ways:
 * - a PWM channel (0x02000c00; the Hi, the Ender-3 V4 and V3 Mega: channel 6 on PF4,
 *   /usr/bin/buzzer.sh "6 250000 125000 ..." = 4 kHz at 50 %; the K3: channel 2, the SPARKX
 *   i7: channel 5, the i8 on its own board: channel 0, with tunes - beep_sound.sh): a piezo
 *   that sounds at the channel's frequency while the channel is enabled;
 * - the same pin PF4 as a plain output (the K2 family: beep.sh, gpio164): on or off; taken
 *   to be a buzzer that sounds by itself at the 4 kHz the script's older PWM lines name.
 * The machine's "buzzer-pwm" says which channel (6 unless given).  Each change is told to the
 * launcher (../misc/scribbler_sound.h); no sound is made here.
 *
 * The PWM block's registers, as far as they matter (Allwinner's manual for the D1, whose
 * block this is): 0x20 + 4 * (channel / 2) the clock of a pair of channels (bits 8:7 its
 * source: 0 the 24 MHz crystal, 1 APB0, taken as 100 MHz; bits 3:0 n: divided by 2^n), 0x80
 * the channels' enable bits, 0x100 + 0x20 * channel its control (bits 7:0 a further divider
 * less one), 0x104 + 0x20 * channel its period (bits 31:16 the whole cycle less one, bits
 * 15:0 the active part), in ticks of the divided clock.  Every register reads back what was
 * written, as the catch-all there before did not: the driver changes single bits in them.
 */
#define T113_PWM        0x02000c00u
#define BUZZER_PIN      (5 * 32 + 4)    /* PF4 */
#define BUZZER_OWN_HZ   4000

static void t113_buzzer_update(T113State *s)
{
    int n = s->buzzer_pwm, hz = 0, duty = 0;

    if (n < 0) {
        return;
    }
    if (t113_pin_is_output(s, BUZZER_PIN / 32, BUZZER_PIN % 32)) {
        if (s->pio_regs[(BUZZER_PIN / 32 * 0x30 + 0x10) / 4] & BIT(BUZZER_PIN % 32)) {
            hz = BUZZER_OWN_HZ;
            duty = 100;
        }
    } else if (s->pwm_regs[0x80 / 4] & BIT(n)) {
        uint32_t clock = s->pwm_regs[(0x20 + (n / 2) * 4) / 4], period = s->pwm_regs[(0x104 + n * 0x20) / 4];
        double ticks = ((clock >> 7 & 3) == 1 ? 100e6 : 24e6) / (1 << (clock & 15)) / ((s->pwm_regs[(0x100 + n * 0x20) / 4] & 0xff) + 1);
        uint32_t whole = (period >> 16) + 1, active = period & 0xffff;

        if (active && active < whole && ticks / whole >= 20 && ticks / whole <= 20000) {
            hz = (int)(ticks / whole + 0.5);
            duty = (int)(active * 100.0 / whole + 0.5);
        }
    }
    if (hz != s->buzzer_hz || duty != s->buzzer_duty) {
        s->buzzer_hz = hz;
        s->buzzer_duty = duty;
        sound_log("buzzer", g_get_real_time(), qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), hz, duty);
    }
}

/*
 * The panel's backlight, on boards whose device tree has the display driver run it
 * (lcd_pwm_used): a PWM channel sets how bright (lcd_pwm_ch, lcd_pwm_freq) and a pin switches
 * it on (lcd_bl_en, an output that is high for on).  The K2 family: channel 5 at 10 kHz and
 * PF0, lit while the line is low (lcd_pwm_pol = 1); the Hi and the Ender-3 V4 the same with
 * the line high.  The window shows the picture as bright as the share of each period the
 * line spends at its lit level (control bit 8: the level of the active part; period bits
 * 15:0: the active part, bits 31:16: the whole cycle less one) and black while the pin is
 * off or not an output.  A channel that is switched off leaves its line low.
 * The machine's "backlight" (CHANNEL:PIN[:low]) says which; without it the window is always
 * lit, as before the backlight was modelled.  Returns 0 (dark) to 256 (full).
 */
static int t113_backlight(T113State *s)
{
    int n = s->backlight_pwm, port = s->backlight_pin / 32, pin = s->backlight_pin % 32;
    uint32_t period, whole, active;
    bool high;

    if (n < 0) {
        return 256;
    }
    if (!t113_pin_is_output(s, port, pin) || !(s->pio_regs[(port * 0x30 + 0x10) / 4] & BIT(pin))) {
        return 0;
    }
    if (!(s->pwm_regs[0x80 / 4] & BIT(n))) {
        return s->backlight_low ? 256 : 0;
    }
    period = s->pwm_regs[(0x104 + n * 0x20) / 4];
    whole = (period >> 16) + 1;
    active = MIN(period & 0xffff, whole);
    high = s->pwm_regs[(0x100 + n * 0x20) / 4] & BIT(8);
    /* the share of the period at the lit level, in 256ths */
    return (int)(((high != s->backlight_low) ? active : whole - active) * 256 / whole);
}

static uint64_t t113_pwm_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;

    return s->pwm_regs[addr / 4];
}

static void t113_pwm_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;

    if (getenv("SCRIBBLER_PWM_DEBUG")) {
        fprintf(stderr, "pwm: %03x = %08x\n", (unsigned)addr, (unsigned)value);
    }
    s->pwm_regs[addr / 4] = value;
    t113_buzzer_update(s);
}

static const MemoryRegionOps t113_pwm_ops = {
    .read = t113_pwm_read,
    .write = t113_pwm_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

/*
 * The thermal sensor (THS, 0x02009400; T113-S3 User Manual V1.5, 3.10): one sensor in the CPU,
 * which measures once every THERMAL_PER (THS_PER bits 31:12: 4096 * (n + 1) clocks of 24 MHz)
 * while THS_EN is on, and puts what it measured in THS_DATA (bits 11:0).  The manual's
 * formula, T = (data - 2800) / -14.85 degrees, read backwards, gives the data for the
 * temperature; THS_CDATA, the calibration the system copies from the fuses, moves it by its
 * distance from 0x800 (how mainline's sun50i_h6_ths_calibrate() works it out).  Each new
 * value sets THS_DATA_INTS; the alarm (THS_ALARM_CTRL: hot, and the hysteresis it ends below)
 * and the shutdown threshold (THS_SHUTDOWN_CTRL) are compared as the chip does, a higher
 * temperature being a smaller number.  Each status bit is an interrupt (90) where its
 * enable says so.
 * The temperature follows the processor's load: each measurement looks at which of the two
 * cores are running rather than halted in WFI, and the chip warms towards 42 degrees idle,
 * plus 10 for each busy core, with a time constant of 30 s: 42 to 62 degrees, about what a
 * T113 in a printer shows, and below the 70 at which Creality's device trees start to slow the
 * processor (critical: 115).  The load is the emulated cores' own, not this computer's; an
 * emulated core is busier than a real one, so the reading is on the warm side.
 */
#define T113_THS        0x02009400u
#define T113_IRQ_THS    58
#define THS_CTRL        (0x00 / 4)
#define THS_EN          (0x04 / 4)
#define THS_PER         (0x08 / 4)
#define THS_DATA_INTC   (0x10 / 4)
#define THS_SHUT_INTC   (0x14 / 4)
#define THS_ALARM_INTC  (0x18 / 4)
#define THS_DATA_INTS   (0x20 / 4)
#define THS_SHUT_INTS   (0x24 / 4)
#define THS_ALARMO_INTS (0x28 / 4)
#define THS_ALARM_INTS  (0x2c / 4)
#define THS_FILTER      (0x30 / 4)
#define THS_ALARM_CTRL  (0x40 / 4)
#define THS_SHUT_CTRL   (0x80 / 4)
#define THS_CDATA       (0xa0 / 4)
#define THS_DATA        (0xc0 / 4)
#define THS_IDLE_C      42.0
#define THS_CORE_C      10.0
#define THS_TAU_S       30.0

static void t113_ths_irq(T113State *s)
{
    uint32_t *r = s->ths_regs;

    qemu_set_irq(s->ths_irq, ((r[THS_DATA_INTC] & r[THS_DATA_INTS]) | (r[THS_SHUT_INTC] & r[THS_SHUT_INTS]) |
                              (r[THS_ALARM_INTC] & (r[THS_ALARM_INTS] | r[THS_ALARMO_INTS]))) & 1);
}

static int64_t t113_ths_period_ns(T113State *s)
{
    return MAX((int64_t)4096 * ((s->ths_regs[THS_PER] >> 12) + 1) * 1000 / 24, 1000000);
}

static void t113_ths_tick(void *opaque)
{
    T113State *s = opaque;
    uint32_t *r = s->ths_regs;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    double target = THS_IDLE_C, dt = (now - s->ths_at) / 1e9;
    int data, hot, hyst;
    CPUState *cpu;

    CPU_FOREACH(cpu) {
        if (!cpu->halted) {
            target += THS_CORE_C;
        }
    }
    s->ths_temp += (target - s->ths_temp) * (1 - exp(-MAX(dt, 0) / THS_TAU_S));
    s->ths_at = now;

    data = (int)lround(2800 - 14.85 * s->ths_temp) + 0x800 - (int)(r[THS_CDATA] & 0xfff);
    r[THS_DATA] = MIN(MAX(data, 1), 0xfff);
    r[THS_DATA_INTS] = 1;
    hot = r[THS_ALARM_CTRL] >> 16 & 0xfff;
    hyst = r[THS_ALARM_CTRL] & 0xfff;
    if ((int)r[THS_DATA] <= hot) {
        r[THS_ALARM_INTS] = 1;
    } else if (r[THS_ALARM_INTS] && (int)r[THS_DATA] > hyst) {
        r[THS_ALARMO_INTS] = 1;
    }
    if ((int)r[THS_DATA] <= (int)(r[THS_SHUT_CTRL] & 0xfff)) {
        r[THS_SHUT_INTS] = 1;
    }
    t113_ths_irq(s);
    timer_mod(s->ths_timer, now + t113_ths_period_ns(s));
}

static void t113_ths_reset(T113State *s)
{
    memset(s->ths_regs, 0, sizeof(s->ths_regs));
    s->ths_regs[THS_CTRL] = 0x01df002f;
    s->ths_regs[THS_PER] = 0x0003a000;
    s->ths_regs[THS_FILTER] = 0x1;
    s->ths_regs[THS_ALARM_CTRL] = 0x05a00684;
    s->ths_regs[THS_SHUT_CTRL] = 0x4e9;
    s->ths_regs[THS_CDATA] = 0x800;
    timer_del(s->ths_timer);
    t113_ths_irq(s);
}

static uint64_t t113_ths_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;

    return s->ths_regs[addr / 4];
}

static void t113_ths_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;
    unsigned n = addr / 4;

    switch (n) {
    case THS_DATA_INTS:
    case THS_SHUT_INTS:
    case THS_ALARMO_INTS:
    case THS_ALARM_INTS:
        s->ths_regs[n] &= ~(uint32_t)value;        /* a 1 clears */
        break;
    case THS_DATA:
        break;
    case THS_EN:
        if ((value & 1) && !(s->ths_regs[THS_EN] & 1)) {
            /* the first measurement comes one period on, from where the chip's temperature was */
            s->ths_at = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
            timer_mod(s->ths_timer, s->ths_at + t113_ths_period_ns(s));
        } else if (!(value & 1)) {
            timer_del(s->ths_timer);
        }
        s->ths_regs[n] = value & 1;
        break;
    default:
        s->ths_regs[n] = value;
        break;
    }
    t113_ths_irq(s);
}

static const MemoryRegionOps t113_ths_ops = {
    .read = t113_ths_read,
    .write = t113_ths_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

static uint64_t t113_pio_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;

    if (addr < PIO_PORTS * 0x30 && addr % 0x30 == 0x10) {
        return t113_pio_levels(s, addr / 0x30);
    }
    return s->pio_regs[addr / 4];
}

/* The level a pin drives now (port's data register), and whether it is an output at all */
static bool t113_pin_output(T113State *s, uint32_t pin, bool *high)
{
    uint32_t port = pin / 32, n = pin % 32;
    uint32_t cfg = s->pio_regs[(port * 0x30 + (n / 8) * 4) / 4] >> ((n % 8) * 4) & 0xf;

    *high = s->pio_regs[(port * 0x30 + 0x10) / 4] >> n & 1;
    return cfg == 1;
}

/* A switched USB device's power follows its pin: plugged in, or pulled out (its "control") */
static void t113_usb_power(T113State *s)
{
    int i;

    for (i = 0; i < s->n_usb_power; i++) {
        bool high, out = t113_pin_output(s, s->usb_power[i].pin, &high);
        bool on = out ? high == s->usb_power[i].on_high : !s->usb_power[i].driven;
        g_autofree char *path = g_strdup_printf("/machine/peripheral/%s", s->usb_power[i].dev);
        int sense = s->usb_power[i].sense;
        Object *dev;

        if (sense >= 0 && !!(s->pin_level[sense / 32] & BIT(sense % 32)) != on) {
            qemu_set_irq(s->pin_in[sense], on);     /* (an edge there is an interrupt where the pin asks for one) */
        }
        if (on == s->usb_power[i].on) {
            continue;
        }
        s->usb_power[i].on = on;
        dev = object_resolve_path(path, NULL);
        if (dev && object_property_find(dev, "control")) {
            object_property_set_str(dev, "control", on ? "usb=on" : "usb=off", NULL);
        }
    }
}

static void t113_pio_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;

    if (addr >= 0x200 && addr < 0x200 + PIO_PORTS * 0x20) {
        int port = (addr - 0x200) / 0x20;

        if ((addr - 0x200) % 0x20 == 0x14) {        /* writing 1 says "seen" */
            s->pio_regs[addr / 4] &= ~value;
        } else {
            s->pio_regs[addr / 4] = value;
        }
        t113_pio_irqs(s, port);
        return;
    }
    s->pio_regs[addr / 4] = value;
    if (addr / 0x30 == BUZZER_PIN / 32) {
        t113_buzzer_update(s);
    }
    if (s->n_usb_power) {
        t113_usb_power(s);
    }
}

static const MemoryRegionOps t113_pio_ops = {
    .read = t113_pio_read,
    .write = t113_pio_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

/*
 * The touch chip: a Goodix GT9xx at address 0x14 of an I2C bus, its interrupt line on a pin -
 * bus 3 and PE15 on the Hi and the K2, bus 2 and PD15 on the K3 (the machine's touch-twi and
 * touch-pin; the device tree's ctp node; its "480 x 800" there is not what the chip is set to).  It is
 * the chip of the K1's screen and works as written down there (hw/mips/x2000_touch.c):
 * registers with 16-bit addresses, 0x8047.. the configuration, 0x8140 the name, 0x814e the
 * status (bit 7 "there is data", low bits the number of fingers), from 0x814f eight bytes a
 * finger.  The driver reads the status when the line pulses and writes 0 to it; while a
 * finger is down the chip reports about a hundred times a second, and once more when it lifts.
 */
void t113_wifi_init(BusState *sdbus, qemu_irq sdio_irq);
void rtl8189fs_init(BusState *sdbus, qemu_irq sdio_irq, const char *nic_alias);
Chardev *t113_rs485_new(const char *boards_file, bool hi_boards, const char *store);
void t113_rs485_cfs(Chardev *chr, const char *boxes_file, const char *link_file, const char *store_file);
void t113_rs485_can(Chardev *chr, T113Can *can);
void t113_rs485_far(Chardev *chr, Chardev *unit);

#define TYPE_T113_GT9XX "t113-gt9xx"
OBJECT_DECLARE_SIMPLE_TYPE(T113TouchState, T113_GT9XX)

#define GT9XX_PIN       (s->m->touch_pin)
#define GT9XX_BASE      0x8040
/* the chip reports in the panel's own dots: Creality's screen program takes its numbers as
   places on the picture, unscaled */
#define GT9XX_W         ((int)s->m->screen_w)
#define GT9XX_H         ((int)s->m->screen_h)

struct T113TouchState {
    I2CSlave parent_obj;
    T113State *m;
    uint16_t reg;
    unsigned byte;
    uint8_t mem[0x200];             /* registers 0x8040.. */
    int ax, ay;                     /* the pointer in the window, 0..INPUT_EVENT_ABS_MAX */
    bool down, was_down;
    unsigned posted, taken;         /* reports put into the status / read by the driver */
    QEMUTimer *report, *pulse;
};

static uint8_t *gt9xx_at(T113TouchState *s, uint16_t reg)
{
    static uint8_t nothing;

    nothing = 0;
    return reg >= GT9XX_BASE && reg < GT9XX_BASE + sizeof(s->mem) ? &s->mem[reg - GT9XX_BASE] : &nothing;
}

static void gt9xx_pulse_end(void *opaque)
{
    T113TouchState *s = opaque;

    qemu_set_irq(s->m->pin_in[GT9XX_PIN], 0);
}

static void gt9xx_pulse(T113TouchState *s)
{
    /* both edges, whichever the driver was told to take */
    qemu_set_irq(s->m->pin_in[GT9XX_PIN], 1);
    timer_mod(s->pulse, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + SCALE_MS);
}

static void gt9xx_report(void *opaque)
{
    T113TouchState *s = opaque;
    double wx = s->ax / (INPUT_EVENT_ABS_MAX + 1.0), wy = s->ay / (INPUT_EVENT_ABS_MAX + 1.0);
    unsigned turn = s->m->rotate / 90;
    /* from the place in the window, turned as it is, to the place on the panel */
    /* in the numbers the chip was set to (0x8048: the largest x, then y), as the chip does */
    int w = lduw_le_p(gt9xx_at(s, 0x8048)) ?: GT9XX_W, h = lduw_le_p(gt9xx_at(s, 0x804a)) ?: GT9XX_H;
    int px = w * (turn == 0 ? wx : turn == 1 ? wy : turn == 2 ? 1 - wx : 1 - wy);
    int py = h * (turn == 0 ? wy : turn == 1 ? 1 - wx : turn == 2 ? 1 - wy : wx);
    uint8_t *p = gt9xx_at(s, 0x814f);

    if (!s->down && !s->was_down) {
        return;
    }
    p[0] = 0;
    stw_le_p(p + 1, CLAMP(px, 0, w - 1));
    stw_le_p(p + 3, CLAMP(py, 0, h - 1));
    stw_le_p(p + 5, 0x20);
    *gt9xx_at(s, 0x814e) = 0x80 | (s->down ? 1 : 0);
    s->posted++;
    s->was_down = s->down;
    gt9xx_pulse(s);
    if (s->down) {
        timer_mod(s->report, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 10 * SCALE_MS);
    }
}

static int gt9xx_event(I2CSlave *i2c, enum i2c_event event)
{
    if (event == I2C_START_SEND) {
        T113_GT9XX(i2c)->byte = 0;
    }
    return 0;
}

static int gt9xx_send(I2CSlave *i2c, uint8_t data)
{
    T113TouchState *s = T113_GT9XX(i2c);

    if (s->byte == 0) {
        s->reg = data << 8;
    } else if (s->byte == 1) {
        s->reg |= data;
    } else if (s->reg == 0x814e && !data && s->taken != s->posted) {
        /* a newer report came between the driver's reading and this clearing: it must stay */
        s->reg++;
        gt9xx_pulse(s);
    } else {
        *gt9xx_at(s, s->reg++) = data;
    }
    s->byte++;
    return 0;
}

static uint8_t gt9xx_recv(I2CSlave *i2c)
{
    T113TouchState *s = T113_GT9XX(i2c);

    if (s->reg == 0x814e) {
        s->taken = s->posted;
    }
    /*
     * 0x41e4 reads 0 here, not the 0xbe the driver takes for "the chip's own program runs":
     * it says "Firmware error, no config sent!" and leaves the chip as it is.  With 0xbe it
     * sends its own configuration, 480 x 800, and every touch lands in the wrong place of
     * Creality's 240 x 320 picture (tried) - so the printer's chip very likely answers as
     * this one does.  To be looked at on a real printer: dmesg | grep -i -e gt9 -e firmware
     */
    return *gt9xx_at(s, s->reg++);
}

static void gt9xx_input_event(DeviceState *dev, QemuConsole *src, QemuInputEvent *evt)
{
    T113TouchState *s = T113_GT9XX(dev);

    if (evt->type == INPUT_EVENT_KIND_ABS) {
        if (evt->abs.axis == INPUT_AXIS_X) {
            s->ax = evt->abs.value;
        } else if (evt->abs.axis == INPUT_AXIS_Y) {
            s->ay = evt->abs.value;
        }
    } else if (evt->type == INPUT_EVENT_KIND_BTN && evt->btn.button == INPUT_BUTTON_LEFT) {
        s->down = evt->btn.down;
    }
}

static void gt9xx_input_sync(DeviceState *dev)
{
    T113TouchState *s = T113_GT9XX(dev);

    if (s->down != s->was_down && !timer_pending(s->report)) {
        timer_mod(s->report, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
}

static const QemuInputHandler gt9xx_input = {
    .name = "Creality Hi touch panel",
    .mask = INPUT_EVENT_MASK_BTN | INPUT_EVENT_MASK_ABS,
    .event = gt9xx_input_event,
    .sync = gt9xx_input_sync,
};

static void gt9xx_class_init(ObjectClass *klass, const void *data)
{
    I2CSlaveClass *k = I2C_SLAVE_CLASS(klass);

    k->event = gt9xx_event;
    k->send = gt9xx_send;
    k->recv = gt9xx_recv;
}

static void t113_touch_init(T113State *m, I2CBus *bus)
{
    T113TouchState *s = T113_GT9XX(i2c_slave_create_simple(bus, TYPE_T113_GT9XX, 0x14));
    uint8_t *cfg = gt9xx_at(s, 0x8047), sum = 0;
    int i;

    s->m = m;
    s->report = timer_new_ns(QEMU_CLOCK_VIRTUAL, gt9xx_report, s);
    s->pulse = timer_new_ns(QEMU_CLOCK_VIRTUAL, gt9xx_pulse_end, s);
    cfg[0] = 0x41;                              /* configuration version */
    stw_le_p(cfg + 1, GT9XX_W);
    stw_le_p(cfg + 3, GT9XX_H);
    cfg[5] = 2;                                 /* fingers */
    cfg[6] = 0x34;                              /* data on the rising edge */
    for (i = 0; i < 0x80ff - 0x8047; i++) {
        sum += cfg[i];
    }
    cfg[0x80ff - 0x8047] = -sum;
    cfg[0x8100 - 0x8047] = 1;
    memcpy(gt9xx_at(s, 0x8140), "911", 4);
    stw_le_p(gt9xx_at(s, 0x8144), 0x1060);      /* firmware version */
    stw_le_p(gt9xx_at(s, 0x8146), GT9XX_W);
    stw_le_p(gt9xx_at(s, 0x8148), GT9XX_H);
    qemu_input_handler_activate(qemu_input_handler_register(DEVICE(s), &gt9xx_input));
}

/*
 * The IOMMU.  Devices that read memory by themselves (the display engine among them) are
 * given addresses of their own by the kernel, which this unit turns into the memory's: a
 * table of 4096 entries, one for each MiB (there when its two low bits are 01), each leading
 * to a table of 256 for its pages (there when bit 1 is set).  The kernel hands out these
 * addresses from 0 up.  The registers keep what is written; the
 * three "do it now" ones are done at once.
 */
#define IOMMU_ENABLE    0x20
#define IOMMU_TTB       0x50            /* where the first table is */

static uint64_t t113_iommu_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;

    return s->iommu_regs[addr / 4];
}

static void t113_iommu_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;

    if (addr == 0x80 || addr == 0x98 || addr == 0xa8) {     /* flush, forget an address: done */
        value = 0;
    }
    s->iommu_regs[addr / 4] = value;
}

static const MemoryRegionOps t113_iommu_ops = {
    .read = t113_iommu_read,
    .write = t113_iommu_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

/* a device's address to the memory's; 0 where the tables have nothing */
static uint32_t t113_iommu_translate(T113State *s, uint32_t addr)
{
    uint32_t entry;

    if (!(s->iommu_regs[IOMMU_ENABLE / 4] & 1)) {
        return addr;
    }
    entry = ldl_le_phys(&address_space_memory, (s->iommu_regs[IOMMU_TTB / 4] & ~0x3fffu) + (addr >> 20) * 4);
    if ((entry & 3) != 1) {
        return 0;
    }
    entry = ldl_le_phys(&address_space_memory, (entry & ~0x3ffu) + ((addr >> 12) & 0xff) * 4);
    if (!(entry & 2)) {                 /* a page's entry is there by bit 1 */
        return 0;
    }
    return (entry & ~0xfffu) | (addr & 0xfff);
}

static uint32_t t113_g2d_translate(void *opaque, uint32_t addr)
{
    return t113_iommu_translate(opaque, addr);
}

/* one line of a layer's memory, which may lie across two pages; false if it is not there */
static bool t113_line(T113State *s, uint32_t addr, uint8_t *to, int bytes)
{
    while (bytes > 0) {
        int n = MIN(bytes, 0x1000 - (addr & 0xfff));
        uint32_t at = t113_iommu_translate(s, addr);

        if (!at || address_space_read(&address_space_memory, at, MEMTXATTRS_UNSPECIFIED, to, n) != MEMTX_OK) {
            return false;
        }
        addr += n; to += n; bytes -= n;
    }
    return true;
}

/*
 * The video engine, as far as Creality's start-up pictures need it: decoding a JPEG.
 * (/sbin/boot-play, through Allwinner's libraries; what they ask of the hardware, access by
 * access, is in ~/scribbler-work/src/hi-ve-jpeg.md.  Without it the program asked ninety times
 * for the engine's version and then showed an undecoded - green - picture.)
 *
 * The program reads the file's headers itself and gives the engine:
 *   0x180       the two quantisation tables, an entry a write: bit 14 brightness's, bits 8-13
 *               which entry (in the file's order), bits 0-7 the value
 *   0x1e0, 1e4  the Huffman tables: where to write, then 512 words - four tables (DC and AC
 *               for brightness, DC and AC for colour), for each 16 first codes (0xffff: no
 *               code of that length) and 16 first places in its list of values; the lists
 *               from byte 0x400, 0x100 apart
 *   0x1b8       the picture's size in units, less one: down << 16 | across
 *   0x11b       (a byte) bits 3-5: how colour is sampled (0: half both ways)
 *   0x1c0       the restart interval
 *   0x128..130  where the compressed data is, from which bit, how many bits
 *   0x1cc, 1d0  where brightness goes and where colour: two planes one after the other
 *               (0xc4 bytes apart), rows 0xc8's low and high halves apart
 *   0x118       (a byte) 0x0e: decode
 * and then waits for the interrupt (0x11c bit 0: done; cleared by writing it; 0x114 bits 2-6
 * enable it, and the kernel's handler clears those).  All addresses are the IOMMU's.
 * The engine's version, 0xe0 and 0xe4, is what the library's own list has for this chip.
 */
#define VE_ENGINE       0x000
#define VE_STATUS_TOP   0x004
#define VE_VERSION      0x0e0
#define VE_CTRL         0x114
#define VE_TRIGGER      0x118
#define VE_STATUS       0x11c

static void t113_ve_irq(T113State *s)
{
    qemu_set_irq(s->ve_irq, (s->ve_regs[VE_CTRL / 4] & 0x7c) && (s->ve_regs[VE_STATUS / 4] & 0xf));
}

static void t113_ve_store(T113State *s, uint32_t addr, const uint8_t *from, int bytes)
{
    while (bytes > 0) {
        int n = MIN(bytes, 0x1000 - (addr & 0xfff));
        uint32_t at = t113_iommu_translate(s, addr);

        if (at) {
            address_space_write(&address_space_memory, at, MEMTXATTRS_UNSPECIFIED, from, n);
        }
        addr += n; from += n; bytes -= n;
    }
}

static void t113_ve_huffman(T113State *s, int slot, ScribblerJpegHuff *h)
{
    const uint8_t *ram = (const uint8_t *)s->ve_ram;    /* little-endian words, as the guest wrote them */
    const uint8_t *t = ram + slot * 0x40;
    uint8_t counts[16];
    int len;

    for (len = 0; len < 16; len++) {
        int code = t[2 * len] | t[2 * len + 1] << 8, at = t[0x20 + len];
        int next = len < 15 ? t[0x20 + len + 1] : 256;

        counts[len] = code == 0xffff ? 0 : MIN(MAX(next - at, 0), 255);
    }
    scribbler_jpeg_huffman(h, counts, ram + 0x400 + slot * 0x100);
}

static void t113_ve_decode(T113State *s)
{
    static const uint8_t factors[6][2] = { { 2, 2 }, { 4, 1 }, { 2, 1 }, { 1, 1 }, { 1, 2 }, { 1, 1 } };
    const uint32_t *r = s->ve_regs;
    int format = r[VE_TRIGGER / 4] >> 27 & 7, i, y;
    uint32_t from = (r[0x128 / 4] & 0x0ffffff0) | (r[0x128 / 4] & 0xf) << 28;
    uint32_t bytes = (r[0x130 / 4] + 7) / 8, stride = r[0xc8 / 4] & 0xffff, cstride = r[0xc8 / 4] >> 16;
    ScribblerJpeg j = { .restart = r[0x1c0 / 4] & 0xffff };
    g_autofree uint8_t *data = NULL;

    if (format > 5 || format == 1 || bytes > 16 * MiB) {
        return;                                 /* a sampling this does not decode: no picture, no "done" */
    }
    j.ncomp = format == 5 ? 1 : 3;
    j.width = ((r[0x1b8 / 4] & 0xffff) + 1) * 8 * factors[format][0];
    j.height = ((r[0x1b8 / 4] >> 16) + 1) * 8 * factors[format][1];
    for (i = 0; i < j.ncomp; i++) {
        j.comp[i].h = i ? 1 : factors[format][0];
        j.comp[i].v = i ? 1 : factors[format][1];
        j.comp[i].qt = j.comp[i].dc = j.comp[i].ac = i ? 1 : 0;
    }
    for (i = 0; i < 64; i++) {
        j.qt[0][i] = s->ve_quant[1][i];
        j.qt[1][i] = s->ve_quant[0][i];
    }
    t113_ve_huffman(s, 0, &j.dc[0]);
    t113_ve_huffman(s, 1, &j.ac[0]);
    t113_ve_huffman(s, 2, &j.dc[1]);
    t113_ve_huffman(s, 3, &j.ac[1]);
    data = g_malloc0(bytes + 1);
    if (!t113_line(s, from + r[0x12c / 4] / 8, data, bytes) || scribbler_jpeg_scan(&j, data, bytes) < 0) {
        scribbler_jpeg_free(&j);
        return;
    }
    for (y = 0; y < j.comp[0].rows; y++) {
        t113_ve_store(s, r[0x1cc / 4] + y * (stride ? stride : j.comp[0].stride),
                      j.comp[0].plane + y * j.comp[0].stride, j.comp[0].stride);
    }
    for (i = 1; i < j.ncomp; i++) {
        /* the plane at the address is the red-difference one (Cr, "V"), then the blue: what the library asks for as YV12 */
        const ScribblerJpegComp *c = &j.comp[3 - i];

        for (y = 0; y < c->rows; y++) {
            t113_ve_store(s, r[0x1d0 / 4] + (i - 1) * r[0xc4 / 4] + y * (cstride ? cstride : c->stride),
                          c->plane + y * c->stride, c->stride);
        }
    }
    scribbler_jpeg_free(&j);
    s->ve_regs[VE_STATUS / 4] |= 1;
}

static uint64_t t113_ve_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;
    uint32_t v = s->ve_regs[addr / 4];

    switch (addr & ~3) {
    case VE_STATUS_TOP:
        v |= 0x200;                             /* idle */
        break;
    case VE_VERSION:
        v = 0x00013010;
        break;
    case VE_VERSION + 4:
        v = 0x00010210;
        break;
    case 0x0f0:
        v = 0;
        break;
    }
    return extract64(v, (addr & 3) * 8, size * 8);
}

static void t113_ve_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;
    uint32_t *reg = &s->ve_regs[addr / 4], v = deposit64(*reg, (addr & 3) * 8, size * 8, value);

    switch (addr & ~3) {
    case VE_STATUS:
        *reg &= ~(v & 0xf);                     /* written to clear */
        t113_ve_irq(s);
        return;
    case 0x180:
        s->ve_quant[v >> 14 & 1][v >> 8 & 63] = v;
        break;
    case 0x1e0:
        s->ve_ram_at = v;
        break;
    case 0x1e4:
        s->ve_ram[s->ve_ram_at++ % 512] = cpu_to_le32(v);
        break;
    }
    *reg = v;
    if (addr == VE_TRIGGER && (value & 0xff) == 0x0e && !(s->ve_regs[VE_ENGINE / 4] & 0xf)) {
        t113_ve_decode(s);
    }
    t113_ve_irq(s);
}

static const MemoryRegionOps t113_ve_ops = {
    .read = t113_ve_read,
    .write = t113_ve_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
};

static uint8_t clamp8(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

static bool t113_row_black(DisplaySurface *surface, int y, int width)
{
    const uint32_t *p = (const uint32_t *)((uint8_t *)surface_data(surface) + y * surface_stride(surface));
    int x;

    for (x = 0; x < width; x++) {
        if (p[x] & 0xffffff) {
            return false;
        }
    }
    return true;
}

static bool t113_screen_update(void *opaque)
{
    T113State *s = opaque;
    const uint32_t *vi = &s->de_regs[DE_VI / 4], *ui = &s->de_regs[DE_UI / 4];
    bool vi_on = vi[0] & 1, ui_on = ui[0] & 1;
    uint32_t size = ui_on ? ui[1] : vi[1];
    int w = (size & 0x1fff) + 1, h = ((size >> 16) & 0x1fff) + 1, x, y;
    int vfmt = (vi[0] >> 8) & 0x1f, ufmt = (ui[0] >> 8) & 0x1f, ualpha = (ui[0] >> 1) & 3;
    int ubytes = ufmt >= 10 ? 2 : ufmt >= 8 ? 3 : 4;
    DisplaySurface *surface = qemu_console_surface(s->con);
    g_autofree uint8_t *line = NULL, *ly = NULL, *lu = NULL, *lv = NULL;
    g_autofree uint32_t *pic = NULL;
    unsigned turn = s->rotate / 90 % 4;
    int sw, sh, first = -1, last = -1, light = t113_backlight(s);

    if ((!vi_on && !ui_on) || w > 2048 || h > 2048) {
        return true;    /* nothing shown yet: the picture stays as it was */
    }
    sw = turn & 1 ? h : w;
    sh = turn & 1 ? w : h;
    if (surface_width(surface) != sw || surface_height(surface) != sh) {
        qemu_console_resize(s->con, sw, sh);
        surface = qemu_console_surface(s->con);
        first = 0;
        last = sh - 1;
    }
    pic = g_new(uint32_t, w * h);
    line = g_malloc(w * 4);
    ly = g_malloc0(w);
    lu = g_malloc0(w);
    lv = g_malloc0(w);
    for (y = 0; y < h; y++) {
        uint32_t *to = pic + y * w;
        /* underneath: the video layer (three planes, colour at half the resolution), else black */
        bool video = vi_on && vfmt >= 8 && vfmt <= 10 && ((vi[1] & 0x1fff) + 1 == w) &&
                     t113_line(s, vi[6] + y * vi[3], ly, w);
        bool top = ui_on && t113_line(s, ui[4] + y * ui[3], line, w * ubytes);

        if (video) {
            if (vfmt == 10) {
                video = t113_line(s, vi[7] + (y / 2) * vi[4], lu, w / 2) && t113_line(s, vi[8] + (y / 2) * vi[5], lv, w / 2);
            } else {
                video = t113_line(s, vi[7] + (y / 2) * vi[4], lu, w);     /* the two colours in turn */
            }
        }
        for (x = 0; x < w; x++) {
            int r = 0, g = 0, b = 0;

            if (video) {
                int c = ly[x] - 16, d, e;

                if (vfmt == 10) {
                    d = lu[x / 2] - 128; e = lv[x / 2] - 128;
                } else {
                    d = lu[(x & ~1) + (vfmt == 9)] - 128; e = lu[(x & ~1) + (vfmt != 9)] - 128;
                }
                r = clamp8((298 * c + 409 * e + 128) >> 8);
                g = clamp8((298 * c - 100 * d - 208 * e + 128) >> 8);
                b = clamp8((298 * c + 516 * d + 128) >> 8);
            }
            if (top) {
                const uint8_t *p = line + x * ubytes;
                int tr, tg, tb, a = 255;

                if (ubytes == 2) {              /* 10: RGB565, the others of this size alike enough */
                    uint16_t v = lduw_le_p(p);

                    tr = (v >> 11) << 3; tg = ((v >> 5) & 0x3f) << 2; tb = (v & 0x1f) << 3;
                } else if (ufmt == 1 || ufmt == 5 || ufmt == 9) {       /* ABGR, XBGR, BGR: red first */
                    tr = p[0]; tg = p[1]; tb = p[2]; a = ufmt == 1 ? p[3] : 255;
                } else if (ufmt == 2 || ufmt == 6) {                    /* RGBA, RGBX */
                    tr = p[3]; tg = p[2]; tb = p[1]; a = ufmt == 2 ? p[0] : 255;
                } else if (ufmt == 3 || ufmt == 7) {                    /* BGRA, BGRX */
                    tr = p[1]; tg = p[2]; tb = p[3]; a = ufmt == 3 ? p[0] : 255;
                } else {                                                /* ARGB, XRGB, RGB: blue first */
                    tr = p[2]; tg = p[1]; tb = p[0]; a = ufmt == 0 ? p[3] : 255;
                }
                if (ualpha == 1) {              /* one transparency for the whole layer */
                    a = ui[0] >> 24;
                }
                r = (tr * a + r * (255 - a)) / 255;
                g = (tg * a + g * (255 - a)) / 255;
                b = (tb * a + b * (255 - a)) / 255;
            }
            if (light < 256) {
                r = r * light >> 8;
                g = g * light >> 8;
                b = b * light >> 8;
            }
            to[x] = rgb_to_pixel32(r, g, b);
        }
    }
    /* to the window, turned as the machine's "rotate" says */
    for (y = 0; y < sh; y++) {
        uint32_t *to = (uint32_t *)((uint8_t *)surface_data(surface) + y * surface_stride(surface));

        for (x = 0; x < sw; x++) {
            int px = turn == 0 ? x : turn == 1 ? y : turn == 2 ? w - 1 - x : w - 1 - y;
            int py = turn == 0 ? y : turn == 1 ? h - 1 - x : turn == 2 ? h - 1 - y : x;

            if (to[x] != pic[py * w + px]) {
                to[x] = pic[py * w + px];
                first = first < 0 ? y : first;
                last = MAX(last, y);
            }
        }
    }
    /*
     * Only the rows that changed, and nothing when nothing did: the window's side draws
     * (and scales) what it is told of under the lock that the processors need for every
     * interrupt and clock read - a whole picture thirty times a second took half of the
     * emulator's time and slowed the printer's kernel to a half.
     */
    if (first >= 0) {
        /*
         * A desktop that scales windows by a fraction leaves a faint line at the edge of a
         * part redrawn alone (seen: through the row of buttons, where the graph over them
         * had changed).  In black nothing can show: the part told of is widened to end in
         * black rows, or at the picture's edges.
         */
        while (first > 0 && !(t113_row_black(surface, first, sw) && t113_row_black(surface, first - 1, sw))) {
            first--;
        }
        while (last < sh - 1 && !(t113_row_black(surface, last, sw) && t113_row_black(surface, last + 1, sw))) {
            last++;
        }
        qemu_console_update(s->con, 0, first, sw, last - first + 1);
    }
    return true;
}

static const GraphicHwOps t113_screen_ops = {
    .gfx_update = t113_screen_update,
};

/*
 * The clock controller: what is written is read back.  A phase-locked loop that is switched
 * on (bit 31) says at once that it has locked (bit 28), which the loaders wait for.  So does
 * one whose lock detection is on (bit 29) while it is off: the kernel sets the video decoder's
 * loop to a new rate that way (boot-play: 0x58 <- 0x28001801) and warns after 70 ms without
 * the lock bit.  Whether the chip says "locked" then is a guess: to be looked at on a real
 * printer (dmesg | grep -c ccu_nkmp_set_rate).
 */
static uint64_t t113_ccu_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;
    uint32_t v = s->ccu_regs[addr / 4];

    if (addr < 0x100 && (v & (BIT(31) | BIT(29)))) {
        v |= BIT(28);
    }
    return v;
}

/*
 * The chip's own RISC-V core: Linux's remoteproc driver starts it by taking it out of reset
 * (the clock controller's 0xf20 bit 0, written under the key 0x16aa in the upper half) and stops
 * it by putting it back.  The core is an emulator of its own (hw/riscv/t113_c906.c); with
 * rv-control=CHARDEV that one is told 'R' (released) or 'H' (held) on each change, and the
 * state once more whenever the line is (re)connected.
 */
#define T113_CCU_RISCV_RST      0xf20

static void t113_rv_tell(T113State *s)
{
    uint8_t c = s->rv_run ? 'R' : 'H';

    if (qemu_chr_fe_backend_connected(&s->rv_control)) {
        qemu_chr_fe_write_all(&s->rv_control, &c, 1);
    }
}

static void t113_rv_set(T113State *s, bool run)
{
    if (run != s->rv_run) {
        s->rv_run = run;
        if (s->rv_control_id) {
            fprintf(stderr, "t113: the RISC-V core %s at %.3f s\n", run ? "released" : "held in reset",
                    qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 1e9);
        }
        t113_rv_tell(s);
    }
}

static void t113_rv_event(void *opaque, QEMUChrEvent event)
{
    if (event == CHR_EVENT_OPENED) {
        t113_rv_tell(opaque);
    }
}

static void t113_ccu_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;

    if (addr == T113_CCU_RISCV_RST) {
        if ((value >> 16) != 0x16aa) {
            if (s->rv_control_id) {
                fprintf(stderr, "t113: 0x%08" PRIx64 " written to the RISC-V core's reset without the key: not taken\n", value);
            }
            return;     /* without the key the register keeps its value */
        }
        t113_rv_set(s, value & 1);
    }
    s->ccu_regs[addr / 4] = value;
}

/*
 * The real-time clock (and the registers kept through a reset, and its clock gates): what is
 * written is read back - the driver tries that before anything else and gives the clock up
 * otherwise - and the two registers of the time count on: days (0x10) and hours, minutes,
 * seconds (0x14).  It starts at this computer's time.  The driver counts the days from 1 on
 * 2020-01-01 (its own value for an unset alarm says so).
 */
#define RTC_DAY_ONE     18261           /* 2019-12-31 in days from 1970 */
static int64_t t113_rtc_seconds(T113State *s)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / NANOSECONDS_PER_SECOND + s->rtc_offset;
}

static uint64_t t113_rtc_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;
    int64_t t = t113_rtc_seconds(s);

    switch (addr) {
    case 0x00:
        return s->rtc_regs[0] & ~(BIT(7) | BIT(8));     /* a time just written has been taken */
    case 0x04:
        return s->rtc_regs[1] | 1;      /* it counts by the 32768 Hz crystal, not the chip's own oscillator */
    case 0x10:
        return MAX(t / 86400 - RTC_DAY_ONE, 1);
    case 0x14:
        return ((t % 86400 / 3600) << 16) | ((t % 3600 / 60) << 8) | (t % 60);
    default:
        return s->rtc_regs[addr / 4];
    }
}

static void t113_rtc_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;
    int64_t t = t113_rtc_seconds(s), want = t;

    s->rtc_regs[addr / 4] = value;
    if (addr == 0x10) {
        want = ((int64_t)(value & 0xffff) + RTC_DAY_ONE) * 86400 + t % 86400;
    } else if (addr == 0x14) {
        want = t / 86400 * 86400 + ((value >> 16) & 0x1f) * 3600 + ((value >> 8) & 0x3f) * 60 + (value & 0x3f);
    }
    s->rtc_offset += want - t;
}

static const MemoryRegionOps t113_rtc_ops = {
    .read = t113_rtc_read,
    .write = t113_rtc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

/*
 * The watchdog, at 0xa0 in the timer block (over QEMU's A10 timer model there, whose own
 * watchdog sits at other offsets).  As the chip's manual has it (T113-S3 User Manual 3.6.6):
 *   0x00 interrupt enable (bit 0), 0x04 interrupt pending (bit 0, written 1 to clear),
 *   0x08 soft reset: bit 0 resets the chip, taken only while the watchdog is off,
 *   0x10 control: bit 0 restarts the count, with the key 0xa57 in bits 1-12,
 *   0x14 configuration: bits 0-1 what an expiry does (1: resets the whole chip, 2: only an
 *        interrupt), bit 8 its clock (the time is the same on either),
 *   0x18 mode: bit 0 on, bits 4-7 the time, 0.5 s to 16 s,
 *   0x1c the reset pulse's length (kept).
 * The soft reset, configuration and mode registers take a write only with the key 0x16aa in
 * their upper half; other writes are dropped.  The key reads back as 0.
 * Creality's kernel arms it for 16 s at start (its procd feeds it every 5 s) and switches it
 * off as it shuts down; a watchdog left on and no longer fed resets the board after its time,
 * one set to "interrupt only" interrupts instead.
 */
#define WDT_KEY         0x16aau
#define WDT_CTRL_KEY    0xa57u

/* the times of WDOG_INTV_VALUE in ms (the reserved values 12-15 taken as the longest) */
static const uint32_t t113_wdt_ms[16] = {
    500, 1000, 2000, 3000, 4000, 5000, 6000, 8000, 10000, 12000, 14000, 16000, 16000, 16000, 16000, 16000,
};

static void t113_wdt_arm(T113State *s)
{
    uint32_t mode = s->wdt_regs[0x18 / 4];

    if (!(mode & 1)) {
        timer_del(s->wdt_timer);
        return;
    }
    timer_mod(s->wdt_timer, s->wdt_start + (int64_t)t113_wdt_ms[(mode >> 4) & 15] * SCALE_MS);
}

static void t113_wdt_update_irq(T113State *s)
{
    qemu_set_irq(s->wdt_irq, s->wdt_regs[0x00 / 4] & s->wdt_regs[0x04 / 4] & 1);
}

static void t113_wdt_expired(void *opaque)
{
    T113State *s = opaque;

    switch (s->wdt_regs[0x14 / 4] & 3) {
    case 1:
        qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
        return;
    case 2:
        s->wdt_regs[0x04 / 4] |= 1;
        t113_wdt_update_irq(s);
        break;
    }
    s->wdt_start = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    t113_wdt_arm(s);
}

static uint64_t t113_wdt_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;

    return addr == 0x10 ? 0 : s->wdt_regs[addr / 4];
}

static void t113_wdt_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;
    bool keyed = (value >> 16) == WDT_KEY;
    uint32_t was_on = s->wdt_regs[0x18 / 4] & 1;

    switch (addr) {
    case 0x00:
        s->wdt_regs[0] = value & 1;
        t113_wdt_update_irq(s);
        return;
    case 0x04:
        s->wdt_regs[1] &= ~(value & 1);
        t113_wdt_update_irq(s);
        return;
    case 0x08:
        if (keyed && (value & 1) && !was_on) {
            qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
        }
        return;
    case 0x10:
        if ((value & 1) && ((value >> 1) & 0xfff) == WDT_CTRL_KEY) {
            s->wdt_start = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
            t113_wdt_arm(s);
        }
        return;
    case 0x14:
        if (keyed) {
            s->wdt_regs[0x14 / 4] = value & 0x103;
        }
        return;
    case 0x18:
        if (keyed) {
            s->wdt_regs[0x18 / 4] = value & 0xf1;
            if (!was_on) {
                s->wdt_start = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
            }
            t113_wdt_arm(s);
        }
        return;
    case 0x1c:
        s->wdt_regs[7] = value & 0xfff;
        return;
    }
}

static const MemoryRegionOps t113_wdt_ops = {
    .read = t113_wdt_read,
    .write = t113_wdt_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

/*
 * The secure ("trusted") watchdog of the CPUS domain at 0x07020800, which the public manual
 * lists only by its interrupt.  The secure firmware (OP-TEE) restarts the board with it: PSCI's
 * SYSTEM_RESET - what every reboot of Creality's 5.4 kernel and of mainline Linux comes to on
 * these boards (mainline leaves the timer block's watchdog to the firmware) - writes 0x203 to
 * its control register (0x10), then 0x0d140001 to 0x14 (by its look a restart, with the key
 * 0x0d14), and waits for the reset.  So, inferred from that sequence alone: a keyed restart while
 * the control register has bit 0 (on) and bit 9 (by its place, reset the system) set resets the
 * chip.  Everything else is kept as written.
 */
static uint64_t t113_twd_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;

    return addr == 0x14 ? 0 : s->twd_regs[addr / 4];
}

static void t113_twd_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    T113State *s = opaque;

    if (addr == 0x14) {
        if ((value >> 16) == 0x0d14 && (value & 1) && (s->twd_regs[0x10 / 4] & 0x201) == 0x201) {
            qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
        }
        return;
    }
    s->twd_regs[addr / 4] = value;
}

static const MemoryRegionOps t113_twd_ops = {
    .read = t113_twd_read,
    .write = t113_twd_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

static void t113_wdt_reset(T113State *s)
{
    memset(s->wdt_regs, 0, sizeof(s->wdt_regs));
    s->wdt_regs[0x14 / 4] = 1;          /* an expiry resets the chip */
    s->wdt_regs[0x1c / 4] = 0x1f;
    timer_del(s->wdt_timer);
    t113_wdt_update_irq(s);
    memset(s->twd_regs, 0, sizeof(s->twd_regs));
}

static const MemoryRegionOps t113_ccu_ops = {
    .read = t113_ccu_read,
    .write = t113_ccu_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

/*
 * The chip's identity (SID): at 0x200 a copy of its fuses, whose first word says in its low
 * half which chip of the family this is.  Nothing of the Hi's, K2's or K3's firmware minds
 * what is there; the SPARKX i7's OP-TEE does - it hands the CAN controller to the kernel only
 * on a chip whose word is one of six (0x6000, 0x3400, 0x6800, 0x6100, 0x7200, 0x7300), and
 * 0x6800 is what the public boot code takes for a T113-S4.  Everything else here reads 0.
 */
static uint64_t t113_sid_read(void *opaque, hwaddr addr, unsigned size)
{
    T113State *s = opaque;

    return addr == 0x200 ? s->chip_id : 0;
}

static void t113_sid_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
}

static const MemoryRegionOps t113_sid_ops = {
    .read = t113_sid_read,
    .write = t113_sid_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

/*
 * The boot package: a table of named parts.  Each of U-Boot and OP-TEE begins with a jump,
 * its name, and further on the address it is to run at.
 */
static void t113_load_package(T113State *s, const char *name)
{
    g_autofree char *path = qemu_find_file(QEMU_FILE_TYPE_BIOS, name);
    g_autofree uint8_t *b = NULL;
    gsize len;
    uint32_t n, i;

    if (!g_file_get_contents(path ?: name, (char **)&b, &len, NULL) || len < 0x400 ||
        memcmp(b, "sunxi-package", 13) != 0) {
        error_report("%s is not an Allwinner boot package (the \"uboot\" of a firmware update)", name);
        exit(1);
    }
    n = ldl_le_p(b + 0x20);
    for (i = 0; i < n && 0x40 + (i + 1) * 0x170 <= len; i++) {
        const uint8_t *item = b + 0x40 + i * 0x170;
        uint32_t off = ldl_le_p(item + 64), size = ldl_le_p(item + 68), run;

        if ((uint64_t)off + size > len || size < 0x30) {
            continue;
        }
        if (!strcmp((const char *)item, "dtb")) {
            if (s->debug_uart) {
                /*
                 * For development: the printer's second UART, which nothing on it uses and
                 * its device tree leaves switched off, switched on - a line of our own into
                 * the running system (tools/hi-image.py --shell puts a shell on it).
                 */
                int node = fdt_path_offset(b + off, "/soc@3000000/uart@2500400");
                int plen = 0;

                if (node < 0 || !fdt_getprop(b + off, node, "status", &plen) || plen < 5 ||
                    fdt_setprop_inplace(b + off, node, "status", "okay\0\0\0\0\0\0\0\0\0\0\0", plen) < 0) {
                    error_report("debug-uart: no second UART in this device tree");
                    exit(1);
                }
                /* it takes no pins: those its node names belong to parts the printer does use */
                fdt_nop_property(b + off, node, "pinctrl-names");
                fdt_nop_property(b + off, node, "pinctrl-0");
                fdt_nop_property(b + off, node, "pinctrl-1");
            }
            rom_add_blob_fixed("t113.dtb", b + off, size, T113_DTB_ADDR);
            continue;
        }
        run = ldl_le_p(b + off + 0x2c);
        if (!strcmp((const char *)item, "u-boot")) {
            s->uboot_entry = run;
            if (size >= 0x600) {
                /* what boot0 writes into U-Boot's header about the start it made */
                uint8_t *head = b + off;

                /* started from the eMMC, or from the SPI-NAND chip (U-Boot takes 5 and 0 alike for NAND) */
                stl_le_p(head + 0xe4, s->storage_nand ? T113_STORAGE_SPI_NAND : T113_STORAGE_EMMC);
                head[0x4e8] = 1;                                /* a secure OS is there */
                stl_le_p(head + 0x4f8, s->parent_obj.ram_size / MiB);   /* memory found */
            }
        } else if (!strcmp((const char *)item, "optee")) {
            s->optee_entry = run;
            if (s->chip_id && size >= 0x100) {
                /*
                 * What boot0 leaves in OP-TEE's header on a chip that says what it is.  The
                 * SPARKX i7's OP-TEE stops ("hardware check error1", a panic in plat_init)
                 * unless it finds there: at 0xee the mark "AW", at 0xed 0x50 and how many
                 * bytes follow from 0xf0 (four at most), and among those - each XORed with
                 * 0xe9, the sixteen bytes of a key in its code XORed together - the two bytes
                 * of the chip's identity word, high byte first.  With an identity word of 0
                 * (no SID: the other printers) it asks for none of this.  All of it is read
                 * out of that OP-TEE's check (check_hardware_info), not out of a boot0.
                 */
                uint8_t *head = b + off;

                head[0xed] = 0x50 | 2;
                head[0xee] = 'A';
                head[0xef] = 'W';
                head[0xf0] = ((s->chip_id >> 8) & 0xff) ^ 0xe9;
                head[0xf1] = (s->chip_id & 0xff) ^ 0xe9;
            }
        } else {
            continue;
        }
        rom_add_blob_fixed((const char *)item, b + off, size, run);
    }
    if (!s->uboot_entry || !s->optee_entry) {
        error_report("%s: no U-Boot or no OP-TEE in the boot package", name);
        exit(1);
    }
}

/* what a saved state keeps of the parts made in this file, so that a started printer can be taken up again */
static const VMStateDescription vmstate_t113 = {
    .name = "creality-t113",
    .version_id = 2,
    .minimum_version_id = 2,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(ccu_regs, T113State, 0x1000 / 4),
        VMSTATE_UINT32_ARRAY(rtc_regs, T113State, 0x400 / 4),
        VMSTATE_INT64(rtc_offset, T113State),
        VMSTATE_UINT32_ARRAY(iommu_regs, T113State, 0x400 / 4),
        VMSTATE_UINT32_ARRAY(pio_regs, T113State, 0x400 / 4),
        VMSTATE_UINT32_ARRAY(cpucfg_regs, T113State, 0x100 / 4),
        VMSTATE_UINT32_ARRAY(r_cpucfg_regs, T113State, 0x400 / 4),
        VMSTATE_UINT32_ARRAY(pin_level, T113State, PIO_PORTS),
        VMSTATE_UINT32_ARRAY(tcon_regs, T113State, 0x12000 / 4),
        VMSTATE_UINT32_ARRAY(de_regs, T113State, T113_DE_SIZE / 4),
        VMSTATE_END_OF_LIST()
    },
};

static void t113_reset(void *opaque)
{
    T113State *s = opaque;
    int i;

    for (i = 0; i < T113_NCPU; i++) {
        cpu_reset(CPU(s->cpu[i]));
    }
    memset(s->ccu_regs, 0, sizeof(s->ccu_regs));
    t113_rv_set(s, false);
    memset(s->de_regs, 0, sizeof(s->de_regs));
    memset(s->ve_regs, 0, sizeof(s->ve_regs));
    memset(s->iommu_regs, 0, sizeof(s->iommu_regs));
    memset(s->pio_regs, 0, sizeof(s->pio_regs));
    memset(s->cpucfg_regs, 0, sizeof(s->cpucfg_regs));
    memset(s->r_cpucfg_regs, 0, sizeof(s->r_cpucfg_regs));
    memset(s->tcon_regs, 0, sizeof(s->tcon_regs));
    memset(s->dsi_regs, 0, sizeof(s->dsi_regs));
    t113_ths_reset(s);
    t113_dma_reset(s->dma);
    if (s->spi) {
        t113_spi_reset(s->spi);
    }
    t113_usb_power(s);
    if (s->ledc) {
        t113_ledc_reset(s->ledc);
    }
    if (s->can_dev) {
        t113_can_reset(s->can_dev);
    }
    if (s->g2d) {
        t113_g2d_reset(s->g2d);
    }
    /* what boot0 leaves switched on: the console's UART (OP-TEE finds its console by this) */
    s->ccu_regs[0x90c / 4] = BIT(16) | BIT(0);
    /*
     * ... and the loop the peripherals' clocks come from: 24 MHz x 100, a half of that (1200
     * MHz) and a quarter going out.  U-Boot works the display engine's clock out from this
     * register (a quarter of the 1200 MHz: 300 MHz) and from that when in a picture the DSI
     * panel's timing controller starts; with a zero here it took the clock for 6 MHz, and the
     * kernel, which knows the 300 MHz, then found every picture's start late and showed
     * none.  The value is the chip's own after reset with "on" added, from its manual: inferred,
     * not read from a printer.
     */
    s->ccu_regs[0x20 / 4] = 0xc8216300;
    /* the chip's own value: the bus clock beside the (absent) RISC-V core's divided by 2; as
       zero the kernel warns of a divider that cannot be */
    s->ccu_regs[0xd00 / 4] = 0x100;
    if (!s->rtc_set) {
        /* the RTC is on its own supply: a reset of the chip leaves its time and registers as they were */
        memset(s->rtc_regs, 0, sizeof(s->rtc_regs));
        s->rtc_offset = qemu_clock_get_ns(QEMU_CLOCK_HOST) / NANOSECONDS_PER_SECOND -
                        qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / NANOSECONDS_PER_SECOND;
        s->rtc_set = true;
    }
    t113_wdt_reset(s);
    if (s->optee_entry) {
        /* as boot0 hands over: OP-TEE in the secure world, U-Boot to follow, the device tree */
        CPUARMState *env = &s->cpu[0]->env;

        env->regs[0] = 0;
        env->regs[1] = 0;
        env->regs[2] = T113_DTB_ADDR;
        env->regs[14] = s->uboot_entry;
        env->regs[15] = s->optee_entry;
        env->thumb = false;
    }
}

/*
 * The mainboard's memory chip, a BL24C16F: 2048 bytes, which the chip offers as eight blocks of
 * 256 at the I2C addresses 0x50 to 0x57 (the address byte picks the place within the block).
 * Creality's Klipper (its [bl24c16f], through the host MCU on the bus) keeps its power-loss
 * record there - the job's file position, saved every few seconds during a print, flagged at
 * address 1 - and shuts down when it cannot write.  A write stays within its 16-byte page; a
 * read goes on through the whole chip.
 * Kept in a file with eeprom=FILE: read at the start, and written again at the end of each of
 * the system's writes (the I2C stop), as the chip commits a page then, so a power cut at any
 * moment keeps what the chip would have kept.  A new printer's chip, or one without a file, is
 * erased (all 0xff), as a new chip comes.
 */
#define TYPE_T113_BL24C16 "t113-bl24c16"
OBJECT_DECLARE_SIMPLE_TYPE(T113Bl24c16State, T113_BL24C16)

typedef struct T113Bl24c16Mem {
    uint8_t data[2048];
    unsigned ptr;
    int fd;                             /* the file that keeps it, or -1 */
    bool written;                       /* written since the file was */
} T113Bl24c16Mem;

struct T113Bl24c16State {
    I2CSlave parent_obj;
    T113Bl24c16Mem *mem;                /* shared by the eight addresses */
    unsigned block;
    bool addressed;                     /* the address byte of this write has come */
};

static void t113_bl24c16_save(T113Bl24c16Mem *m)
{
    m->written = false;
    if (m->fd < 0) {
        return;
    }
    if (lseek(m->fd, 0, SEEK_SET) != 0 || qemu_write_full(m->fd, m->data, sizeof(m->data)) != sizeof(m->data)) {
        warn_report("t113-bl24c16: the mainboard's memory chip could not be saved: %s", strerror(errno));
    }
}

static int t113_bl24c16_event(I2CSlave *i2c, enum i2c_event event)
{
    T113Bl24c16State *s = T113_BL24C16(i2c);

    if (event == I2C_START_SEND) {
        s->addressed = false;
    } else if (event == I2C_FINISH && s->mem->written) {
        t113_bl24c16_save(s->mem);
    }
    return 0;
}

static int t113_bl24c16_send(I2CSlave *i2c, uint8_t data)
{
    T113Bl24c16State *s = T113_BL24C16(i2c);
    T113Bl24c16Mem *m = s->mem;

    if (!s->addressed) {
        m->ptr = s->block << 8 | data;
        s->addressed = true;
    } else {
        m->data[m->ptr] = data;
        m->written = true;
        m->ptr = (m->ptr & ~15u) | ((m->ptr + 1) & 15);  /* a write stays within its page */
    }
    return 0;
}

static uint8_t t113_bl24c16_recv(I2CSlave *i2c)
{
    T113Bl24c16Mem *m = T113_BL24C16(i2c)->mem;
    uint8_t v = m->data[m->ptr];

    m->ptr = (m->ptr + 1) % sizeof(m->data);
    return v;
}

static void t113_bl24c16_class_init(ObjectClass *klass, const void *data)
{
    I2CSlaveClass *k = I2C_SLAVE_CLASS(klass);

    k->event = t113_bl24c16_event;
    k->send = t113_bl24c16_send;
    k->recv = t113_bl24c16_recv;
}

static const TypeInfo t113_bl24c16_types[] = {
    {
        .name = TYPE_T113_BL24C16,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(T113Bl24c16State),
        .class_init = t113_bl24c16_class_init,
    },
};

DEFINE_TYPES(t113_bl24c16_types)

static int t113_bl24c16_open(const char *file, bool empty)
{
    int fd = qemu_open_old(file, O_RDWR | O_CREAT | O_BINARY | (empty ? O_TRUNC : 0), 0644);

    if (fd < 0) {
        error_report("t113-bl24c16: %s: %s", file, strerror(errno));
        exit(1);
    }
    return fd;
}

static void t113_bl24c16_init(T113State *s, I2CBus *bus)
{
    T113Bl24c16Mem *mem = g_new0(T113Bl24c16Mem, 1);
    unsigned n;

    memset(mem->data, 0xff, sizeof(mem->data));
    mem->fd = -1;
    if (s->eeprom) {
        ssize_t got;

        mem->fd = t113_bl24c16_open(s->eeprom, false);
        got = read(mem->fd, mem->data, sizeof(mem->data));
        if (got != sizeof(mem->data)) {
            if (got > 0) {
                warn_report("t113-bl24c16: %s is not the memory chip's (%zd bytes, not %zu): it starts erased",
                            s->eeprom, got, sizeof(mem->data));
            }
            memset(mem->data, 0xff, sizeof(mem->data));
            close(mem->fd);
            mem->fd = t113_bl24c16_open(s->eeprom, true);
            t113_bl24c16_save(mem);
        }
    }
    for (n = 0; n < 8; n++) {
        T113Bl24c16State *chip = T113_BL24C16(i2c_slave_create_simple(bus, TYPE_T113_BL24C16, 0x50 + n));

        chip->mem = mem;
        chip->block = n;
    }
}

/*
 * An SD/MMC controller (SMHC).  The T113's take the addresses in their DMA descriptors in
 * 32-bit words, and a command the card does not answer raises "command done" along with the
 * timeout: QEMU's A100 types (des_shift 2, cmd_done_on_timeout), as mainline's D1/T113 driver
 * expects (sun20i-d1-mmc, sun20i-d1-emmc: idma_des_shift 2).  Allwinner's own driver takes the
 * word addresses from the version register (0x300): its sunxi-mmc-v5p3x part (the SD card's
 * and the SDIO controllers in Creality's device trees) from V5.3 on, its v4p6x part (the
 * eMMC's) at V4.5.2 or from V5.3 on.  The real chip's values are not in its manual; these are
 * the lowest that mean word addresses.  The eMMC controller's later features (the hardware's
 * own CMD23 from V4.9 on, the crypto engine from V4.7 on) are not modelled, so its register
 * claims none of them.
 */
enum { T113_SMHC_SD, T113_SMHC_EMMC };

static DeviceState *t113_mmc_new(T113State *s, int kind)
{
    DeviceState *mmc = qdev_new(kind == T113_SMHC_EMMC ? TYPE_AW_SDHOST_SUN50I_A100_EMMC : TYPE_AW_SDHOST_SUN50I_A100);

    qdev_prop_set_uint32(mmc, "version", kind == T113_SMHC_EMMC ? 0x40502 : 0x50300);
    return mmc;
}

static void t113_init(MachineState *machine)
{
    T113State *s = T113_MACHINE(machine);

    if (!s->screen_w || !s->screen_h) {
        error_report("%s: the panel's size is needed (screen=WIDTHxHEIGHT)", MACHINE_GET_CLASS(machine)->name);
        exit(1);
    }
    if (s->touch_twi == s->eeprom_twi) {
        error_report("%s: the touch chip and the board's memory chip cannot share I2C bus %u (touch-twi, eeprom-twi)",
                     MACHINE_GET_CLASS(machine)->name, s->touch_twi);
        exit(1);
    }
    MemoryRegion *sysmem = get_system_memory();
    SysBusDevice *gicbus;
    DeviceState *timer;
    int i;

    for (i = 0; i < T113_NCPU; i++) {
        Object *cpu = object_new(machine->cpu_type);

        object_property_set_bool(cpu, "has_el3", true, &error_fatal);
        /* the processors' own timers count the 24 MHz crystal, as the device tree says */
        object_property_set_int(cpu, "cntfrq", 24 * 1000 * 1000, &error_fatal);
        object_property_set_bool(cpu, "start-powered-off", i > 0, &error_fatal);
        object_property_set_link(cpu, "memory", OBJECT(sysmem), &error_fatal);
        qdev_realize(DEVICE(cpu), NULL, &error_fatal);
        s->cpu[i] = ARM_CPU(cpu);
    }
    memory_region_add_subregion(sysmem, T113_RAM_BASE, machine->ram);
    /*
     * Where the chip's boot ROM is.  Its contents are not needed (the machine does its work),
     * but address 0 can be read on the chip, and U-Boot does read it (a strlen() of nothing).
     */
    memory_region_init_rom(&s->rom, NULL, "t113.brom", 0x10000, &error_fatal);
    memory_region_add_subregion(sysmem, 0, &s->rom);
    /* the chip's own small memory, where boot0 runs; OP-TEE clears it */
    memory_region_init_ram(&s->sram, NULL, "t113.sram", 0x8000, &error_fatal);
    memory_region_add_subregion(sysmem, 0x00020000, &s->sram);

    s->gic = qdev_new(TYPE_ARM_GIC);
    qdev_prop_set_uint32(s->gic, "num-irq", T113_NSPI + GIC_INTERNAL);
    qdev_prop_set_uint32(s->gic, "revision", 2);
    qdev_prop_set_uint32(s->gic, "num-cpu", T113_NCPU);
    qdev_prop_set_bit(s->gic, "has-security-extensions", true);
    qdev_prop_set_bit(s->gic, "has-virtualization-extensions", true);
    gicbus = SYS_BUS_DEVICE(s->gic);
    sysbus_realize_and_unref(gicbus, &error_fatal);
    sysbus_mmio_map(gicbus, 0, T113_GIC_DIST);
    sysbus_mmio_map(gicbus, 1, T113_GIC_CPU);
    sysbus_mmio_map(gicbus, 2, T113_GIC_HYP);
    sysbus_mmio_map(gicbus, 3, T113_GIC_VCPU);
    for (i = 0; i < T113_NCPU; i++) {
        DeviceState *cpu = DEVICE(s->cpu[i]);
        int ppi = T113_NSPI + i * GIC_INTERNAL + GIC_NR_SGIS;

        qdev_connect_gpio_out(cpu, GTIMER_PHYS, qdev_get_gpio_in(s->gic, ppi + T113_PPI_PHYS));
        qdev_connect_gpio_out(cpu, GTIMER_VIRT, qdev_get_gpio_in(s->gic, ppi + T113_PPI_VIRT));
        qdev_connect_gpio_out(cpu, GTIMER_HYP, qdev_get_gpio_in(s->gic, ppi + T113_PPI_HYP));
        qdev_connect_gpio_out(cpu, GTIMER_SEC, qdev_get_gpio_in(s->gic, ppi + T113_PPI_SEC));
        sysbus_connect_irq(gicbus, i, qdev_get_gpio_in(cpu, ARM_CPU_IRQ));
        sysbus_connect_irq(gicbus, i + T113_NCPU, qdev_get_gpio_in(cpu, ARM_CPU_FIQ));
        sysbus_connect_irq(gicbus, i + 2 * T113_NCPU, qdev_get_gpio_in(cpu, ARM_CPU_VIRQ));
        sysbus_connect_irq(gicbus, i + 3 * T113_NCPU, qdev_get_gpio_in(cpu, ARM_CPU_VFIQ));
        sysbus_connect_irq(gicbus, i + 4 * T113_NCPU, qdev_get_gpio_in(s->gic, ppi + T113_PPI_MAINT));
    }

    timer = qdev_new(TYPE_AW_A10_PIT);
    qdev_prop_set_uint32(timer, "clk0-freq", 32768);
    qdev_prop_set_uint32(timer, "clk1-freq", 24 * 1000 * 1000);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(timer), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(timer), 0, T113_TIMER);
    sysbus_connect_irq(SYS_BUS_DEVICE(timer), 0, qdev_get_gpio_in(s->gic, T113_IRQ_TIMER0));
    sysbus_connect_irq(SYS_BUS_DEVICE(timer), 1, qdev_get_gpio_in(s->gic, T113_IRQ_TIMER1));

    memory_region_init_io(&s->wdt, OBJECT(machine), &t113_wdt_ops, s, "t113.wdt", sizeof(s->wdt_regs));
    memory_region_add_subregion_overlap(sysmem, T113_WDT, &s->wdt, 1);
    s->wdt_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, t113_wdt_expired, s);
    s->wdt_irq = qdev_get_gpio_in(s->gic, T113_IRQ_WDT);
    memory_region_init_io(&s->twd, OBJECT(machine), &t113_twd_ops, s, "t113.twd", sizeof(s->twd_regs));
    memory_region_add_subregion_overlap(sysmem, T113_TWD, &s->twd, 1);

    memory_region_init_io(&s->ccu, OBJECT(machine), &t113_ccu_ops, s, "t113.ccu", 0x1000);
    memory_region_add_subregion(sysmem, T113_CCU, &s->ccu);
    memory_region_init_io(&s->rtc, OBJECT(machine), &t113_rtc_ops, s, "t113.rtc", 0x400);
    memory_region_add_subregion(sysmem, T113_RTC, &s->rtc);

    for (i = 0; i < 6; i++) {
        /*
         * The -serial options: the console's UART first, then the others in their order (the
         * console is UART0 on most boards; the SPARKX i8's own board has it on UART3).
         */
        Chardev *chr = serial_hd(i == s->console_uart ? 0 : i < s->console_uart ? i + 1 : i);
        SerialMM *uart;
        int fifo;

        if (!chr && i == s->rs485_uart) {
            /* nothing given for the RS-485 line (a -serial there takes its place): the boards on it */
            chr = t113_rs485_new(s->rs485_boards, s->rs485_hi, s->rs485_store);
            t113_rs485_cfs(chr, s->cfs, s->cfs_link, s->cfs_store);
            if (s->rs485_unit && *s->rs485_unit) {
                g_auto(GStrv) ids = g_strsplit(s->rs485_unit, ":", -1);
                int k;

                for (k = 0; ids[k]; k++) {
                    Chardev *unit = qemu_chr_find(ids[k]);

                    if (!unit) {
                        error_report("rs485-unit: no character device \"%s\" (-chardev socket,id=%s,...)", ids[k], ids[k]);
                        exit(1);
                    }
                    t113_rs485_far(chr, unit);
                }
            }
        }
        /*
         * The UARTs' clock is APB1, 50 MHz: the divisor the kernel writes is of 3.125 MHz, and by it the model knows
         * the line's rate - and so how long four character times are, the receive FIFO's timeout.
         * Their FIFOs (T113-S3 User Manual V1.5, 9.2 UART: "Each of them is 64 bytes (For UART0)", "256 bytes (For
         * UART1, UART2, UART3, UART4, and UART5)"; UART_FCR.RT: 00 one character, 01 FIFO 1/4 full, 10 FIFO 1/2
         * full, 11 FIFO-2 less than full): an answer shorter than the trigger level is handed over whole, by the
         * character timeout, as the printer's tools expect (serial_mm_set_rx_fifo()).
         */
        uart = serial_mm_init(sysmem, T113_UART0 + i * 0x400, 2, qdev_get_gpio_in(s->gic, T113_IRQ_UART0 + i),
                              T113_UART_HZ / 16, chr, DEVICE_LITTLE_ENDIAN);
        fifo = i == 0 ? 64 : 256;
        serial_mm_set_rx_fifo(uart, fifo, fifo / 4, fifo / 2, fifo - 2, 0);
        /* every UART but the console and the shell is a chip's or a unit's line (or nothing): nothing sent is lost */
        serial_mm_set_lossless(uart, i != s->console_uart && chr && strcmp(chr->label, "shell") != 0);
    }

    /* the DMA controller (t113_dma.c), which the SPI-NAND path below uses */
    s->dma = t113_dma_new(sysmem, T113_DMA, qdev_get_gpio_in(s->gic, T113_IRQ_DMA));
    if (s->storage_nand) {
        /*
         * A board that starts from a SPI-NAND flash chip (the K3; its device tree has the
         * eMMC's controller switched off): the chip on SPI0, "-drive if=mtd,file=NAND,format=raw"
         * (t113_spi.c has the file's layout), and the DMA controller that every transfer of
         * more than 64 bytes goes through.  Beside it an SD card on the first SD controller,
         * "-drive if=sd,file=CARD,format=raw": no card-detect line (the tree's broken-cd; the
         * driver asks the card), so a card is there from the start or never.  With sd=1 the card
         * is on the second SD controller instead (the SPARKX i8's own board, whose Wi-Fi is on
         * USB): its card detect, PF6 pulled up and low with a card in, reads low here as every
         * pin nothing drives - a card is always in.
         */
        DriveInfo *nand = drive_get(IF_MTD, 0, 0), *card = drive_get(IF_SD, 0, 0);
        DeviceState *mmc = t113_mmc_new(s, T113_SMHC_SD);

        if (s->sd_slot == 1 && (s->wifi_rtl8189fs || !s->no_wifi)) {
            error_report("sd=1: the card takes the second SD controller, where the Wi-Fi chip would be (wifi=none)");
            exit(1);
        }
        s->spi = t113_spi_nand_new(sysmem, T113_SPI0, qdev_get_gpio_in(s->gic, T113_IRQ_SPI0), s->dma, T113_DRQ_SPI0,
                                   nand ? blk_by_legacy_dinfo(nand) : NULL);
        object_property_set_link(OBJECT(mmc), "dma-memory", OBJECT(sysmem), &error_fatal);
        sysbus_realize_and_unref(SYS_BUS_DEVICE(mmc), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(mmc), 0, s->sd_slot ? T113_MMC1 : T113_MMC0);
        sysbus_connect_irq(SYS_BUS_DEVICE(mmc), 0, qdev_get_gpio_in(s->gic, s->sd_slot ? T113_IRQ_MMC1 : T113_IRQ_MMC0));
        if (card) {
            DeviceState *sd = qdev_new(TYPE_SD_CARD);

            qdev_prop_set_drive_err(sd, "drive", blk_by_legacy_dinfo(card), &error_fatal);
            qdev_realize_and_unref(sd, qdev_get_child_bus(mmc, "sd-bus"), &error_fatal);
        }
    } else {
        /* the eMMC: "-drive if=sd,file=IMAGE,format=raw" */
        DeviceState *mmc = t113_mmc_new(s, T113_SMHC_EMMC);
        DriveInfo *dinfo = drive_get(IF_SD, 0, 0);

        object_property_set_link(OBJECT(mmc), "dma-memory", OBJECT(sysmem), &error_fatal);
        sysbus_realize_and_unref(SYS_BUS_DEVICE(mmc), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(mmc), 0, T113_MMC2);
        sysbus_connect_irq(SYS_BUS_DEVICE(mmc), 0, qdev_get_gpio_in(s->gic, T113_IRQ_MMC2));
        if (dinfo) {
            DeviceState *card = qdev_new(TYPE_EMMC);

            qdev_prop_set_drive_err(card, "drive", blk_by_legacy_dinfo(dinfo), &error_fatal);
            qdev_realize_and_unref(card, qdev_get_child_bus(mmc, "sd-bus"), &error_fatal);
        }
    }

    if (!(s->storage_nand && s->sd_slot == 1)) {
        /*
         * The Wi-Fi chip, an SDIO card on the second controller: an AIC8800DC (t113_wifi.c;
         * the Hi and the K2) or a Realtek RTL8189FS (t113_rtl8189fs.c; the K3, the mBox, and
         * K2s too: their firmware has both drivers and lets the card say which).  wifi=none
         * leaves the controller without a card.  Either is the -nic "t113-wifi".
         */
        DeviceState *mmc = t113_mmc_new(s, T113_SMHC_SD);

        object_property_set_link(OBJECT(mmc), "dma-memory", OBJECT(sysmem), &error_fatal);
        sysbus_realize_and_unref(SYS_BUS_DEVICE(mmc), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(mmc), 0, T113_MMC1);
        sysbus_connect_irq(SYS_BUS_DEVICE(mmc), 0, qdev_get_gpio_in(s->gic, T113_IRQ_MMC1));
        if (s->wifi_rtl8189fs) {
            rtl8189fs_init(qdev_get_child_bus(mmc, "sd-bus"), qdev_get_gpio_in_named(mmc, "sdio-irq", 0), "t113-wifi");
        } else if (!s->no_wifi) {
            t113_wifi_init(qdev_get_child_bus(mmc, "sd-bus"), qdev_get_gpio_in_named(mmc, "sdio-irq", 0));
        }
    }

    memory_region_init_io(&s->cpucfg, OBJECT(machine), &t113_cpucfg_ops, s, "t113.cpucfg", sizeof(s->cpucfg_regs));
    memory_region_add_subregion(sysmem, T113_CPUCFG, &s->cpucfg);
    memory_region_init_io(&s->r_cpucfg, OBJECT(machine), &t113_r_cpucfg_ops, s, "t113.r-cpucfg", sizeof(s->r_cpucfg_regs));
    memory_region_add_subregion(sysmem, T113_R_CPUCFG, &s->r_cpucfg);
    memory_region_init_io(&s->pio, OBJECT(machine), &t113_pio_ops, s, "t113.pio", sizeof(s->pio_regs));
    memory_region_add_subregion(sysmem, T113_PIO, &s->pio);
    memory_region_init_io(&s->pwm, OBJECT(machine), &t113_pwm_ops, s, "t113.pwm", sizeof(s->pwm_regs));
    memory_region_add_subregion(sysmem, T113_PWM, &s->pwm);
    memory_region_init_io(&s->ths, OBJECT(machine), &t113_ths_ops, s, "t113.ths", 0x400);
    memory_region_add_subregion(sysmem, T113_THS, &s->ths);
    s->ths_irq = qdev_get_gpio_in(s->gic, T113_IRQ_THS);
    s->ths_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, t113_ths_tick, s);
    s->ths_temp = THS_IDLE_C;
    t113_ths_reset(s);
    s->pin_in = qemu_allocate_irqs(t113_pin_set, s, PIO_PORTS * 32);
    for (i = 1; i < PIO_PORTS; i++) {
        s->pio_irq[i] = qdev_get_gpio_in(s->gic, T113_IRQ_PB + (i - 1) * 2);
    }
    {
        DeviceState *twi = qdev_new(TYPE_AW_I2C_SUN6I);

        sysbus_realize_and_unref(SYS_BUS_DEVICE(twi), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(twi), 0, T113_TWI0 + s->touch_twi * 0x400);
        sysbus_connect_irq(SYS_BUS_DEVICE(twi), 0, qdev_get_gpio_in(s->gic, T113_IRQ_TWI0 + s->touch_twi));
        t113_touch_init(s, I2C_BUS(qdev_get_child_bus(twi, "i2c")));
    }
    {
        /*
         * The mainboard's memory chip (t113_bl24c16_init()): on bus 1 on the Hi, the K2 and
         * the K3; the SPARKX boards have it on bus 3 (the machine's eeprom-twi).
         */
        DeviceState *twi = qdev_new(TYPE_AW_I2C_SUN6I);

        sysbus_realize_and_unref(SYS_BUS_DEVICE(twi), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(twi), 0, T113_TWI0 + s->eeprom_twi * 0x400);
        sysbus_connect_irq(SYS_BUS_DEVICE(twi), 0, qdev_get_gpio_in(s->gic, T113_IRQ_TWI0 + s->eeprom_twi));
        t113_bl24c16_init(s, I2C_BUS(qdev_get_child_bus(twi, "i2c")));
    }
    memory_region_init_io(&s->iommu, OBJECT(machine), &t113_iommu_ops, s, "t113.iommu", sizeof(s->iommu_regs));
    memory_region_add_subregion(sysmem, T113_IOMMU, &s->iommu);
    memory_region_init_io(&s->ve, OBJECT(machine), &t113_ve_ops, s, "t113.ve", sizeof(s->ve_regs));
    memory_region_add_subregion(sysmem, T113_VE, &s->ve);
    s->ve_irq = qdev_get_gpio_in(s->gic, T113_VE_SPI);
    memory_region_init_io(&s->de, OBJECT(machine), &t113_de_ops, s, "t113.de", T113_DE_SIZE);
    memory_region_add_subregion(sysmem, T113_DE, &s->de);
    memory_region_init_io(&s->tcon, OBJECT(machine), &t113_tcon_ops, s, "t113.tcon", sizeof(s->tcon_regs));
    memory_region_add_subregion(sysmem, T113_TCON, &s->tcon);
    s->lcd_irq = qdev_get_gpio_in(s->gic, T113_IRQ_LCD);
    if (s->panel_dsi) {
        memory_region_init_io(&s->dsi, OBJECT(machine), &t113_dsi_ops, s, "t113.dsi", sizeof(s->dsi_regs));
        memory_region_add_subregion(sysmem, T113_DSI, &s->dsi);
        s->dsi_irq = qdev_get_gpio_in(s->gic, T113_IRQ_DSI);
        s->dsi_debug = scribbler_getenv("DSI_DEBUG") != NULL;
    }
    s->con = qemu_graphic_console_create(NULL, 0, &t113_screen_ops, s);
    qemu_console_resize(s->con, s->rotate / 90 % 2 ? s->screen_h : s->screen_w,
                        s->rotate / 90 % 2 ? s->screen_w : s->screen_h);
    s->frame = timer_new_ns(QEMU_CLOCK_VIRTUAL, t113_frame, s);
    timer_mod(s->frame, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + NANOSECONDS_PER_SECOND / 60);

    /*
     * The chip's other USB port can be a device or a host; as a host it has the same two
     * controllers.  The K2 has a camera there and switches the port to "host" over and over
     * while it finds none (/usr/bin/chamber_cam_power.sh); with nothing at these addresses
     * the kernel's drivers failed each time ("can't setup: -110", "init err").  Nothing is
     * plugged in.  The device side of the port (0x04100000) is not made.
     * (Made before the socket's controllers: a "-device usb-..." without a bus of its own is
     * given to the controllers made last, and those are to stay the socket's.)
     */
    sysbus_create_simple(TYPE_AW_H3_EHCI, T113_EHCI0, qdev_get_gpio_in(s->gic, T113_IRQ_EHCI0));
    sysbus_create_simple(TYPE_SYSBUS_OHCI, T113_EHCI0 + 0x400, qdev_get_gpio_in(s->gic, T113_IRQ_OHCI0));

    /*
     * The printer's USB socket (for a flash drive, a camera): two standard host controllers
     * side by side, as on Allwinner's other chips.  The kernel also has drivers for USB
     * network adapters, so a "-device usb-net" plugged in here is a network for the printer,
     * which has none otherwise but its Wi-Fi.
     */
    sysbus_create_simple(TYPE_AW_H3_EHCI, T113_EHCI1, qdev_get_gpio_in(s->gic, T113_IRQ_EHCI1));
    sysbus_create_simple(TYPE_SYSBUS_OHCI, T113_EHCI1 + 0x400, qdev_get_gpio_in(s->gic, T113_IRQ_OHCI1));

    if (s->rv_control_id && *s->rv_control_id) {
        Chardev *chr = qemu_chr_find(s->rv_control_id);

        if (!chr) {
            error_report("rv-control: no character device \"%s\" (-chardev socket,id=%s,...)", s->rv_control_id, s->rv_control_id);
            exit(1);
        }
        qemu_chr_fe_init(&s->rv_control, chr, &error_fatal);
        qemu_chr_fe_set_handlers(&s->rv_control, NULL, NULL, t113_rv_event, NULL, s, NULL, true);
    }
    if (s->chip_id) {
        memory_region_init_io(&s->sid, OBJECT(machine), &t113_sid_ops, s, "t113.sid", 0x1000);
        memory_region_add_subregion(sysmem, T113_SID, &s->sid);
    }
    if (s->has_ledc) {
        /* the LED strip controller (t113_ledc.c); what the strip shows is the machine's "leds" */
        s->ledc = t113_ledc_new(sysmem, T113_LEDC, qdev_get_gpio_in(s->gic, T113_IRQ_LEDC));
    }
    if (s->can >= 0) {
        /* one of the chip's CAN controllers (t113_can.c) */
        s->can_dev = t113_can_new(sysmem, T113_CAN0 + s->can * 0x400, qdev_get_gpio_in(s->gic, T113_IRQ_CAN0 + s->can));
        if (s->rs485_uart < 0 && s->cfs && *s->cfs) {
            /*
             * A board without an RS-485 line has its filament units on the CAN bus: the same
             * units, described and controlled the same way (t113_rs485.c), their frames cut
             * into CAN frames.  Without units the bus has nothing else on it.
             */
            Chardev *units = t113_rs485_new(NULL, false, NULL);

            t113_rs485_cfs(units, s->cfs, s->cfs_link, s->cfs_store);
            t113_rs485_can(units, s->can_dev);
            if (s->rs485_unit && *s->rs485_unit) {
                /* units in emulators of their own, on the same bus (CAN frames on their sockets) */
                g_auto(GStrv) ids = g_strsplit(s->rs485_unit, ":", -1);
                int k;

                for (k = 0; ids[k]; k++) {
                    Chardev *unit = qemu_chr_find(ids[k]);

                    if (!unit) {
                        error_report("rs485-unit: no character device \"%s\" (-chardev socket,id=%s,...)", ids[k], ids[k]);
                        exit(1);
                    }
                    t113_rs485_far(units, unit);
                }
            }
        }
    }

    if (s->has_g2d) {
        s->g2d = t113_g2d_new(sysmem, T113_G2D, qdev_get_gpio_in(s->gic, T113_IRQ_G2D), t113_g2d_translate, s);
    }

    /* everything not made yet: reads as 0, and "-d unimp" tells who asked for what */
    create_unimplemented_device("t113.io", 0x01000000, 0x0f000000);

    if (machine->firmware) {
        t113_load_package(s, machine->firmware);
    }
    qemu_register_reset(t113_reset, s);
    vmstate_register(NULL, 0, &vmstate_t113, s);
}

static void t113_get_rotate(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &T113_MACHINE(obj)->rotate, errp);
}

static void t113_set_rotate(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    uint32_t value;

    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if (value % 90 || value >= 360) {
        error_setg(errp, "rotate: 0, 90, 180 or 270");
        return;
    }
    T113_MACHINE(obj)->rotate = value;
}

static bool t113_get_debug_uart(Object *obj, Error **errp)
{
    return T113_MACHINE(obj)->debug_uart;
}

static void t113_set_debug_uart(Object *obj, bool value, Error **errp)
{
    T113_MACHINE(obj)->debug_uart = value;
}

static char *t113_get_rs485_store(Object *obj, Error **errp)
{
    return g_strdup(T113_MACHINE(obj)->rs485_store);
}

static void t113_set_rs485_store(Object *obj, const char *value, Error **errp)
{
    g_free(T113_MACHINE(obj)->rs485_store);
    T113_MACHINE(obj)->rs485_store = g_strdup(value);
}

static char *t113_get_eeprom(Object *obj, Error **errp)
{
    return g_strdup(T113_MACHINE(obj)->eeprom);
}

static void t113_set_eeprom(Object *obj, const char *value, Error **errp)
{
    g_free(T113_MACHINE(obj)->eeprom);
    T113_MACHINE(obj)->eeprom = g_strdup(value);
}

static char *t113_get_screen(Object *obj, Error **errp)
{
    T113State *s = T113_MACHINE(obj);

    return g_strdup_printf("%ux%u", s->screen_w, s->screen_h);
}

static void t113_set_screen(Object *obj, const char *value, Error **errp)
{
    T113State *s = T113_MACHINE(obj);
    unsigned w, h;
    char end;

    if (sscanf(value, "%ux%u%c", &w, &h, &end) != 2 || !w || !h || w > 2048 || h > 2048) {
        error_setg(errp, "screen: WIDTHxHEIGHT in the panel's dots, as in 480x800");
        return;
    }
    s->screen_w = w;
    s->screen_h = h;
}

static char *t113_get_panel(Object *obj, Error **errp)
{
    return g_strdup(T113_MACHINE(obj)->panel_dsi ? "dsi" : "rgb");
}

static void t113_set_panel(Object *obj, const char *value, Error **errp)
{
    if (strcmp(value, "dsi") && strcmp(value, "rgb")) {
        error_setg(errp, "panel: rgb or dsi");
        return;
    }
    T113_MACHINE(obj)->panel_dsi = !strcmp(value, "dsi");
}

static char *t113_get_panel_id(Object *obj, Error **errp)
{
    const uint8_t *id = T113_MACHINE(obj)->panel_id;

    return g_strdup_printf("%02x%02x%02x", id[0], id[1], id[2]);
}

static void t113_set_panel_id(Object *obj, const char *value, Error **errp)
{
    unsigned a, b, c;
    char end;

    if (strlen(value) != 6 || sscanf(value, "%2x%2x%2x%c", &a, &b, &c, &end) != 3) {
        error_setg(errp, "panel-id: three bytes in hex, as in 540501");
        return;
    }
    T113_MACHINE(obj)->panel_id[0] = a;
    T113_MACHINE(obj)->panel_id[1] = b;
    T113_MACHINE(obj)->panel_id[2] = c;
}

static void t113_get_rs485_uart(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_int32(v, name, &T113_MACHINE(obj)->rs485_uart, errp);
}

static void t113_set_rs485_uart(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    int32_t value;

    if (!visit_type_int32(v, name, &value, errp)) {
        return;
    }
    if (value < -1 || value > 5) {
        error_setg(errp, "rs485-uart: 0 to 5, or -1 for none");
        return;
    }
    T113_MACHINE(obj)->rs485_uart = value;
}

static char *t113_get_rs485_boards(Object *obj, Error **errp)
{
    return g_strdup(T113_MACHINE(obj)->rs485_boards);
}

static void t113_set_rs485_boards(Object *obj, const char *value, Error **errp)
{
    g_free(T113_MACHINE(obj)->rs485_boards);
    T113_MACHINE(obj)->rs485_boards = g_strdup(value);
    T113_MACHINE(obj)->rs485_hi = false;
}

static char *t113_get_rv_control(Object *obj, Error **errp)
{
    return g_strdup(T113_MACHINE(obj)->rv_control_id);
}

static void t113_set_rv_control(Object *obj, const char *value, Error **errp)
{
    g_free(T113_MACHINE(obj)->rv_control_id);
    T113_MACHINE(obj)->rv_control_id = g_strdup(value);
}

static char *t113_get_rs485_unit(Object *obj, Error **errp)
{
    return g_strdup(T113_MACHINE(obj)->rs485_unit);
}

static void t113_set_rs485_unit(Object *obj, const char *value, Error **errp)
{
    g_free(T113_MACHINE(obj)->rs485_unit);
    T113_MACHINE(obj)->rs485_unit = g_strdup(value);
}

/* filament boxes (creality_cfs.c) */
static char *t113_get_cfs(Object *obj, Error **errp)
{
    return g_strdup(T113_MACHINE(obj)->cfs);
}

static void t113_set_cfs(Object *obj, const char *value, Error **errp)
{
    g_free(T113_MACHINE(obj)->cfs);
    T113_MACHINE(obj)->cfs = g_strdup(value);
}

static char *t113_get_cfs_link(Object *obj, Error **errp)
{
    return g_strdup(T113_MACHINE(obj)->cfs_link);
}

static void t113_set_cfs_link(Object *obj, const char *value, Error **errp)
{
    g_free(T113_MACHINE(obj)->cfs_link);
    T113_MACHINE(obj)->cfs_link = g_strdup(value);
}

static char *t113_get_cfs_store(Object *obj, Error **errp)
{
    return g_strdup(T113_MACHINE(obj)->cfs_store);
}

static void t113_set_cfs_store(Object *obj, const char *value, Error **errp)
{
    g_free(T113_MACHINE(obj)->cfs_store);
    T113_MACHINE(obj)->cfs_store = g_strdup(value);
}

static char *t113_get_storage(Object *obj, Error **errp)
{
    return g_strdup(T113_MACHINE(obj)->storage_nand ? "nand" : "emmc");
}

static void t113_set_storage(Object *obj, const char *value, Error **errp)
{
    if (strcmp(value, "emmc") && strcmp(value, "nand")) {
        error_setg(errp, "storage: emmc or nand");
        return;
    }
    T113_MACHINE(obj)->storage_nand = !strcmp(value, "nand");
}

static char *t113_get_wifi(Object *obj, Error **errp)
{
    T113State *s = T113_MACHINE(obj);

    return g_strdup(s->wifi_rtl8189fs ? "rtl8189fs" : s->no_wifi ? "none" : "aic8800dc");
}

static void t113_set_wifi(Object *obj, const char *value, Error **errp)
{
    if (strcmp(value, "aic8800dc") && strcmp(value, "rtl8189fs") && strcmp(value, "none")) {
        error_setg(errp, "wifi: aic8800dc, rtl8189fs or none");
        return;
    }
    T113_MACHINE(obj)->no_wifi = !strcmp(value, "none");
    T113_MACHINE(obj)->wifi_rtl8189fs = !strcmp(value, "rtl8189fs");
}

static void t113_get_buzzer_pwm(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_int32(v, name, &T113_MACHINE(obj)->buzzer_pwm, errp);
}

static void t113_set_buzzer_pwm(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    int32_t value;

    if (!visit_type_int32(v, name, &value, errp)) {
        return;
    }
    if (value < -1 || value > 7) {
        error_setg(errp, "buzzer-pwm: 0 to 7, or -1 for none");
        return;
    }
    T113_MACHINE(obj)->buzzer_pwm = value;
}

static void t113_get_touch_twi(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &T113_MACHINE(obj)->touch_twi, errp);
}

static void t113_set_touch_twi(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    uint32_t value;

    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if (value > 3) {
        error_setg(errp, "touch-twi: 0 to 3 (and not the bus of the board's memory chip, eeprom-twi)");
        return;
    }
    T113_MACHINE(obj)->touch_twi = value;
}

static void t113_get_eeprom_twi(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &T113_MACHINE(obj)->eeprom_twi, errp);
}

static void t113_set_eeprom_twi(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    uint32_t value;

    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if (value > 3) {
        error_setg(errp, "eeprom-twi: 0 to 3");
        return;
    }
    T113_MACHINE(obj)->eeprom_twi = value;
}

static void t113_get_console_uart(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &T113_MACHINE(obj)->console_uart, errp);
}

static void t113_set_console_uart(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    uint32_t value;

    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if (value > 5) {
        error_setg(errp, "console-uart: 0 to 5");
        return;
    }
    T113_MACHINE(obj)->console_uart = value;
}

static void t113_get_sd(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &T113_MACHINE(obj)->sd_slot, errp);
}

static void t113_set_sd(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    uint32_t value;

    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if (value > 1) {
        error_setg(errp, "sd: 0 or 1");
        return;
    }
    T113_MACHINE(obj)->sd_slot = value;
}

static char *t113_get_chip_id(Object *obj, Error **errp)
{
    return g_strdup_printf("%x", T113_MACHINE(obj)->chip_id);
}

static void t113_set_chip_id(Object *obj, const char *value, Error **errp)
{
    unsigned id;
    char end;

    if (sscanf(value, "%x%c", &id, &end) != 1) {
        error_setg(errp, "chip-id: the SID's first word in hex, as in 6800");
        return;
    }
    T113_MACHINE(obj)->chip_id = id;
}

static bool t113_get_ledc(Object *obj, Error **errp)
{
    return T113_MACHINE(obj)->has_ledc;
}

static void t113_set_ledc(Object *obj, bool value, Error **errp)
{
    T113_MACHINE(obj)->has_ledc = value;
}

static bool t113_get_g2d(Object *obj, Error **errp)
{
    return T113_MACHINE(obj)->has_g2d;
}

static void t113_set_g2d(Object *obj, bool value, Error **errp)
{
    T113_MACHINE(obj)->has_g2d = value;
}

static void t113_get_can(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_int32(v, name, &T113_MACHINE(obj)->can, errp);
}

static void t113_set_can(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    int32_t value;

    if (!visit_type_int32(v, name, &value, errp)) {
        return;
    }
    if (value < -1 || value > 1) {
        error_setg(errp, "can: 0 or 1, or -1 for none");
        return;
    }
    T113_MACHINE(obj)->can = value;
}

/* for looking while it runs: "can=1,ledc=2" - frames (1) or every register access (2) to the emulator's stderr */
static char *t113_get_trace(Object *obj, Error **errp)
{
    return g_strdup("");
}

static void t113_set_trace(Object *obj, const char *value, Error **errp)
{
    T113State *s = T113_MACHINE(obj);
    g_auto(GStrv) words = g_strsplit(value, ",", -1);
    int i;

    for (i = 0; words[i]; i++) {
        int level = 1;
        char *eq = strchr(words[i], '=');

        if (eq) {
            *eq = 0;
            level = atoi(eq + 1);
        }
        if (!strcmp(words[i], "can") && s->can_dev) {
            t113_can_trace(s->can_dev, level);
        } else if (!strcmp(words[i], "ledc") && s->ledc) {
            t113_ledc_trace(s->ledc, level);
        } else if (!strcmp(words[i], "g2d") && s->g2d) {
            t113_g2d_trace(s->g2d, level);
        } else {
            error_setg(errp, "trace: can=LEVEL, ledc=LEVEL (0 off, 1 frames, 2 register accesses), on a board that has them");
            return;
        }
    }
}

/* what the LED strip shows, for the launcher: {"count": 20, "rgb": ["rrggbb", ...]} */
static char *t113_get_leds(Object *obj, Error **errp)
{
    T113State *s = T113_MACHINE(obj);

    return s->ledc ? t113_ledc_status(s->ledc) : g_strdup("null");
}

/* what passed on the CAN bus, for the launcher and for looking: counts and the last frames */
static char *t113_get_can_status(Object *obj, Error **errp)
{
    T113State *s = T113_MACHINE(obj);

    return s->can_dev ? t113_can_status(s->can_dev) : g_strdup("null");
}

static char *t113_get_backlight(Object *obj, Error **errp)
{
    T113State *s = T113_MACHINE(obj);

    if (s->backlight_pwm < 0) {
        return g_strdup("");
    }
    return g_strdup_printf("%d:P%c%u%s", s->backlight_pwm, 'A' + s->backlight_pin / 32, s->backlight_pin % 32,
                           s->backlight_low ? ":low" : "");
}

static void t113_set_backlight(Object *obj, const char *value, Error **errp)
{
    T113State *s = T113_MACHINE(obj);
    unsigned n, pin;
    char port, low[8] = "";
    int got = sscanf(value, "%u:P%c%u:%7s", &n, &port, &pin, low);

    if (!*value || !strcmp(value, "none")) {
        s->backlight_pwm = -1;
        return;
    }
    if (got < 3 || n > 7 || port < 'B' || port >= 'A' + PIO_PORTS || pin > 31 || (got == 4 && strcmp(low, "low"))) {
        error_setg(errp, "backlight: the PWM channel and the pin that switches the backlight on, and \"low\" if "
                   "it is lit while the channel's line is low, as in 5:PF0:low (or none)");
        return;
    }
    s->backlight_pwm = n;
    s->backlight_pin = (port - 'A') * 32 + pin;
    s->backlight_low = got == 4;
}

static char *t113_get_backlight_level(Object *obj, Error **errp)
{
    return g_strdup_printf("%d", (t113_backlight(T113_MACHINE(obj)) * 100 + 128) / 256);
}

static char *t113_get_touch_pin(Object *obj, Error **errp)
{
    uint32_t pin = T113_MACHINE(obj)->touch_pin;

    return g_strdup_printf("P%c%u", 'A' + pin / 32, pin % 32);
}

static void t113_set_touch_pin(Object *obj, const char *value, Error **errp)
{
    unsigned pin;
    char port, end;

    if (sscanf(value, "P%c%u%c", &port, &pin, &end) != 2 || port < 'B' || port >= 'A' + PIO_PORTS || pin > 31) {
        error_setg(errp, "touch-pin: a pin's name, as in PE15");
        return;
    }
    T113_MACHINE(obj)->touch_pin = (port - 'A') * 32 + pin;
}

static char *t113_get_usb_power(Object *obj, Error **errp)
{
    return g_strdup(T113_MACHINE(obj)->usb_power_text ? T113_MACHINE(obj)->usb_power_text : "");
}

/*
 * "PG18:low:cam,PF2:high:nozzle": the pin, the level that powers the device, the device's id;
 * "PG18:driven-low:PG7:cam": powered only while driven low, and PG7 high while powered.
 */
static void t113_set_usb_power(Object *obj, const char *value, Error **errp)
{
    T113State *s = T113_MACHINE(obj);
    g_auto(GStrv) items = g_strsplit(value, ",", 0);
    int i;

    s->n_usb_power = 0;
    for (i = 0; items[i] && *items[i]; i++) {
        unsigned pin = 0, spin = 0;
        char port = 0, sport = 0, level[16] = "", dev[32] = "";
        int n = i < (int)ARRAY_SIZE(s->usb_power) ?
                sscanf(items[i], "P%c%u:%15[a-z-]:P%c%u:%31s", &port, &pin, level, &sport, &spin, dev) : 0;

        if (n != 6 && i < (int)ARRAY_SIZE(s->usb_power)) {
            n = sscanf(items[i], "P%c%u:%15[a-z-]:%31s", &port, &pin, level, dev);
        }
        if ((n != 4 && n != 6) || port < 'B' || port >= 'A' + PIO_PORTS || pin > 31 ||
            (n == 6 && (sport < 'B' || sport >= 'A' + PIO_PORTS || spin > 31)) ||
            (strcmp(level, "low") && strcmp(level, "high") && strcmp(level, "driven-low") && strcmp(level, "driven-high"))) {
            error_setg(errp, "usb-power: PIN:low|high|driven-low|driven-high[:SENSE-PIN]:DEVICE-ID, comma-separated "
                       "(at most 4), as in PG18:low:cam");
            s->n_usb_power = 0;
            return;
        }
        s->usb_power[i].pin = (port - 'A') * 32 + pin;
        s->usb_power[i].sense = n == 6 ? (sport - 'A') * 32 + (int)spin : -1;
        s->usb_power[i].driven = !strncmp(level, "driven-", 7);
        s->usb_power[i].on_high = !strcmp(level + (s->usb_power[i].driven ? 7 : 0), "high");
        s->usb_power[i].on = true;                  /* (plugged in by -device; a pin that says otherwise pulls it) */
        g_strlcpy(s->usb_power[i].dev, dev, sizeof(s->usb_power[i].dev));
        s->n_usb_power = i + 1;
    }
    g_free(s->usb_power_text);
    s->usb_power_text = g_strdup(value);
}

static void t113_instance_init(Object *obj)
{
    T113_MACHINE(obj)->rs485_uart = -1;
    T113_MACHINE(obj)->touch_twi = 3;
    T113_MACHINE(obj)->buzzer_pwm = 6;
    T113_MACHINE(obj)->touch_pin = 4 * 32 + 15;     /* PE15 */
    T113_MACHINE(obj)->eeprom_twi = 1;
    T113_MACHINE(obj)->can = -1;
    T113_MACHINE(obj)->backlight_pwm = -1;
}

/*
 * The Creality Hi (board CR4NU200360C20): a 240 x 320 panel on the RGB pins, set up over SPI
 * (gc9307_9bit_spi_tjc_240_320), mounted on its side; on UART5 the RS-485 line with the two
 * motor drives and the RFID board that t113_rs485.c has built in; the backlight on PWM5,
 * switched on by PF0 (t113_backlight()).
 */
static void t113_hi_instance_init(Object *obj)
{
    T113State *s = T113_MACHINE(obj);

    s->screen_w = 240;
    s->screen_h = 320;
    s->rotate = 270;
    s->rs485_uart = 5;
    s->rs485_hi = true;
    s->backlight_pwm = 5;                           /* its backlight: PWM5, switched on by PF0 */
    s->backlight_pin = 5 * 32 + 0;
}

static void t113_machine_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    static const char * const valid_cpu_types[] = { ARM_CPU_TYPE_NAME("cortex-a7"), NULL };

    mc->desc = "Creality printer mainboards with the Allwinner T113-i (screen=WxH is needed)";
    mc->init = t113_init;
    mc->min_cpus = mc->max_cpus = mc->default_cpus = T113_NCPU;
    mc->default_cpu_type = ARM_CPU_TYPE_NAME("cortex-a7");
    mc->valid_cpu_types = valid_cpu_types;
    /*
     * 4 KiB target pages, as the T113's Cortex-A7 (ARMv7-A) has no smaller ones.  Left out, QEMU keeps ARM's
     * smallest (1 KiB, for ARMv5/v6), and a guest's invalidation of one 4 KiB page cleared the jump cache of
     * translated code for 1 KiB of it only: code replaced in the rest of the page could run in its old form.
     */
    mc->minimum_page_bits = 12;
    mc->default_ram_size = 512 * MiB;
    mc->default_ram_id = "t113.ram";
    mc->no_floppy = mc->no_cdrom = mc->no_parallel = 1;
    object_class_property_add(oc, "rotate", "uint32", t113_get_rotate, t113_set_rotate, NULL, NULL);
    object_class_property_add_bool(oc, "debug-uart", t113_get_debug_uart, t113_set_debug_uart);
    object_class_property_set_description(oc, "debug-uart", "For development: switch the printer's unused second UART on "
                                          "(the second -serial), for a shell of one's own on it");
    object_class_property_add_str(oc, "rs485-store", t113_get_rs485_store, t113_set_rs485_store);
    object_class_property_set_description(oc, "rs485-store", "A file for what the motor drives on the RS-485 line are "
                                          "told to keep: read at the start, written when the printer says \"save\" "
                                          "(without it they forget when the emulator ends)");
    object_class_property_add_str(oc, "eeprom", t113_get_eeprom, t113_set_eeprom);
    object_class_property_set_description(oc, "eeprom", "File that keeps the mainboard's memory chip (the BL24C16F) "
                                          "between starts: written at each write of the system's");
    object_class_property_add_str(oc, "screen", t113_get_screen, t113_set_screen);
    object_class_property_set_description(oc, "screen", "The panel's size in its own dots: WIDTHxHEIGHT");
    object_class_property_add_str(oc, "panel", t113_get_panel, t113_set_panel);
    object_class_property_set_description(oc, "panel", "How the panel is connected: rgb (the chip's RGB pins; the default) "
                                          "or dsi (the MIPI-DSI host)");
    object_class_property_add_str(oc, "panel-id", t113_get_panel_id, t113_set_panel_id);
    object_class_property_set_description(oc, "panel-id", "What a DSI panel answers when asked who it is: three bytes "
                                          "in hex (the device tree's lcd_id_1, _2, _3)");
    object_class_property_add(oc, "rs485-uart", "int32", t113_get_rs485_uart, t113_set_rs485_uart, NULL, NULL);
    object_class_property_set_description(oc, "rs485-uart", "Which UART is the printer's RS-485 line (-1: none, the default)");
    object_class_property_add_str(oc, "rs485-boards", t113_get_rs485_boards, t113_set_rs485_boards);
    object_class_property_set_description(oc, "rs485-boards", "A file describing the boards on the RS-485 line "
                                          "(hw/arm/t113_rs485.c has the format); without it nothing answers there");
    object_class_property_add_str(oc, "rs485-unit", t113_get_rs485_unit, t113_set_rs485_unit);
    object_class_property_set_description(oc, "rs485-unit", "The character device (its id) that is the RS-485 line to a unit "
                                          "in an emulator of its own (hw/arm/unit_frame.c); several: ID:ID...");
    object_class_property_add_str(oc, "cfs", t113_get_cfs, t113_set_cfs);
    object_class_property_set_description(oc, "cfs", "A file describing filament boxes (CFS) on the RS-485 line "
                                          "(hw/arm/creality_cfs.c has the format); without it there is none");
    object_class_property_add_str(oc, "cfs-link", t113_get_cfs_link, t113_set_cfs_link);
    object_class_property_set_description(oc, "cfs-link", "The file the filament boxes share with the simulated machine "
                                          "(the chips' emulators have it beside their world file)");
    object_class_property_add_str(oc, "cfs-store", t113_get_cfs_store, t113_set_cfs_store);
    object_class_property_set_description(oc, "cfs-store", "A file that keeps how the filament boxes were left: which "
                                          "filament is in the tool head, what is left on the spools");
    object_class_property_add_str(oc, "storage", t113_get_storage, t113_set_storage);
    object_class_property_set_description(oc, "storage", "What the board starts from: emmc (the default; -drive if=sd) or "
                                          "nand (a SPI-NAND chip, -drive if=mtd, and an SD card, -drive if=sd)");
    object_class_property_add_str(oc, "wifi", t113_get_wifi, t113_set_wifi);
    object_class_property_set_description(oc, "wifi", "The Wi-Fi chip on the second SD controller: aic8800dc (the default), rtl8189fs or none");
    object_class_property_add(oc, "buzzer-pwm", "int32", t113_get_buzzer_pwm, t113_set_buzzer_pwm, NULL, NULL);
    object_class_property_set_description(oc, "buzzer-pwm", "Which PWM channel drives the buzzer (6, the default: on PF4, which "
                                          "some printers switch as a plain pin instead; 0 to 7; -1: no buzzer)");
    object_class_property_add(oc, "touch-twi", "uint32", t113_get_touch_twi, t113_set_touch_twi, NULL, NULL);
    object_class_property_set_description(oc, "touch-twi", "Which I2C bus the touch chip is on (3, the default; 0 to 3)");
    object_class_property_add(oc, "eeprom-twi", "uint32", t113_get_eeprom_twi, t113_set_eeprom_twi, NULL, NULL);
    object_class_property_set_description(oc, "eeprom-twi", "Which I2C bus the mainboard's small memory chip is on (1, the default)");
    object_class_property_add(oc, "console-uart", "uint32", t113_get_console_uart, t113_set_console_uart, NULL, NULL);
    object_class_property_set_description(oc, "console-uart", "The UART that is the console, given by the first -serial; "
                                          "the others follow in their order (0, the default)");
    object_class_property_add(oc, "sd", "uint32", t113_get_sd, t113_set_sd, NULL, NULL);
    object_class_property_set_description(oc, "sd", "storage=nand: the SD controller the card is on, 0 (the default) or 1 "
                                          "(then there is no SDIO Wi-Fi: wifi=none)");
    object_class_property_add_str(oc, "rv-control", t113_get_rv_control, t113_set_rv_control);
    object_class_property_set_description(oc, "rv-control", "The character device (its id) that is the line to the emulator "
                                          "of the chip's own RISC-V core: it hears 'R' when Linux takes the core out of "
                                          "reset and 'H' when Linux puts it back (hw/riscv/t113_c906.c)");
    object_class_property_add_str(oc, "chip-id", t113_get_chip_id, t113_set_chip_id);
    object_class_property_set_description(oc, "chip-id", "What the chip says it is: the first word of its fuses in hex "
                                          "(6800: a T113-S4); without it the chip has no SID and the word reads 0");
    object_class_property_add_bool(oc, "ledc", t113_get_ledc, t113_set_ledc);
    object_class_property_set_description(oc, "ledc", "The board has an LED strip on the chip's LED controller (off by default)");
    object_class_property_add_bool(oc, "g2d", t113_get_g2d, t113_set_g2d);
    object_class_property_set_description(oc, "g2d", "The chip's 2D accelerator is made (off by default: its registers then read 0)");
    object_class_property_add(oc, "can", "int32", t113_get_can, t113_set_can, NULL, NULL);
    object_class_property_set_description(oc, "can", "Which of the chip's CAN controllers the board uses: 0 or 1 (-1: none, the default)");
    object_class_property_add_str(oc, "trace", t113_get_trace, t113_set_trace);
    object_class_property_set_description(oc, "trace", "While the machine runs: can=1,ledc=1 prints the CAN bus's frames and the LED "
                                          "strip's to the emulator's standard error (2: every register access; 0: off)");
    object_class_property_add_str(oc, "leds", t113_get_leds, NULL);
    object_class_property_set_description(oc, "leds", "What the LED strip shows now, as JSON (read while the machine runs)");
    object_class_property_add_str(oc, "can-status", t113_get_can_status, NULL);
    object_class_property_set_description(oc, "can-status", "What passed on the CAN bus, as JSON (read while the machine runs)");
    object_class_property_add_str(oc, "backlight", t113_get_backlight, t113_set_backlight);
    object_class_property_set_description(oc, "backlight", "The panel's backlight: the PWM channel that dims it, the pin "
                                          "that switches it on, and \"low\" if it is lit while the channel's line is "
                                          "low (as in 5:PF0:low); none (the default): always lit");
    object_class_property_add_str(oc, "backlight-level", t113_get_backlight_level, NULL);
    object_class_property_set_description(oc, "backlight-level", "How bright the backlight is now, in percent (read "
                                          "while the machine runs)");
    object_class_property_add_str(oc, "touch-pin", t113_get_touch_pin, t113_set_touch_pin);
    object_class_property_add_str(oc, "usb-power", t113_get_usb_power, t113_set_usb_power);
    object_class_property_set_description(oc, "usb-power",
        "USB devices whose power a pin switches: PIN:low|high|driven-low|driven-high[:SENSE-PIN]:DEVICE-ID,... "
        "(the cameras' 5 V lines; a sense pin reads high while the 5 V is on)");
    object_class_property_set_description(oc, "touch-pin", "The pin with the touch chip's interrupt line (PE15, the default)");
    object_class_property_set_description(oc, "rotate", "The window shows the picture turned clockwise by this many "
                                          "degrees: 0, 90, 180 or 270 (the Hi's panel lies on its side: 270 is upright there)");
}

static void t113_hi_class_init(ObjectClass *oc, const void *data)
{
    MACHINE_CLASS(oc)->desc = "Creality Hi mainboard (Allwinner T113-i)";
}

static const TypeInfo t113_machine_types[] = {
    {
        .name = TYPE_T113_MACHINE,
        .parent = TYPE_MACHINE,
        .instance_size = sizeof(T113State),
        .instance_init = t113_instance_init,
        .class_init = t113_machine_class_init,
        .interfaces = arm_machine_interfaces,
    },
    {
        .name = MACHINE_TYPE_NAME("creality-hi"),
        .parent = TYPE_T113_MACHINE,
        .instance_init = t113_hi_instance_init,
        .class_init = t113_hi_class_init,
        .interfaces = arm_machine_interfaces,
    },
    {
        .name = TYPE_T113_GT9XX,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(T113TouchState),
        .class_init = gt9xx_class_init,
    },
};

DEFINE_TYPES(t113_machine_types)
