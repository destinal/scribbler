#!/usr/bin/env python3

###########################################################
# GD32 flash dump script for Creality K1 / K1C / K1 MAX printers
###########################################################
# Pure python implementation of gd32dump (the C tool beside it)
# Reads the whole flash of a GD32 behind Creality's serial
# bootloader, bootloader included, and leaves the chip as it was
# v0.1
###########################################################

from binascii import hexlify
from pathlib import Path
import argparse
import os
import subprocess
import sys
import serial
from time import monotonic

APP_BASE = 0x08003000
APP_OFF = 0x3000
STREAM_LEN = 56

# The dumper (stream.S), assembled at 0x08003000, Thumb-1 only.
# Patched before upload:
#   word at 0x30                    - USART base address
#   halfwords at 0x24 and 0x2a      - USART status / data register offsets
#   with --flash-kib: nop at 0x0e, word at 0x34 holds the size in KiB
STREAM_BIN = bytes([
    0x00, 0x04, 0x00, 0x20, 0x09, 0x30, 0x00, 0x08, 0x72, 0xb6, 0x09, 0x48,
    0x09, 0x4c, 0x24, 0x88, 0xa4, 0x02, 0x08, 0x25, 0x2d, 0x06, 0x64, 0x19,
    0x29, 0x00, 0x0a, 0x78, 0x49, 0x1c, 0xa1, 0x42, 0x00, 0xd1, 0x29, 0x00,
    0x03, 0x68, 0x1b, 0x06, 0xfc, 0xd5, 0x42, 0x60, 0xf5, 0xe7, 0xc0, 0x46,
    0x00, 0x44, 0x00, 0x40, 0xe0, 0xf7, 0xff, 0x1f,
])

# Flash sizes the stream is checked against when --flash-kib is not given
SIZES_KIB = [16, 32, 64, 128, 256, 384, 512, 768, 1024, 1536, 2048, 3072]


# Compute simple CRC
def crc(data: bytes):
    x = 0
    for i in data:
        x = (x + i) & 0xff
    return x ^ 0xff


# Debug output
def debug(msg: str, verbose: bool):
    if not verbose:
        return
    print(msg)


# Stop with a message and an exit code (the same codes as the C tool)
def die(code: int, msg: str):
    print(f'gd32dump: {msg}')
    sys.exit(code)


def le32(data: bytes, at: int):
    return int.from_bytes(data[at:at + 4], 'little')


# Read exactly n bytes, or fewer if nothing new arrives for `timeout` seconds
def _read(ser: serial.Serial, n: int, timeout: float):
    data = bytearray()
    last = monotonic()
    while len(data) < n:
        r = ser.read(n - len(data))
        if len(r) > 0:
            data.extend(r)
            last = monotonic()
        elif monotonic() - last > timeout:
            break
    return bytes(data)


# Send a one-byte command with its crc
def _command(ser: serial.Serial, c: int):
    ser.write(bytes([c, c ^ 0xff]))
    ser.flush()


# Make sure nobody else (klipper) has the port open
def check_port_free(port: str):
    want = os.path.realpath(port)
    for pid in os.listdir('/proc'):
        if not pid.isdigit() or int(pid) == os.getpid():
            continue
        try:
            fds = os.listdir(f'/proc/{pid}/fd')
        except OSError:
            continue
        for fd in fds:
            try:
                target = os.readlink(f'/proc/{pid}/fd/{fd}')
            except OSError:
                continue
            if target == want:
                name = '?'
                try:
                    name = Path(f'/proc/{pid}/comm').read_text().strip()
                except OSError:
                    pass
                die(1, f'{port} is in use by process {pid} ({name}). Stop it first '
                       '(/etc/init.d/S55klipper_service stop).')


# Reset stage:
#  the bootloader only listens for about 15 secs after the chip powers up,
#  so every run starts with a reset
#  script - Creality's /usr/bin/mcu_reset.sh (switches the chips' power)
#  none   - you power-cycle the chip yourself
def reset_chip(mode: str, v: bool):
    script = '/usr/bin/mcu_reset.sh'
    if mode == 'none':
        print('  (no reset: power-cycle the chip now)')
        return
    if os.access(script, os.X_OK):
        debug(f'run {script}', v)
        if subprocess.call([script], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) != 0:
            die(1, 'mcu_reset.sh failed')
        return
    if mode == 'script':
        die(1, f'no {script} on this system')
    die(1, f'no way to reset the chip (no {script}); try --reset none')


