/*
 * A device on the printer's computer's own SPI that another emulator of the printer has: the
 * Nebula Pad's accelerometer.
 *
 * The Nebula Pad (Ender-3 V3 KE, CR-10 SE, Ender-3 V3 SE) has an ADXL345 on a cable, on an SPI
 * bus that its Linux works by hand (spi-gpio: SCK PE16, MOSI PE17, MISO PE18, select PE21), read
 * by Klipper's Linux process as spidev2.0.  The accelerometer and the motion it feels are
 * printer_boards.c's, which only the chips' emulator (qemu-system-arm) has; the pad's is
 * qemu-system-mipsel.  So the first chip's emulator keeps the accelerometer
 * (host_accel.c.inc), and the pad's (x2000_spi_pins.c) sends it what goes over the bus through
 * this file: "world.hostspi" beside the chips' world file, mapped by both (cpu_clock_share_file()).
 *
 * A ring of requests, each a piece of one transfer: bytes the pad's Linux sent, and what came
 * back with them.  The board writes a slot and then counts it in `head`; the server does the
 * slots in order and counts them in `tail`, each with its answer written first.  The board
 * waits only where Linux reads what the device sends.  After a read's first byte (the register)
 * the server goes on by itself, as the device would with zeros clocked in, as far as reading
 * ahead changes nothing (HSPI_MORE): so one request answers a whole read of Klipper's.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_MISC_SCRIBBLER_HOST_SPI_H
#define HW_MISC_SCRIBBLER_HOST_SPI_H

#define HOST_SPI_FILE       "world.hostspi"
#define HOST_SPI_VERSION    1
#define HOST_SPI_SLOTS      64
#define HOST_SPI_BYTES      24
#define HOST_SPI_DEVICES    4

enum {
    HSPI_BYTES = 1,             /* the device selected (if it was not), and in[0..n-1] clocked through it */
    HSPI_END = 2,               /* the select line let go */
};
#define HSPI_MORE   0x80        /* (with HSPI_BYTES) ... then, reading, more bytes as far as that is safe */

typedef struct HostSpiSlot {
    uint8_t op;
    uint8_t n;                  /* bytes in */
    uint8_t got;                /* (the server) bytes out: n, and the read-ahead ones */
    uint8_t pad;
    uint16_t gpio;              /* the device: its select line's GPIO number */
    uint16_t pad2;
    uint8_t in[HOST_SPI_BYTES];
    uint8_t out[HOST_SPI_BYTES];
} HostSpiSlot;

typedef struct HostSpi {
    uint32_t version;
    uint32_t head;              /* slots the board has written (a running count) */
    uint32_t tail;              /* ... the server has done */
    uint32_t wanted;            /* the board has a bus here: the server makes its devices (else it leaves them) */
    int32_t server_chip;        /* the server: the chip whose emulator it is, */
    int32_t server_port;        /* ... the UDP port it is told on (0: its named pipe, world.<chip>) */
    int64_t server_beat;        /* ... the host's time (g_get_real_time(), us) it last looked: older than a second, nobody serves */
    int32_t gpio[HOST_SPI_DEVICES];     /* the select lines it has a device for, GPIO number + 1 (0: none) */
    HostSpiSlot slot[HOST_SPI_SLOTS];
} HostSpi;

#endif