# Handshake stage:
#  bootloader waiting 15 secs after startup for handshake, then launch app
# send: 0x75, receive ack: 0x75
#  success = exactly one byte, 0x75, in a quiet 150 ms window: a byte left
#  over from a stream (which can be 0x75 too) arrives with others
def _handshake(ser: serial.Serial, v: bool):
    t0 = monotonic()
    while monotonic() - t0 < 20:
        ser.reset_input_buffer()
        ser.write(bytes([0x75]))
        ser.flush()
        r = bytearray()
        w0 = monotonic()
        while monotonic() - w0 < 0.15 and len(r) < 64:
            r.extend(ser.read(64 - len(r)))
        if len(r) > 0:
            debug(f'rcv data {hexlify(r)}', v)
        if len(r) == 1 and r[0] == 0x75:
            debug('handshake confirmed', v)
            ser.reset_input_buffer()
            return
    die(2, 'no answer to the 0x75 handshake within 20 s '
           '(wrong port, or the bootloader already started the app)')


# Version stage:
# send 00ff (ff - crc), receive string (25 bytes+crc) of combined hw version and fw version
def _get_version(ser: serial.Serial, v: bool):
    debug('send version request', v)
    _command(ser, 0x00)
    r = _read(ser, 26, 1.5)
    debug(f'rcv data {hexlify(r)}', v)
    if len(r) != 26 or r[25] != crc(r[:-1]):
        die(2, 'no valid answer to the version command (00 ff)')
    return r[:-1]


# Get sector size stage
# send 03fc (fc - crc), receive sector size (1 byte+crc)
def _get_sector_size(ser: serial.Serial, v: bool):
    debug('send sectorsize request', v)
    _command(ser, 0x03)
    r = _read(ser, 2, 1.5)
    debug(f'rcv data {hexlify(r)}', v)
    if len(r) != 2 or r[-1] != crc(r[:-1]):
        return None
    return r[0]


# Upload stage (the bootloader's own fw update, with a very short "firmware")
# The bootloader rewrites a page by reading it, putting in the new bytes and
# writing it back, so only the bytes sent here change.
# 1) update request: send 01fe (fe - crc), receive ack 0x75
# 2) send size: dword of size with crc, receive ack 0x75
# 3) send data with crc, receive 0x20 - all flashed (0x21 - flash write error)
def _upload(ser: serial.Serial, v: bool, data: bytes):
    debug('send update request', v)
    _command(ser, 0x01)
    r = _read(ser, 2, 1.5)
    debug(f'[upload] [1] rcv data {hexlify(r)}', v)
    if r != b'\x75\x8a':
        die(3, f'upload command refused ({r.hex()})')
    bsize = bytearray(len(data).to_bytes(4, 'little'))
    bsize.append(crc(bsize))
    ser.write(bsize)
    ser.flush()
    r = _read(ser, 2, 1.5)
    debug(f'[upload] [2] rcv data {hexlify(r)}', v)
    if r != b'\x75\x8a':
        die(3, f'upload length refused ({r.hex()})')
    ser.write(bytes(data) + bytes([crc(data)]))
    ser.flush()
    # the bootloader ends a short chunk after ~1 s of silence
    r = _read(ser, 2, 3.0)
    debug(f'[upload] [3] rcv data {hexlify(r)}', v)
    if r != b'\x20\xdf':
        die(3, f'upload not accepted ({r.hex()})' + (': flash write failed' if r == b'\x21\xde' else ''))


# App start stage
# send 02fd (fd - crc), receive ack 0x75
def _app_start(ser: serial.Serial, v: bool):
    debug('send app_start request', v)
    _command(ser, 0x02)
    r = _read(ser, 2, 1.5)
    debug(f'rcv data {hexlify(r)}', v)
    if r != b'\x75\x8a':
        die(3, f'start refused ({r.hex()}): the app is not valid')


# Capture stage
# The dumper streams the whole flash over and over. Read until two
# consecutive copies agree, and return one of them.
def _capture(ser: serial.Serial, v: bool, flash_kib: int):
    cap = 4 * 3072 * 1024
    data = bytearray()
    size = 0
    last = t0 = monotonic()
    shown = 0
    while True:
        r = ser.read(4096)
        if len(r) > 0:
            data.extend(r)
            last = monotonic()
        n = len(data)
        if monotonic() - last > 3:
            if n == 0:
                die(4, 'the dumper sent nothing: check --usart and --usart-style. '
                       'It stays in the chip; run again with the right ones')
            die(4, f'the dumper stopped after {n} bytes'
                   + ('' if size else ' without the stream repeating')
                   + '. It stays in the chip; run again'
                   + ('' if size or flash_kib else ' with --flash-kib (it probably read a wrong flash size)'))
        if monotonic() - shown >= 1:
            shown = monotonic()
            print(f'\r  {n // 1024} KiB received ({monotonic() - t0:.0f} s)', end='', flush=True)
        if not size and flash_kib and n >= flash_kib * 1024 + 4096:
            if data[:4096] != data[flash_kib * 1024:flash_kib * 1024 + 4096]:
                die(4, f'the stream does not repeat every {flash_kib} KiB: is --flash-kib right?')
            size = flash_kib * 1024
            print(f'\r  flash size {flash_kib} KiB; reading a second copy to check')
        if not size and not flash_kib:
            for kib in SIZES_KIB:
                s = kib * 1024
                if n < s + 4096:
                    break
                if data[:4096] == data[s:s + 4096]:
                    size = s
                    print(f'\r  flash size {kib} KiB; reading a second copy to check')
                    break
        if size:
            copies = n // size
            # any two consecutive whole copies that agree
            for i in range(copies - 1):
                if data[i * size:(i + 1) * size] == data[(i + 1) * size:(i + 2) * size]:
                    print(f'\r  copies {i + 1} and {i + 2} agree ({size} bytes each)            ')
                    return bytearray(data[i * size:(i + 1) * size])
            if copies >= 4:
                die(4, 'four copies and no two consecutive ones agree: the serial link is unreliable')
        if n >= cap:
            die(4, f'no repeat found in {n} bytes')


# Rebuild stage
# The 56 bytes the dumper replaced are the start of the app's vector table.
# Every Creality klipper build holds each of them somewhere else as well:
#   SP and reset vector - the reset handler is
#       "cpsid i; r3 = SP; r2 = start; mov sp, r3; bx r2"
#     SP is a literal after it (ldr r3, [pc, #8]) or movw/movt (bed builds),
#     and the reset vector is the address of that routine
#   vectors 0x08-0x37   - the default handler, which the rest of the table repeats
# Returns (56 bytes, None) or (None, reason)
def _rebuild(img: bytes):

    def movw_imm(a, b):
        return ((a & 0xf) << 12) | (((a >> 10) & 1) << 11) | (((b >> 12) & 7) << 8) | (b & 0xff)

    app = bytes(img[APP_OFF:])
    # default handler: most common non-zero vector from 0x38 to 0x200
    count = {}
    for i in range(0x38, 0x200, 4):
        x = le32(app, i)
        if x:
            count[x] = count.get(x, 0) + 1
    handler = max(count, key=count.get) if count else 0
    if not count or count[handler] < 4:
        return None, 'no repeated default handler in the vector table'
    hits = 0
    sp = reset = 0
    i = app.find(b'\x72\xb6', 0x200)
    while i >= 0 and i + 28 <= len(app):
        if i % 2 == 0:
            k = -1
            for j in range(2, 26, 2):
                if app[i + j:i + j + 4] == b'\x9d\x46\x10\x47':
                    k = j
                    break
            if k >= 0:
                s = None
                if app[i + 2] == 0x02 and app[i + 3] == 0x4b:
                    lit = (i + 2 + 4 + 8) & ~3
                    if lit + 4 <= len(app):
                        s = le32(app, lit)
                else:
                    lo = hi = -1
                    for j in range(2, k - 2, 2):
                        a = app[i + j] | app[i + j + 1] << 8
                        b = app[i + j + 2] | app[i + j + 3] << 8
                        if (a & 0xfbf0) == 0xf240 and ((b >> 8) & 0xf) == 3:
                            lo = movw_imm(a, b)
                        if (a & 0xfbf0) == 0xf2c0 and ((b >> 8) & 0xf) == 3:
                            hi = movw_imm(a, b)
                    if lo >= 0 and hi >= 0:
                        s = hi << 16 | lo
                if s is not None:
                    hits += 1
                    sp = s
                    reset = APP_BASE + i + 1
        i = app.find(b'\x72\xb6', i + 1)
    if hits != 1:
        return None, f'found {hits} Klipper reset handlers, expected exactly 1'
    if (sp & 0xff000000) not in (0x20000000, 0x24000000):
        return None, f'implausible initial SP {sp:08x}'
    out = sp.to_bytes(4, 'little') + reset.to_bytes(4, 'little')
    out += handler.to_bytes(4, 'little') * ((STREAM_LEN - 8) // 4)
    return out, None


# Creality's file for this exact hw version and fw version, if present
def find_fw(fw_dir: str, name: str):
    root = Path(fw_dir)
    candidates = [root / name]
    if root.is_dir():
        candidates += [d / name for d in sorted(root.iterdir()) if not d.name.startswith('.')]
    for file in candidates:
        if file.is_file():
            return file, file.read_bytes()
    return None, None


def save(out_dir: str, name: str, data: bytes):
    file = Path(out_dir) / name
    try:
        file.write_bytes(data)
    except OSError as e:
        die(1, f'{file}: {e}')
    print(f'  wrote {file}')


# Is there an app version string (like mcu0_004_000) here?
def is_app_version(data: bytes):
    if len(data) < 12:
        return False
    for i in data[:12]:
        if i < 0x20 or i > 0x7e:
            return False
    return data[4] == 0x5f and data[8] == 0x5f


# Restore: load and check the file, before the chip is touched
# The file is a whole-flash image (from 0x08000000, as this tool saves them)
# or an app image (from 0x08003000, as Creality's files are).
# Returns the app part of the file
def load_restore_file(name: str):
    file = Path(name)
    if not file.is_file():
        die(1, f'File {name} is not exists')
    data = file.read_bytes()
    # the app's start in the file: 0x200 before its version string
    if len(data) >= APP_OFF + 0x20c and is_app_version(data[APP_OFF + 0x200:]):
        base = APP_OFF
    elif len(data) >= 0x20c and is_app_version(data[0x200:]):
        base = 0
    else:
        die(5, f'{name}: no app version string at 0x3200 (a whole-flash image) or 0x200 (an app image)')
    app = data[base:]
    if app[8:12] == STREAM_BIN[8:12]:
        die(5, f'{name} holds the dumper, not the original bytes (an -as-read image?): '
               'give a -flash image or your own rebuild')
    w = [le32(app, i) for i in range(0, STREAM_LEN, 4)]
    end = APP_BASE + len(app)
    bad = None
    if (w[0] & 3) or w[0] < 0x20000000 or w[0] > 0x20100000:
        bad = f'the SP {w[0]:08x} is not a word-aligned RAM address'
    else:
        for i in range(1, STREAM_LEN // 4):
            if i > 1 and w[i] == 0:
                continue    # reserved slots may be zero
            if not (w[i] & 1) or w[i] < APP_BASE or w[i] >= end:
                bad = f'vector {i} (+0x{i * 4:02x}) = {w[i]:08x} is not a Thumb address inside the app'
                break
    print(f'Restoring from {name} (app {app[0x200:0x20c].decode("latin")}, at its offset 0x{base:x})')
    print(f'  SP {w[0]:08x}, reset {w[1]:08x}, NMI {w[2]:08x}, HardFault {w[3]:08x}')
    if bad:
        die(5, f'{bad}: not a vector table this chip could start from; nothing written')
    return app


def open_port(port, baudrate=115200):
    ser = None
    try:
        ser = serial.Serial(port, baudrate=baudrate, timeout=0.02)
    except serial.SerialException as e:
        print(f'Error opening serial {port} with error {e}')
    return ser


# Write the app's first 56 bytes back from a file: for a chip left holding
# the dumper, its bytes rebuilt by other means
def restore(ser: serial.Serial, args, app: bytes, version: bytes, hw: str, fw: str):
    v = args.verbose
    file_fw = app[0x200:0x20c].decode('latin')
    if file_fw != fw:
        die(5, f"the file's app is {file_fw}, the chip's is {fw}: not this chip's image; nothing written")
    print(f'3. Writing back the {STREAM_LEN} bytes')
    _upload(ser, v, app[:STREAM_LEN])
    if _get_version(ser, v) != version:
        die(6, 'the version after restoring differs from before')
    print(f'4. Version matches ({hw}-{fw})')
    _app_start(ser, v)
    print('Done: the app is running again.')
    return 0


def dump(ser: serial.Serial, args, hw: str, fw: str, version: bytes):
    v = args.verbose
    dumper = bytearray(STREAM_BIN)
    dumper[0x30:0x34] = args.usart.to_bytes(4, 'little')
    if args.usart_style == 'e23':
        # GD32E23x: ldr r3, [r0, #0x1c] (status) and str r2, [r0, #0x28] (transmit data)
        dumper[0x24:0x26] = (0x6800 | (0x1c // 4) << 6 | 3).to_bytes(2, 'little')
        dumper[0x2a:0x2c] = (0x6000 | (0x28 // 4) << 6 | 2).to_bytes(2, 'little')
    if args.flash_kib:
        dumper[0x0e:0x10] = b'\xc0\x46'
        dumper[0x34:0x38] = args.flash_kib.to_bytes(4, 'little')
    print(f'3. Uploading the {STREAM_LEN}-byte dumper (USART {args.usart:08x}, '
          f'{"E23x" if args.usart_style == "e23" else "F30x"} registers, '
          f'flash size {"given" if args.flash_kib else "from the chip"})')
    _upload(ser, v, dumper)
    print('4. Starting it and reading the flash (about 46 s per copy for 512 KiB)')
    _app_start(ser, v)
    img = _capture(ser, v, args.flash_kib)
    if img[APP_OFF:APP_OFF + STREAM_LEN] != dumper:
        die(4, 'the dump does not hold the dumper at 0x08003000: misaligned stream')
    save(args.out, f'{hw}-{fw}-as-read.bin', img)

    print(f'5. Rebuilding the {STREAM_LEN} bytes the dumper replaced')
    orig, why = _rebuild(img)
    fw_name = f'{hw}-{fw}.bin'
    fw_path, fw_data = find_fw(args.fw_dir, fw_name)
    fw_rest_ok = (fw_data is not None and len(fw_data) > STREAM_LEN and APP_OFF + len(fw_data) <= len(img)
                  and fw_data[STREAM_LEN:] == img[APP_OFF + STREAM_LEN:APP_OFF + len(fw_data)])
    if orig is not None:
        print(f'  SP {le32(orig, 0):08x}, reset {le32(orig, 4):08x}, default handler {le32(orig, 8):08x}')
        if fw_rest_ok:
            agrees = fw_data[:STREAM_LEN] == orig
            print(f"  Creality's {fw_path} {'agrees with' if agrees else 'DISAGREES with'} the rebuild")
            if not agrees:
                die(5, 'rebuild and firmware file disagree; the dumper stays in the chip. Nothing restored.')
    elif fw_rest_ok:
        print(f'  rebuild failed ({why}); using {fw_path}, whose other bytes match the dump')
        orig = fw_data[:STREAM_LEN]
    else:
        die(5, f'cannot rebuild the original bytes ({why}) and no matching {fw_name} was found. '
               f'The dumper stays in the chip; the dump is in {args.out}.')
    img[APP_OFF:APP_OFF + STREAM_LEN] = orig
    save(args.out, f'{hw}-{fw}-flash.bin', img)
    if args.dump_only:
        print('--dump-only: the dumper stays in the chip.')
        return 0

    print(f'6. Resetting and writing the original {STREAM_LEN} bytes back')
    reset_chip(args.reset, v)
    _handshake(ser, v)
    _upload(ser, v, orig)
    if _get_version(ser, v) != version:
        die(6, 'the version after restoring differs from before')
    print(f'7. Version matches ({hw}-{fw})')
    _app_start(ser, v)
    print('Done: the app is running again.')
    return 0


def main(args):
    v = args.verbose
    app = None
    if args.restore:
        app = load_restore_file(args.restore)
    if not Path(args.out).is_dir():
        die(1, f'{args.out} is not a folder')
    if not args.no_busy_check:
        check_port_free(args.port)
    ser = open_port(args.port)
    if not ser:
        print(f'Cannot open port {args.port}')
        return 1
    try:
        try:
            print('1. Resetting the chip and handshaking with its bootloader')
            reset_chip(args.reset, v)
            _handshake(ser, v)
            version = _get_version(ser, v)
            hw = version[:12].decode('latin')
            fw = ''.join(chr(i) if 0x20 <= i <= 0x7e else '?' for i in version[13:25])
            ss = _get_sector_size(ser, v)
            print(f'2. Bootloader {hw}, app {fw}, sector size {ss} KiB')
            if fw[4] != '_' or fw[8] != '_':
                die(2, "the app is not valid ('_' missing at +0x204/+0x208): there is no app to keep, "
                       'and this dumper relies on its version string')
            if not hw.endswith('G32') and not args.force:
                die(2, f'bootloader {hw} has not been tested with this tool (only *_G32); '
                       '--force to try, with the right --usart/--usart-style')
            if app is not None:
                return restore(ser, args, app, version, hw, fw)
            return dump(ser, args, hw, fw, version)
        except serial.SerialTimeoutException:
            print(f'Timeout serial {ser.name}')
        except serial.SerialException as e:
            print(f'Exception! Port {args.port} with error {str(e)}')
    finally:
        ser.close()
    return 1


parser = argparse.ArgumentParser(description='Creality K1 GD32 flash dumper')
parser.add_argument('-v', '--verbose', action='store_true', help='Debug output')

parser.add_argument('-i', '--port', '--tty', type=str, default='/dev/ttyS7',
                    help='serial device (default /dev/ttyS7, the K1 mcu)')

parser.add_argument('-o', '--out', type=str, default='.', help='folder for the images (default .)')

parser.add_argument('-d', '--fw-dir', type=str, default='/usr/share/klipper/fw',
                    help="Creality's firmware folder, to check the rebuild against")

parser.add_argument('--usart', type=lambda x: int(x, 0), default=0x40004400,
                    help="the bootloader's USART base address (default 0x40004400, USART1)")
parser.add_argument('--usart-style', choices=['f1', 'e23'], default='f1',
                    help='USART registers: f1 for GD32F30x (default), e23 for GD32E23x (the bed mcu)')
parser.add_argument('--flash-kib', type=int, default=0,
                    help="flash size in KiB, for chips that don't keep it at 0x1FFFF7E0")
parser.add_argument('--reset', choices=['auto', 'script', 'none'], default='auto',
                    help='how to reset the chip: /usr/bin/mcu_reset.sh, or none (power-cycle it yourself)')

parser.add_argument('--force', action='store_true', help='Allow bootloaders other than *_G32')
parser.add_argument('--dump-only', action='store_true',
                    help='Stop after the rebuild and leave the dumper in the chip (not recommended)')
parser.add_argument('-r', '--restore', type=str, metavar='FILE',
                    help="Don't dump: write the app's first 56 bytes back from FILE")
parser.add_argument('--no-busy-check', action='store_true',
                    help='Skip the check that no other process has the port open (for tests)')
# General workflow:
# 1. reset, handshake
# 2. get version, get sector size
# 3. upload the 56-byte dumper over the app's first bytes
# 4. app start: the dumper streams the flash, read until two copies agree
# 5. rebuild the 56 original bytes from the rest of the dump
# 6. reset, handshake, upload the original bytes
# 7. get version (must be as before), app start

args = parser.parse_args()
if args.flash_kib and not 16 <= args.flash_kib <= 4096:
    parser.error('--flash-kib: 16 to 4096')
sys.exit(main(args))
