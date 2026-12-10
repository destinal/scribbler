#!/usr/bin/env python3
"""The emulator's side of "chip crashes made visible": tiny programs that crash a chip on purpose,
run on a qemu-system-arm build, and what the machine's properties `chip-fault` and `chip-ctl` and
the chip's log then say; and the GD32H737 ROM loader's `.partial` mark after a half-written flash.

usage: python3 -I tools/chip-fault/run_fault_tests.py QEMU_SYSTEM_ARM [TEST ...] [-v]

Tests (all by default):
  a  partial   a Creator 5 mainboard chip (GD32H737) whose HardFault vector points past the
               written part, and whose SysTick calls through a word of erased flash - the shape of
               the real case: lockup kind 2, UsageFault UNDEFINSTR, CFSR IACCVIOL, HFSR FORCED,
               stacked PC 0xfffffffe, 0xFFFF at the lockup PC; then a reset (QMP system_reset):
               the ring says host and after_lockup, the snapshot is kept, it locks up again
  b  stack     a stack overflow: the stack pointer where there is no memory, a fault; HardFault is
               taken without its frame (CFSR STKERR - a bus error: the model enforces no MPU, so
               not MSTKERR) and its handler's push faults: kind 2, PRECISERR, no frame
  b2 vtor      VTOR pointed where there is no memory, then a fault: the HardFault's vector cannot
               be read - kind 1 (a fault while taking HardFault), the vectors null
  c  empty     an erased flash: the vector table's words are 0xFFFFFFFF; it locks up at 0xfffffffe
  d  loop      a program that asks for a system reset (SYSRESETREQ) every 50 ms: reset_why=program,
               resets_20s climbing, the ring's entries program/chip
  e  causes    chip-ctl boot, off, on, QMP system_reset and the board's reset line: host, power,
               pin, with who asked
  f  rp2040    an RP2040 whose program's HardFault handler is erased: chip-fault (no reset ring)
  g  partial-mark  the H737 ROM loader (ST's USART protocol, as the printer's flashers speak it):
               half a program written, then the board's reset: the .partial mark stays (also
               after the loader's own 2 s keeping, after a Go, and in a new emulator); a whole
               program, then reset or Go: the mark goes
  h  creality  Creality's GD32F303 loader as mcu_util speaks it (docs/gd32-bootloader.md):
               nothing but 0x75 before the handshake; version, page size 02, 04 ignored; an
               upload of an odd length ending with the second of silence, kept in the chip's
               file; 02 fd: a second, then the program starts with SP + 8 and the loader's
               USART on; a bad chunk ends the upload; an upload cut off: new and old pages, the
               mark stays, and a reset starts that mix after 16 s without a handshake; 02 fd
               with no program that counts: 1f e0, and no start after 16 s.  Takes about a
               minute (three 16 s waits)
  i  creality-sim  a SIMULATED chip behind Creality's loader (no program runs: a model speaks by
               the dictionary of a firmware file, made up here): the loader sees the program the
               chip stands for.  No handshake (a chip no script of the printer speaks to, the
               Ender-5 Max's leveling chip): Klipper is not answered during the 16 s, then the
               chip starts by itself and answers; after a reset 00 ff says the file's version
               and 02 fd starts it; Klipper's "reset" command: the loader and its 16 s again; a
               file without '_' at 0x204: it waits for good, and 02 fd is 1f e0.  About a minute
  j  fast-restart  the same loader and a program that sends a K and asks for its own reset
               (SYSRESETREQ, as Klipper's FIRMWARE_RESTART does) 0.3 s later.  As the chip does it
               (the default): each K 16 s after the last.  With the machine's boot-fast=on (less
               faithful, the printer's setting fast_restart): the first K 16 s after power-on all
               the same, then one after each reset at once; a reset from outside (QMP) still has
               its whole window and its handshake.  Takes about a minute
  k  stm32f4   an emulated STM32F401 (stm32f4.c) runs a little script of register writes, waits and
               reads, the reads sent on USART1: the reset flags (power-on, then cleared by RMVF),
               DBGMCU's ID, the flash size word, port A's reset state and a pin driven, Klipper's
               clock set-up (crystal, PLL to 84 MHz, the switch), the flash controller (unlock,
               a 16 KiB sector erased - busy 250 ms - a word written and read back, locked
               again), ADC1's VREFINT; then
               it starts the independent watchdog and stops: 0.5 s later the chip resets by it
               (chip-fault: watchdog/chip; RCC_CSR: IWDGRSTF and PINRSTF at the next start)
  l  sim-line  a SIMULATED chip's line rate and clock, as chip-ctl says them: they come from the
               dictionary of the file the chip stands for (SERIAL_BAUD, CLOCK_FREQ).  The Ender-3 V3
               SE's mainboard (a whole chip, whose own program would set its clock): 72 MHz and its
               USART's divider 313 for 230400 (230032 baud), also after a reset - not the 8 MHz it
               starts on (30769 baud, as it once was); for 250000, 288.  One of Creality's F303s:
               60 MHz / 260 = 230769 baud, the processor at 120 MHz, as before.  A few seconds

No assembler is needed: the few Thumb instructions are encoded here (each one's assembly beside
it).  The emulators run as the launcher runs a chip's (-icount shift=3,sleep=on,align=on), their
lines on TCP connections to 127.0.0.1 that QEMU makes to this script (Linux, macOS, Windows
alike).  Exit status 0: every test passed.
"""
import json, mmap, os, shutil, socket, struct, subprocess, sys, tempfile, time, zlib

ICOUNT = ['-icount', 'shift=3,sleep=on,align=on']


# ---- a few Thumb instructions ----

class Img:
    """A flash image: halfwords and words at offsets from its start (`base` is its address)."""

    def __init__(self, base, size, fill=0xff):
        self.base, self.b = base, bytearray([fill]) * size

    def word(self, off, v):
        self.b[off:off + 4] = struct.pack('<I', v & 0xffffffff)

    def code(self, off, *halfwords):
        for i, h in enumerate(halfwords):
            self.b[off + 2 * i:off + 2 * i + 2] = struct.pack('<H', h)
        return off + 2 * len(halfwords)

    def ldr_lit(self, off, rd, lit_off):
        """ldr rd, [pc, #x] - the literal at lit_off (word aligned, after the instruction)"""
        pc = (off + 4) & ~3
        assert lit_off % 4 == 0 and 0 <= lit_off - pc < 1024
        return self.code(off, 0x4800 | rd << 8 | (lit_off - pc) // 4)

    def bytes(self, upto=None):
        return bytes(self.b[:upto])


def b_cond(cond, at, to):
    """b<cond> to (16-bit, cond 0xe = always: the 11-bit form)"""
    d = (to - (at + 4)) // 2
    if cond == 0xe:
        return 0xe000 | (d & 0x7ff)
    return 0xd000 | cond << 8 | (d & 0xff)


B_SELF = 0xe7fe         # b .
NOP = 0xbf00            # nop
UDF = 0xde00            # udf #0
BLX_R3 = 0x4798         # blx r3
LDR_R3_R0 = 0x6803      # ldr r3, [r0]
STR_R1_R0 = 0x6001      # str r1, [r0]
STR_R1_R0_4 = 0x6041    # str r1, [r0, #4]
STR_R1_R0_8 = 0x6081    # str r1, [r0, #8]
MOVS_R1_0 = 0x2100      # movs r1, #0
MOVS_R1_7 = 0x2107      # movs r1, #7
SUBS_R2_1 = 0x3a01      # subs r2, #1
PUSH_R4_LR = 0xb510     # push {r4, lr}

H7_FLASH = 0x08000000
H7_STACK = 0x24001000   # in its AXI SRAM


def img_partial():
    """(a): SysTick every 6000 cycles calls through the erased word at 0x08003000; HardFault's
    vector is 0x08004001, past the written part (0x200 bytes)"""
    m = Img(H7_FLASH, 0x200)
    m.word(0x00, H7_STACK)
    m.word(0x04, H7_FLASH + 0x101)          # reset
    m.word(0x08, H7_FLASH + 0x1f1)          # NMI (a b . that is there)
    m.word(0x0c, H7_FLASH + 0x4001)         # HardFault: erased flash
    for v in range(4, 15):
        m.word(4 * v, 0)
    m.word(0x3c, H7_FLASH + 0x121)          # SysTick
    # reset: SysTick LOAD = 5999, VAL = 0, CTRL = 7 (enable, interrupt, processor clock); then wait
    o = m.ldr_lit(0x100, 0, 0x180)          # ldr r0, =0xe000e010
    o = m.ldr_lit(o, 1, 0x184)              # ldr r1, =5999
    o = m.code(o, STR_R1_R0_4, MOVS_R1_0, STR_R1_R0_8, MOVS_R1_7, STR_R1_R0, B_SELF)
    # SysTick: a call through a function pointer read from erased flash
    o = m.ldr_lit(0x120, 0, 0x188)          # ldr r0, =0x08003000
    m.code(o, LDR_R3_R0, BLX_R3, B_SELF)
    m.word(0x180, 0xe000e010)
    m.word(0x184, 5999)
    m.word(0x188, H7_FLASH + 0x3000)
    m.code(0x1f0, B_SELF)
    return m.bytes()


def img_stack():
    """(b): a stack overflow - its stack pointer where there is no memory (between the H737's DTCM
    and AXI SRAM); udf: HardFault is taken without its frame (STKERR), and its handler, as a C
    function's, pushes onto that stack"""
    m = Img(H7_FLASH, 0x200)
    m.word(0x00, 0x23000000)
    m.word(0x04, H7_FLASH + 0x101)
    m.word(0x08, H7_FLASH + 0x1f1)
    m.word(0x0c, H7_FLASH + 0x1e1)          # HardFault
    m.code(0x100, UDF, B_SELF)
    m.code(0x1e0, PUSH_R4_LR, B_SELF)
    m.code(0x1f0, B_SELF)
    return m.bytes()


def img_vtor():
    """(b2): the program points VTOR where there is no memory, then faults: the HardFault's vector
    cannot be read - a fault while taking an exception (lockup kind 1)"""
    m = Img(H7_FLASH, 0x200)
    m.word(0x00, H7_STACK)
    m.word(0x04, H7_FLASH + 0x101)
    m.word(0x08, H7_FLASH + 0x1f1)
    m.word(0x0c, H7_FLASH + 0x1f1)
    o = m.ldr_lit(0x100, 0, 0x180)          # ldr r0, =0xe000ed08 (VTOR)
    o = m.ldr_lit(o, 1, 0x184)              # ldr r1, =0x23000000
    m.code(o, STR_R1_R0, UDF, B_SELF)
    m.word(0x180, 0xe000ed08)
    m.word(0x184, 0x23000000)
    m.code(0x1f0, B_SELF)
    return m.bytes()


def img_empty():
    """(c): an erased flash"""
    return Img(H7_FLASH, 0x400).bytes()


def img_loop(n=3125000):
    """(d): 50 ms of chip time (two instructions an iteration, 8 ns each at icount shift 3), then
    AIRCR = 0x05fa0004 (SYSRESETREQ)"""
    m = Img(H7_FLASH, 0x200)
    m.word(0x00, H7_STACK)
    m.word(0x04, H7_FLASH + 0x101)
    m.word(0x08, H7_FLASH + 0x1f1)
    m.word(0x0c, H7_FLASH + 0x1f1)
    o = m.ldr_lit(0x100, 2, 0x180)          # ldr r2, =n
    loop = o
    o = m.code(o, SUBS_R2_1)                # 1: subs r2, #1
    o = m.code(o, b_cond(0x1, o, loop))     #    bne 1b
    o = m.ldr_lit(o, 0, 0x184)              # ldr r0, =0xe000ed0c
    o = m.ldr_lit(o, 1, 0x188)              # ldr r1, =0x05fa0004
    m.code(o, STR_R1_R0, B_SELF)
    m.word(0x180, n)
    m.word(0x184, 0xe000ed0c)
    m.word(0x188, 0x05fa0004)
    m.code(0x1f0, B_SELF)
    return m.bytes()


def img_idle():
    """(e): b ."""
    m = Img(H7_FLASH, 0x200)
    m.word(0x00, H7_STACK)
    m.word(0x04, H7_FLASH + 0x101)
    m.word(0x08, H7_FLASH + 0x1f1)
    m.word(0x0c, H7_FLASH + 0x1f1)
    m.code(0x100, B_SELF)
    m.code(0x1f0, B_SELF)
    return m.bytes()


def img_whole(size=0x2000, handler=0x1800):
    """(g): a program of `size` bytes whose HardFault handler lies at `handler` (past half of it);
    the code between is nops, so no part of it is erased"""
    m = Img(H7_FLASH, size)
    m.word(0x00, H7_STACK)
    m.word(0x04, H7_FLASH + 0x101)
    m.word(0x08, H7_FLASH + 0x101)
    m.word(0x0c, H7_FLASH + handler + 1)
    for v in range(4, 16):
        m.word(4 * v, 0)
    for off in range(0x100, size, 2):
        m.code(off, NOP)
    m.code(0x100, B_SELF)
    m.code(handler, B_SELF)
    return m.bytes()


def crc32_mpeg2(data):
    crc = 0xffffffff
    for byte in data:
        crc ^= byte << 24
        for _ in range(8):
            crc = (crc << 1) ^ 0x04c11db7 if crc & 0x80000000 else crc << 1
            crc &= 0xffffffff
    return crc


def img_rp2040():
    """(f): boot2 that vectors into the program at 0x10000100; the program's HardFault vector is
    erased flash; its reset runs udf (on ARMv6-M a HardFault at once)"""
    base = 0x10000000
    m = Img(base, 0x200)
    # boot2: ldr r0,=0x10000100; ldr r1,=0xe000ed08; str r0,[r1]; ldm r0,{r0,r1}; msr msp,r0; bx r1
    o = m.ldr_lit(0, 0, 0x20)
    o = m.ldr_lit(o, 1, 0x24)
    o = m.code(o, 0x6008, 0xc803, 0xf380, 0x8808, 0x4708)
    m.word(0x20, base + 0x100)
    m.word(0x24, 0xe000ed08)
    boot2 = bytes(m.b[:252])
    m.word(252, crc32_mpeg2(boot2))
    m.word(0x100, 0x20001000)
    m.word(0x104, base + 0x141)
    m.word(0x108, base + 0x1f1)
    m.word(0x10c, base + 0x4001)            # HardFault: erased
    m.code(0x140, UDF, B_SELF)
    m.code(0x1f0, B_SELF)
    return m.bytes()


# ---- an emulator ----

def listener():
    l = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    l.bind(('127.0.0.1', 0))
    l.listen(1)
    l.settimeout(0.1)
    return l


class Emu:
    def __init__(self, qemu, tmp, desc, fw, world=False, flash=None, name='emu', machine_extra='', sim=False):
        self.tmp, self.name = tmp, name
        desc_path = os.path.join(tmp, 'desc.json')
        with open(desc_path, 'w') as f:
            json.dump(desc, f)
        fw_path = os.path.join(tmp, name + '-fw.bin')
        if isinstance(fw, str):
            fw_path = fw
        else:
            with open(fw_path, 'wb') as f:
                f.write(fw)
        machine = 'printer-boards,desc=' + desc_path
        self.world = os.path.join(tmp, 'world') if world else None
        if self.world:
            machine += ',world=' + self.world
        if flash:
            machine += ',boot-flash=' + flash
        machine += machine_extra
        if sim:
            # a simulated chip: the file is read for its dictionary and not run (QEMU's options: a "," in a path is doubled)
            machine += ',sim=' + fw_path.replace(',', ',,')
        lq, ls = listener(), listener()
        args = [qemu] + ICOUNT + ['-M', machine] + ([] if sim else ['-kernel', fw_path]) + [
            '-display', 'none', '-nodefaults',
            '-qmp', 'tcp:127.0.0.1:%d' % lq.getsockname()[1],
            '-chardev', 'socket,id=s0,host=127.0.0.1,port=%d,nodelay=on' % ls.getsockname()[1],
            '-serial', 'chardev:s0']
        self.err_path = os.path.join(tmp, name + '.err')
        self.err = open(self.err_path, 'w')
        self.p = subprocess.Popen(args, stdout=self.err, stderr=subprocess.STDOUT)
        try:
            self.q = self._accept(lq)
            self.s = self._accept(ls)
        except BaseException:
            self.close()
            raise
        finally:
            lq.close()
            ls.close()
        self.q.settimeout(10)
        self.s.settimeout(0.05)
        self.qbuf = b''
        self._qmp_line()                     # the greeting
        self.qmp('qmp_capabilities')
        self.lines = None

    def _accept(self, l):
        end = time.time() + 15
        while True:
            try:
                c, _ = l.accept()
                c.setblocking(True)
                c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                return c
            except socket.timeout:
                if time.time() > end or self.p.poll() is not None:
                    raise RuntimeError('the emulator did not start: ' + self.log())

    def _qmp_line(self):
        while b'\n' not in self.qbuf:
            b = self.q.recv(65536)
            if not b:
                raise RuntimeError('the emulator closed its QMP line: ' + self.log())
            self.qbuf += b
        line, self.qbuf = self.qbuf.split(b'\n', 1)
        return json.loads(line)

    def qmp(self, cmd, **args):
        self.q.sendall(json.dumps({'execute': cmd, 'arguments': args} if args else {'execute': cmd}).encode() + b'\n')
        while True:
            r = self._qmp_line()
            if 'return' in r:
                return r['return']
            if 'error' in r:
                raise RuntimeError('%s: %s' % (cmd, r['error'].get('desc')))

    def prop(self, name):
        return self.qmp('qom-get', path='/machine', property=name)

    def ctl(self):
        """chip-ctl as a dict of its key=value words"""
        return dict(w.split('=', 1) for w in self.prop('chip-ctl').split() if '=' in w)

    def fault(self):
        return json.loads(self.prop('chip-fault'))

    def ctl_set(self, what):
        self.qmp('qom-set', path='/machine', property='chip-ctl', value=what)

    def send(self, data):
        self.s.sendall(data)

    def recv(self, n, timeout=5.0):
        got, end = b'', time.time() + timeout
        while len(got) < n and time.time() < end:
            try:
                b = self.s.recv(n - len(got))
            except socket.timeout:
                continue
            if not b:
                break
            got += b
        return got

    def drain(self):
        try:
            while self.s.recv(4096):
                pass
        except socket.timeout:
            pass

    # the board's lines (ChipLines, ../misc/scribbler_chip_lines.h): boot0, nrst_low, pulses, supply_off, supply_cycles
    def _lines(self):
        if self.lines is None:
            self._lf = open(self.world + '.lines', 'r+b')
            self.lines = mmap.mmap(self._lf.fileno(), 20)
        return self.lines

    def line_set(self, field, v):
        i = ['boot0', 'nrst_low', 'pulses', 'supply_off', 'supply_cycles'].index(field)
        self._lines()[4 * i:4 * i + 4] = struct.pack('<I', v)

    def line_get(self, field):
        i = ['boot0', 'nrst_low', 'pulses', 'supply_off', 'supply_cycles'].index(field)
        return struct.unpack('<I', self._lines()[4 * i:4 * i + 4])[0]

    def pulse(self, boot0=None):
        """the board's reset pulse (with BOOT0 at `boot0`, when given): the chip looks every 20 ms"""
        if boot0 is not None:
            self.line_set('boot0', boot0)
        self.line_set('pulses', self.line_get('pulses') + 1)
        time.sleep(0.3)

    def log(self):
        try:
            self.err.flush()
            with open(self.err_path, errors='replace') as f:
                return f.read()
        except OSError:
            return ''

    def close(self):
        if self.p.poll() is None:
            self.p.kill()
        self.p.wait()
        if self.lines is not None:
            self.lines.close()
            self._lf.close()
            self.lines = None
        for c in ('q', 's'):
            if hasattr(self, c):
                getattr(self, c).close()
        self.err.close()


H737 = {'name': 'chip-fault-h737', 'kinematics': 'corexy', 'mcus': [{'name': 'mcu', 'family': 'gd32h737', 'board': 'creator5'}]}
RP2040 = {'name': 'chip-fault-rp2040', 'kinematics': 'corexy', 'mcus': [{'name': 'eddy', 'family': 'rp2040'}]}


def wait_for(fn, timeout=5.0):
    end = time.time() + timeout
    while True:
        v = fn()
        if v or time.time() > end:
            return v
        time.sleep(0.05)


class Check:
    def __init__(self, name, verbose):
        self.name, self.verbose, self.fails = name, verbose, []

    def eq(self, what, got, want):
        if got != want:
            self.fails.append('%s: %r, expected %r' % (what, got, want))
        elif self.verbose:
            print('  ok %s = %r' % (what, got))

    def true(self, what, cond, shown=None):
        if not cond:
            self.fails.append('%s%s' % (what, '' if shown is None else ': %r' % (shown,)))
        elif self.verbose:
            print('  ok %s' % what)


def h(v):
    return None if v is None else '0x%x' % v


# ---- the tests ----

def t_partial(qemu, tmp, c):
    e = Emu(qemu, tmp, H737, img_partial(), world=True)
    try:
        f = wait_for(lambda: (lambda f: f if f['dead'] else None)(e.fault()))
        c.true('dead', f is not None)
        f = e.fault()
        l = f.get('lockup', {})
        c.eq('lockups', f['lockups'], 1)
        c.eq('kind', l.get('kind'), 2)
        c.eq('exc', l.get('exc'), 6)
        c.eq('cause', l.get('cause'), 'UNDEFINSTR')
        c.eq('pc', h(l.get('pc')), '0x8004000')
        c.eq('pc_half', h(l.get('pc_half')), '0xffff')
        c.eq('active', l.get('active'), 3)
        c.eq('cfsr', h(l.get('cfsr')), '0x1')
        c.true('hfsr FORCED', (l.get('hfsr') or 0) & 0x40000000, h(l.get('hfsr')))
        c.eq('vtor', h(l.get('vtor')), '0x8000000')
        c.eq('vec_hardfault', h(l.get('vec_hardfault')), '0x8004001')
        c.eq('vec_active', h(l.get('vec_active')), '0x8004001')
        c.eq('vec_reset', h(l.get('vec_reset')), '0x8000101')
        c.eq('vec_sp', h(l.get('vec_sp')), h(H7_STACK))
        fr = l.get('frame') or {}
        c.eq('frame pc', h(fr.get('pc')), '0xfffffffe')
        c.eq('frame xpsr exception (SysTick)', (fr.get('xpsr') or 0) & 0x1ff, 15)
        c.eq('frame r3', h(fr.get('r3')), '0xffffffff')
        c.eq('frame lr (after the blx)', h(fr.get('lr')), '0x8000127')
        ctl = e.ctl()
        c.eq('chip-ctl dead', ctl.get('dead'), 'lockup')
        c.eq('chip-ctl pc', ctl.get('pc'), '0x8004000')
        c.eq('chip-ctl fault', ctl.get('fault'), '1')
        c.eq('chip-ctl reset_why', ctl.get('reset_why'), 'start')
        c.eq('chip-ctl resets_20s', ctl.get('resets_20s'), '1')
        c.eq('ring', [(r['why'], r['by'], r['after_lockup']) for r in f['resets']], [('start', 'host', False)])
        c.eq('resets_total', f['resets_total'], 1)
        log = e.log()
        c.true('log: the lockup line', 'locked up at PC 0x08004000: a fault inside its HardFault handler; the instruction there is erased flash (0xFFFF)' in log, log[-600:])
        c.true('log: the registers', '(UsageFault UNDEFINSTR; CFSR 0x00000001 HFSR 0x40000000; the first fault at 0xfffffffe)' in log, log[-600:])
        # a reset: the program runs again and locks up again; the ring says who reset it, and that it was dead
        e.qmp('system_reset')
        f = wait_for(lambda: (lambda f: f if f['lockups'] == 2 else None)(e.fault()))
        c.true('locked up again after the reset', f is not None)
        f = e.fault()
        c.eq('ring after reset', [(r['why'], r['by'], r['after_lockup']) for r in f['resets']],
             [('start', 'host', False), ('host', 'host', True)])
        c.eq('chip-ctl resets', e.ctl().get('resets'), '2')
        c.eq('resets_total', f['resets_total'], 2)
        c.true('lockup time after the reset', f['lockup']['chip_ms'] >= f['resets'][1]['chip_ms'], f)
    finally:
        e.close()


def t_stack(qemu, tmp, c):
    e = Emu(qemu, tmp, H737, img_stack(), world=True)
    try:
        f = wait_for(lambda: (lambda f: f if f['dead'] else None)(e.fault()))
        c.true('dead', f is not None)
        f = e.fault()
        l = f.get('lockup', {})
        c.eq('kind', l.get('kind'), 2)
        c.eq('exc', l.get('exc'), 5)
        c.eq('cause', l.get('cause'), 'PRECISERR')
        c.eq('pc (the push)', h(l.get('pc')), '0x80001e0')
        cfsr = l.get('cfsr') or 0
        c.true('cfsr STKERR (the HardFault taken without its frame)', cfsr & 0x1000, h(cfsr))
        c.true('cfsr UNDEFINSTR (the first fault)', cfsr & 0x10000, h(cfsr))
        c.true('cfsr PRECISERR + BFARVALID', cfsr & 0x8200 == 0x8200, h(cfsr))
        c.true('bfar below sp', 0x20010000 <= (l.get('bfar') or 0) < 0x23000000, h(l.get('bfar')))
        c.eq('frame', l.get('frame', 'absent'), None)
        c.true('sp outside memory', 0x20010000 <= (l.get('sp') or 0) < 0x24000000, h(l.get('sp')))
        log = e.log()
        c.true('log: the stack', 'points where there is no memory' in log, log[-600:])
    finally:
        e.close()


def t_vtor(qemu, tmp, c):
    e = Emu(qemu, tmp, H737, img_vtor(), world=True)
    try:
        f = wait_for(lambda: (lambda f: f if f['dead'] else None)(e.fault()))
        c.true('dead', f is not None)
        f = e.fault()
        l = f.get('lockup', {})
        c.eq('kind', l.get('kind'), 1)
        c.eq('exc', l.get('exc'), 3)
        c.eq('taking', l.get('taking'), 3)
        c.eq('cause', l.get('cause'), None)
        c.eq('vtor', h(l.get('vtor')), '0x23000000')
        c.eq('vectors not readable', [l.get(k, 'absent') for k in ('vec_sp', 'vec_reset', 'vec_hardfault')], [None] * 3)
        c.true('frame readable', isinstance(l.get('frame'), dict), l.get('frame'))
        c.eq('frame pc (the udf)', h((l.get('frame') or {}).get('pc')), '0x8000106')
        log = e.log()
        c.true('log: kind 1', 'a fault while it was taking HardFault' in log, log[-600:])
    finally:
        e.close()


def t_empty(qemu, tmp, c):
    e = Emu(qemu, tmp, H737, img_empty(), world=True)
    try:
        f = wait_for(lambda: (lambda f: f if f['dead'] else None)(e.fault()))
        c.true('dead', f is not None)
        l = e.fault().get('lockup', {})
        c.eq('vec_sp', h(l.get('vec_sp')), '0xffffffff')
        c.eq('vec_reset', h(l.get('vec_reset')), '0xffffffff')
        c.eq('vec_hardfault', h(l.get('vec_hardfault')), '0xffffffff')
        c.eq('kind', l.get('kind'), 2)
        c.eq('cause', l.get('cause'), 'IACCVIOL')
        c.eq('pc', h(l.get('pc')), '0xfffffffe')
        c.eq('pc_half (nothing there)', l.get('pc_half', 'absent'), None)
    finally:
        e.close()


def t_loop(qemu, tmp, c):
    e = Emu(qemu, tmp, H737, img_loop(), world=True)
    try:
        ok = wait_for(lambda: int(e.ctl().get('resets_20s', 0)) >= 4, timeout=10)
        c.true('resets_20s reaches 4', ok, e.ctl())
        n1 = int(e.ctl()['resets'])
        time.sleep(0.5)
        ctl = e.ctl()
        c.true('resets climbing', int(ctl['resets']) > n1, (n1, ctl.get('resets')))
        c.eq('reset_why', ctl.get('reset_why'), 'program')
        f = e.fault()
        c.eq('dead', f['dead'], False)
        c.eq('no lockup', 'lockup' in f, False)
        c.true('ring at most 16', len(f['resets']) <= 16, len(f['resets']))
        c.true('ring: program/chip after the start',
               all((r['why'], r['by']) == ('program', 'chip') for r in f['resets'] if r['why'] != 'start'), f['resets'])
        gaps = [b['chip_ms'] - a['chip_ms'] for a, b in zip(f['resets'], f['resets'][1:]) if b['why'] == 'program']
        c.true('about 50 ms between resets (chip time)', gaps and all(40 <= g <= 70 for g in gaps[1:]), gaps)
        c.true('resets_total = chip-ctl resets', f['resets_total'] >= int(ctl['resets']), (f['resets_total'], ctl['resets']))
    finally:
        e.close()


def t_causes(qemu, tmp, c):
    e = Emu(qemu, tmp, H737, img_idle(), world=True)
    try:
        def last():
            r = e.fault()['resets'][-1]
            return (r['why'], r['by'])
        time.sleep(0.2)
        e.ctl_set('boot')
        c.true('boot: the ROM loader', wait_for(lambda: e.ctl().get('loader') == 'rom'), e.ctl())
        c.eq('boot', last(), ('host', 'host'))
        e.qmp('system_reset')
        c.true('system_reset: out of the loader', wait_for(lambda: e.ctl().get('loader') == 'none'), e.ctl())
        c.eq('system_reset', last(), ('host', 'host'))
        e.ctl_set('off')
        c.true('off', wait_for(lambda: e.ctl().get('power') == 'off'), e.ctl())
        c.eq('off', last(), ('power', 'host'))
        e.ctl_set('on')
        c.true('on', wait_for(lambda: e.ctl().get('power') == 'on'), e.ctl())
        c.eq('on', last(), ('power', 'host'))
        n = int(e.ctl()['resets'])
        e.pulse()
        c.true('the board\'s reset pulse', wait_for(lambda: int(e.ctl()['resets']) > n), e.ctl())
        c.eq('pulse', last(), ('pin', 'board'))
        ctl, f = e.ctl(), e.fault()
        c.eq('reset_why', ctl.get('reset_why'), 'pin')
        c.eq('resets_total = resets', f['resets_total'], int(ctl['resets']))
        c.eq('ring', [r['why'] for r in f['resets']], ['start', 'host', 'host', 'power', 'power', 'pin'])
        c.true('no fault=', 'fault' not in ctl and 'dead' not in ctl, ctl)
    finally:
        e.close()


def t_rp2040(qemu, tmp, c):
    e = Emu(qemu, tmp, RP2040, img_rp2040())
    try:
        f = wait_for(lambda: (lambda f: f if f['dead'] else None)(e.fault()))
        c.true('dead', f is not None, e.log()[-600:])
        f = e.fault()
        l = f.get('lockup', {})
        c.eq('kind', l.get('kind'), 2)
        c.eq('pc_half', h(l.get('pc_half')), '0xffff')
        c.eq('pc', h(l.get('pc')), '0x10004000')
        c.eq('cfsr (ARMv6-M has none)', l.get('cfsr', 'absent'), None)
        c.eq('hfsr', l.get('hfsr', 'absent'), None)
        c.eq('vtor', h(l.get('vtor')), '0x10000100')
        c.eq('vec_hardfault', h(l.get('vec_hardfault')), '0x10004001')
        c.eq('no reset ring', ('resets' in f, 'resets_total' in f), (False, False))
        try:
            e.prop('chip-ctl')
            c.true('no chip-ctl on an RP2040', False)
        except RuntimeError:
            pass
    finally:
        e.close()


# ST's USART boot loader protocol (AN3155), as the printers' flashers speak it to the H737's ROM loader
class Isp:
    def __init__(self, e):
        self.e = e

    def ack(self, what):
        b = self.e.recv(1)
        if b != b'\x79':
            raise RuntimeError('ROM loader: %s: %r, not ACK' % (what, b))

    def sync(self):
        self.e.drain()
        self.e.send(b'\x7f')
        self.ack('sync')

    def cmd(self, code):
        self.e.send(bytes([code, code ^ 0xff]))
        self.ack('command %02x' % code)

    def addr(self, a):
        b = struct.pack('>I', a)
        self.e.send(b + bytes([b[0] ^ b[1] ^ b[2] ^ b[3]]))
        self.ack('address %08x' % a)

    def erase_all(self):
        self.cmd(0x44)
        self.e.send(b'\xff\xff\x00')
        self.ack('mass erase')

    def write(self, a, data):
        for off in range(0, len(data), 256):
            chunk = data[off:off + 256]
            self.cmd(0x31)
            self.addr(a + off)
            x = len(chunk) - 1
            for b in chunk:
                x ^= b
            self.e.send(bytes([len(chunk) - 1]) + chunk + bytes([x]))
            self.ack('write %08x' % (a + off))

    def go(self, a):
        self.cmd(0x21)
        self.addr(a)


def t_partial_mark(qemu, tmp, c):
    whole = img_whole()
    half = whole[:0x1000]                       # the HardFault handler (0x1800) not written
    flash = os.path.join(tmp, 'mcu.bin')
    mark = flash + '.partial'
    with open(flash, 'wb') as f:
        f.write(whole)

    def file_is(data):
        with open(flash, 'rb') as f:
            return f.read() == data

    def into_loader(e):
        e.pulse(boot0=1)
        if not wait_for(lambda: e.ctl().get('loader') == 'rom'):
            raise RuntimeError('not in the ROM loader: %s' % e.ctl())
        isp = Isp(e)
        isp.sync()
        isp.erase_all()
        return isp

    e = Emu(qemu, tmp, H737, flash, world=True, flash=flash, name='g1')
    try:
        # 1. half a program, then the board's reset (BOOT0 low): the mark stays, the log says why
        isp = into_loader(e)
        isp.write(H7_FLASH, half)
        e.pulse(boot0=0)
        c.true('1: the flash file is the half', wait_for(lambda: file_is(half)))
        c.true('1: .partial after half + reset', os.path.exists(mark))
        c.true('1: the log says why', 'left with the program incomplete: the HardFault handler at 0x08001801 is in erased flash; the .partial mark stays' in e.log(), e.log()[-800:])
        # 2. the whole program, then the board's reset: the mark goes
        isp = into_loader(e)
        isp.write(H7_FLASH, whole)
        e.pulse(boot0=0)
        c.true('2: the flash file is the whole', wait_for(lambda: file_is(whole)))
        c.true('2: no .partial after whole + reset', wait_for(lambda: not os.path.exists(mark)))
        # 3. half, the loader's own keeping 2 s later (the mark made), then the reset: it stays (the bug's path)
        isp = into_loader(e)
        isp.write(H7_FLASH, half)
        time.sleep(3)
        c.true('3: .partial from the 2 s keeping', os.path.exists(mark))
        e.pulse(boot0=0)
        time.sleep(0.3)
        c.true('3: .partial kept after the reset', os.path.exists(mark))
        # 4. half, then Go: the mark stays, the ring has the Go
        isp = into_loader(e)
        isp.write(H7_FLASH, half)
        isp.go(H7_FLASH)
        time.sleep(0.3)
        c.true('4: .partial after half + Go', os.path.exists(mark))
        f = e.fault()
        c.eq('4: the Go in the ring', (f['resets'][-1]['why'], f['resets'][-1]['by']), ('loader', 'chip'))
        c.true('4: the Go is not a chip reset', f['resets_total'] < len([r for r in f['resets']]) + 16, f)
    finally:
        e.close()
    # 5. a new emulator on the half program with the mark an earlier run left: the board's reset keeps it
    e = Emu(qemu, tmp, H737, flash, world=True, flash=flash, name='g2')
    try:
        c.true('5: the file is still the half', file_is(half))
        e.pulse(boot0=0)
        c.true('5: .partial kept after a reset in a new run', os.path.exists(mark))
        # 6. the whole program and Go: the mark goes
        isp = into_loader(e)
        isp.write(H7_FLASH, whole)
        isp.go(H7_FLASH)
        c.true('6: no .partial after whole + Go', wait_for(lambda: not os.path.exists(mark)))
        c.true('6: the flash file is the whole', wait_for(lambda: file_is(whole)))
    finally:
        e.close()


# ---- Creality's loader (gd32f303.c, chip_loaders.c.inc CrLoader) ----

GD32 = {'name': 'loader-gd32', 'kinematics': 'corexy', 'mcus': [{'name': 'mcu', 'family': 'gd32f303'}]}
CR_APP = 0x08003000
CR_OK, CR_BAD, CR_DONE = b'\x75\x8a', b'\x1f\xe0', b'\x20\xdf'


def img_cr_app(version):
    """(h): a program behind Creality's loader (linked at 0x08003000, its version at 0x200): it sends
    its stack pointer as it found it (4 bytes, little-endian) and a 'K' on USART1, whose
    registers it does not set up - the loader left it on at 115 200 - and stops.  Before each
    byte it waits for the data register to be free (TBE), as a program that sends without
    interrupts must: a byte written sooner replaces the one still there (gd32f303.c)"""
    m = Img(CR_APP, 0x1400)
    seed = sum(version.encode())
    m.b[0x300:] = bytes((i * 7 + seed) & 0xff for i in range(0x1400 - 0x300))     # (the rest: this program's own bytes)
    m.word(0x00, 0x20010000)
    m.word(0x04, CR_APP + 0x101)
    for v in range(2, 16):
        m.word(4 * v, CR_APP + 0x1f1)
    o = m.code(0x100, 0x4668)               # mov r0, sp
    o = m.ldr_lit(o, 1, 0x180)              # ldr r1, =0x40004404 (USART1's DATA)
    o = m.code(o, 0x1f0b)                   # subs r3, r1, #4 (USART1's STAT)
    for i in range(4):
        o = m.code(o, 0x681a, 0x0612, 0xd5fc)   # ldr r2, [r3]; lsls r2, r2, #24; bpl (back to the ldr): TBE
        o = m.code(o, 0x7008)               # strb r0, [r1]
        if i < 3:
            o = m.code(o, 0x0a00)           # lsrs r0, r0, #8
    o = m.code(o, 0x681a, 0x0612, 0xd5fc)
    m.code(o, 0x204b, 0x7008, B_SELF)       # movs r0, #'K'; strb r0, [r1]; b .
    m.word(0x180, 0x40004404)
    m.code(0x1f0, B_SELF)
    m.b[0x200:0x20c] = version.encode()
    return m.bytes()


def cr_frame(data):
    return bytes(data) + bytes([0xff - (sum(data) & 0xff)])


def t_creality(qemu, tmp, c):
    old, new = img_cr_app('mcu0_004_000'), img_cr_app('mcu0_005_000')
    flash = os.path.join(tmp, 'mcu.bin')
    mark = flash + '.partial'
    fw = os.path.join(tmp, 'mcu0_120_G32-mcu0_004_000.bin')
    with open(fw, 'wb') as f:
        f.write(old)
    e = Emu(qemu, tmp, GD32, fw, flash=flash, machine_extra=',bootloader=on,boot-hw=mcu0_120_G32')
    try:
        def ask(data, n, timeout=3.0):
            e.send(data)
            return e.recv(n, timeout)

        def upload(prog, length=None, chunks=None):
            """01 fe, the length, the chunks (2048 bytes each, the last one shorter): the answers"""
            said = [ask(b'\x01\xfe', 2)]
            said.append(ask(cr_frame(struct.pack('<I', len(prog) if length is None else length)), 2))
            for i in range(0, len(prog), 2048)[:chunks]:
                part = prog[i:i + 2048]
                said.append(ask(cr_frame(part), 2, 4.0))
            return said

        c.eq('the loader runs from the start', e.ctl().get('loader'), 'listening')
        c.eq('before the handshake 00 ff is dropped', ask(b'\x00\xff', 1, 0.5), b'')
        c.eq('the handshake: 75', ask(b'\x75', 1), b'\x75')
        v = b'mcu0_120_G32-mcu0_004_000'
        c.eq('00 ff: the loader\'s ID and the program\'s 12 bytes', ask(b'\x00\xff', 26), cr_frame(v))
        c.eq('03 fc: 02 (2 KiB)', ask(b'\x03\xfc', 2), b'\x02\xfd')
        c.eq('04 fb: ignored', ask(b'\x04\xfb', 1, 0.5), b'')
        c.eq('nothing from the program yet', e.recv(1, 0.3), b'')

        # an upload of an odd length: the last chunk ends with a second of silence
        prog = new + b'\x55'
        t = time.time()
        said = upload(prog)
        c.eq('upload: 01 fe, the length, two whole chunks', said[:4], [CR_OK] * 4)
        c.eq('upload: the short last chunk ends with the silence: 20 df', said[4:], [CR_DONE])
        c.true('... about a second after its last byte', 0.7 < time.time() - t < 3.0, time.time() - t)
        with open(flash, 'rb') as f:
            kept = f.read()
        c.true('kept in the chip\'s file (the odd last byte not written)', kept[:len(new)] == new and len(kept) >= len(new), len(kept))
        c.true('the mark is gone', not os.path.exists(mark))
        c.eq('00 ff: the new program\'s version', ask(b'\x00\xff', 26), cr_frame(b'mcu0_120_G32-mcu0_005_000'))

        # 02 fd: 75 8a, a second later the program: SP + 8, the USART left on
        t = time.time()
        c.eq('02 fd: 75 8a', ask(b'\x02\xfd', 2), CR_OK)
        out = e.recv(5, 5.0)
        c.eq('the program: SP = its vector + 8, and a K', out, struct.pack('<I', 0x20010008) + b'K')
        c.true('... about a second after the answer', 0.7 < time.time() - t < 4.0, time.time() - t)
        c.eq('the loader is gone', e.ctl().get('loader'), 'none')

        # a reset: the loader again; a bad chunk ends the upload; then an upload cut off after its first chunk
        e.qmp('system_reset')
        c.true('after a reset: the loader', wait_for(lambda: e.ctl().get('loader') == 'listening'), e.ctl())
        e.drain()
        c.eq('handshake', ask(b'\x75', 1), b'\x75')
        bad = bytearray(cr_frame(new[:2048].ljust(2048, b'\xff')))
        bad[-1] ^= 0xff
        c.eq('a bad chunk: 1f e0', [ask(b'\x01\xfe', 2), ask(cr_frame(struct.pack('<I', 4096)), 2), ask(bytes(bad), 2)], [CR_OK, CR_OK, CR_BAD])
        c.eq('and commands again', ask(b'\x03\xfc', 2), b'\x02\xfd')
        cut = bytearray(old) + bytes(range(256)) * 16          # 0x1400 + 4096 bytes
        cut[0x200:0x20c] = b'mcu0_006_000'
        with open(flash, 'rb') as f:
            before = f.read()
        said = upload(bytes(cut), chunks=1)
        c.eq('an upload cut off after its first chunk', said, [CR_OK, CR_OK, CR_OK])
        with open(flash, 'rb') as f:
            kept = f.read()
        c.true('the file: the new first page, the old rest', kept[:2048] == bytes(cut[:2048]) and kept[2048:] == before[2048:], (len(kept), len(before)))
        c.true('the mark stays', os.path.exists(mark))
        e.qmp('system_reset')
        t = time.time()
        out = e.recv(5, 25.0)
        c.eq('no handshake: the mix starts by itself', out, struct.pack('<I', 0x20010008) + b'K')
        c.true('... after about 16 s', 14.0 < time.time() - t < 22.0, time.time() - t)

        # no program that counts: 02 fd is 1f e0, and nothing starts after 16 s
        e.qmp('system_reset')
        wait_for(lambda: e.ctl().get('loader') == 'listening')
        e.drain()
        c.eq('handshake', ask(b'\x75', 1), b'\x75')
        broken = bytearray(new)
        broken[0x204] = ord('0')
        c.eq('a program without \'_\' at 0x204', upload(bytes(broken)), [CR_OK] * 4 + [CR_DONE])
        c.eq('02 fd: 1f e0', ask(b'\x02\xfd', 2), CR_BAD)
        e.qmp('system_reset')
        c.eq('no program that counts: nothing after 16 s', e.recv(1, 19.0), b'')
        c.eq('... and the loader still runs', e.ctl().get('loader'), 'listening')
    finally:
        e.close()


# ---- a simulated chip behind Creality's loader (klipper_sim_board.c.inc, gd32f303.c gd32_sim_program()) ----

SIM_DICT = {
    'version': 'made-up-1', 'build_versions': 'none',
    'commands': {'identify offset=%u count=%c': 1, 'get_uptime': 2, 'get_clock': 3, 'get_config': 4, 'finalize_config crc=%u': 5,
                 'allocate_oids count=%c': 6, 'emergency_stop': 7, 'clear_shutdown': 8, 'reset': 9},
    'responses': {'identify_response offset=%u data=%.*s': 0, 'uptime high=%u clock=%u': 10, 'clock clock=%u': 11,
                  'config is_config=%c crc=%u is_shutdown=%c move_count=%hu': 12, 'shutdown clock=%u static_string_id=%hu': 13,
                  'is_shutdown static_string_id=%hu': 14},
    'config': {'CLOCK_FREQ': 72000000, 'MCU': 'made-up', 'SERIAL_BAUD': 230400},
    'enumerations': {'static_string_id': {'Command request': 5}},
}


def img_sim_fw(version):
    """(i): a firmware file as a simulated chip needs it: 12 characters of version at 0x200, as in
    Creality's builds, and a Klipper dictionary (zlib) somewhere - made up, no program at all"""
    b = bytearray(b'\xff' * 0x400)
    b[0:8] = struct.pack('<II', 0x20002000, CR_APP + 0x101)
    b[0x200:0x20c] = version.encode()
    return bytes(b) + zlib.compress(json.dumps(SIM_DICT).encode(), 9)


def klipper_frame(seq, payload):
    """a Klipper message: length, sequence, the commands, CRC-16, 7e"""
    m = bytearray([len(payload) + 5, 0x10 | (seq & 0x0f)]) + bytes(payload)
    crc = 0xffff
    for d in m:
        d ^= crc & 0xff
        d ^= (d & 0x0f) << 4
        d &= 0xff
        crc = ((d << 8) | (crc >> 8)) ^ (d >> 4) ^ (d << 3)
        crc &= 0xffff
    return bytes(m) + bytes([crc >> 8, crc & 0xff, 0x7e])


def t_creality_sim(qemu, tmp, c):
    identify = klipper_frame(0, [1, 0, 40])         # identify offset=0 count=40
    assert 0x75 not in identify                     # (nothing in it the loader would take for the handshake)

    def chip(version, name):
        fw = os.path.join(tmp, 'bed0_110_G21-%s.bin' % version)
        with open(fw, 'wb') as f:
            f.write(img_sim_fw(version))
        return Emu(qemu, tmp, GD32, fw, name=name, machine_extra=',bootloader=on,boot-hw=bed0_110_G21', sim=True)

    def identified(e):
        """the chip's answer to identify: a frame with identify_response (0), offset 0 and 40 bytes of its dictionary"""
        e.drain()
        e.send(identify)
        got = e.recv(48, 2.0)
        return len(got) == 48 and got[0] == 48 and got[2:5] == b'\x00\x00\x28' and got[47] == 0x7e, got

    e = chip('bed0_003_000', 'sim')
    try:
        t = time.time()
        c.eq('the loader runs from the start', e.ctl().get('loader'), 'listening')
        e.send(identify)
        c.eq('Klipper is not answered while the loader waits', e.recv(1, 1.0), b'')
        c.true('no handshake: the chip starts by itself', wait_for(lambda: e.ctl().get('loader') == 'none', 25.0), e.ctl())
        c.true('... after about 16 s', 14.0 < time.time() - t < 22.0, time.time() - t)
        time.sleep(0.3)
        ok, got = identified(e)
        c.true('and answers Klipper', ok, got)

        # a reset: the loader again; what it says comes from the file the chip stands for
        e.qmp('system_reset')
        c.true('after a reset: the loader', wait_for(lambda: e.ctl().get('loader') == 'listening'), e.ctl())
        e.drain()
        e.send(b'\x75')
        c.eq('handshake', e.recv(1, 3.0), b'\x75')
        e.send(b'\x00\xff')
        c.eq('00 ff: the loader\'s ID and the file\'s version', e.recv(26, 3.0), cr_frame(b'bed0_110_G21-bed0_003_000'))
        t = time.time()
        e.send(b'\x02\xfd')
        c.eq('02 fd: 75 8a', e.recv(2, 3.0), CR_OK)
        c.true('the chip starts', wait_for(lambda: e.ctl().get('loader') == 'none', 5.0), e.ctl())
        c.true('... about a second after the answer', 0.7 < time.time() - t < 4.0, time.time() - t)
        time.sleep(0.3)
        ok, got = identified(e)
        c.true('and answers Klipper', ok, got)

        # Klipper's "reset" command (FIRMWARE_RESTART): the chip resets itself, the loader and its 16 s again
        t = time.time()
        e.send(klipper_frame(1, [9]))
        c.true('Klipper\'s reset: the loader', wait_for(lambda: e.ctl().get('loader') == 'listening'), e.ctl())
        c.true('no handshake: the chip starts by itself', wait_for(lambda: e.ctl().get('loader') == 'none', 25.0), e.ctl())
        c.true('... after about 16 s', 14.0 < time.time() - t < 22.0, time.time() - t)
        time.sleep(0.3)
        ok, got = identified(e)
        c.true('and answers Klipper', ok, got)
    finally:
        e.close()

    # a file that does not count as a program ('_' at 0x204 and 0x208): the chip waits for the printer, for good
    e = chip('bed00003_000', 'sim-bad')
    try:
        c.eq('a file without \'_\' at 0x204: the loader runs', e.ctl().get('loader'), 'listening')
        e.send(identify)
        c.eq('nothing after 16 s', e.recv(1, 19.0), b'')
        c.eq('... and the loader still runs', e.ctl().get('loader'), 'listening')
        e.send(b'\x75')
        c.eq('handshake', e.recv(1, 3.0), b'\x75')
        e.send(b'\x02\xfd')
        c.eq('02 fd: 1f e0', e.recv(2, 3.0), CR_BAD)
    finally:
        e.close()


def img_cr_restarts(version):
    """(j): a program behind Creality's loader that sends a 'K' on USART1 (left on by the loader), counts
    down for about 0.3 s of the chip's time and asks for a system reset (AIRCR = 0x05FA0004)"""
    m = Img(CR_APP, 0x1400)
    m.word(0x00, 0x20010000)
    m.word(0x04, CR_APP + 0x101)
    for v in range(2, 16):
        m.word(4 * v, CR_APP + 0x1f1)
    o = m.ldr_lit(0x100, 1, 0x180)          # ldr r1, =0x40004404 (USART1's DATA)
    o = m.code(o, 0x204b, 0x7008)           # movs r0, #'K'; strb r0, [r1]
    o = m.ldr_lit(o, 2, 0x184)              # ldr r2, =the count
    loop = o
    o = m.code(o, SUBS_R2_1)                # subs r2, #1
    o = m.code(o, b_cond(1, o, loop))       # bne loop
    o = m.ldr_lit(o, 0, 0x188)              # ldr r0, =0xe000ed0c (AIRCR)
    o = m.ldr_lit(o, 1, 0x18c)              # ldr r1, =0x05fa0004 (VECTKEY | SYSRESETREQ)
    m.code(o, STR_R1_R0, B_SELF)            # str r1, [r0]; b .
    m.word(0x180, 0x40004404)
    m.word(0x184, 18750000)                 # (two instructions a turn, 8 ns each under -icount shift=3: 0.3 s)
    m.word(0x188, 0xe000ed0c)
    m.word(0x18c, 0x05fa0004)
    m.code(0x1f0, B_SELF)
    m.b[0x200:0x20c] = version.encode()
    return m.bytes()


def t_fast_restart(qemu, tmp, c):
    fw = os.path.join(tmp, 'mcu0_120_G32-mcu0_007_000.bin')
    with open(fw, 'wb') as f:
        f.write(img_cr_restarts('mcu0_007_000'))

    def next_k(e, timeout):
        t = time.time()
        return e.recv(1, timeout), time.time() - t

    # as the chip does it (the default): the loader's 16 s at power-on and again at the program's own reset
    e = Emu(qemu, tmp, GD32, fw, name='faithful', machine_extra=',bootloader=on,boot-hw=mcu0_120_G32')
    try:
        t0 = time.time()
        k, _ = next_k(e, 25.0)
        c.eq('default: the program starts by itself', k, b'K')
        c.true('default: ... 16 s after power-on', 13.0 < time.time() - t0 < 22.0, time.time() - t0)
        k, dt = next_k(e, 25.0)
        c.eq('default: after its own reset the program starts again', k, b'K')
        c.true('default: ... after the loader\'s 16 s again', 14.0 < dt < 22.0, dt)
        c.eq('default: the resets are the program\'s', [(r['why'], r['by']) for r in e.fault()['resets'] if r['why'] != 'start'], [('program', 'chip')])
    finally:
        e.close()

    # boot-fast=on (less faithful, opt-in): the window stays at power-on and at a reset from outside; the
    # program's own reset starts it at once
    e = Emu(qemu, tmp, GD32, fw, name='fast', machine_extra=',bootloader=on,boot-hw=mcu0_120_G32,boot-fast=on')
    try:
        t0 = time.time()
        c.eq('fast: at power-on the loader listens', e.ctl().get('loader'), 'listening')
        k, _ = next_k(e, 25.0)
        c.eq('fast: the program starts by itself', k, b'K')
        c.true('fast: ... 16 s after power-on, as without it', 13.0 < time.time() - t0 < 22.0, time.time() - t0)
        gaps = []
        for _ in range(3):
            k, dt = next_k(e, 6.0)
            c.eq('fast: after its own reset the program starts again', k, b'K')
            gaps.append(dt)
        c.true('fast: ... each time at once (the 0.3 s the program waits, no 16 s)', max(gaps) < 3.0, gaps)
        ring = [(r['why'], r['by']) for r in e.fault()['resets'] if r['why'] != 'start']
        c.true('fast: the resets are the program\'s', len(ring) >= 3 and all(r == ('program', 'chip') for r in ring), ring)
        # a reset from outside: the whole window, the handshake, 02 fd
        e.qmp('system_reset')
        c.true('fast: after a reset from outside the loader listens', wait_for(lambda: e.ctl().get('loader') == 'listening'), e.ctl())
        e.drain()
        c.eq('fast: ... and nothing starts for 5 s', e.recv(1, 5.0), b'')
        e.send(b'\x75')
        c.eq('fast: ... the handshake: 75', e.recv(1, 3.0), b'\x75')
        e.send(b'\x00\xff')
        c.eq('fast: ... 00 ff: the version', e.recv(26, 3.0), cr_frame(b'mcu0_120_G32-mcu0_007_000'))
        e.send(b'\x02\xfd')
        c.eq('fast: ... 02 fd: 75 8a, then the program', e.recv(3, 5.0), CR_OK + b'K')
    finally:
        e.close()


# ---- (k) an STM32F401: a script of writes, waits and reads, the reads on USART1 ----

F4_W, F4_SEND, F4_WAIT, F4_WAITCLR = 1, 2, 3, 4


def img_f4_script(script):
    """(k): a program that runs `script` (op, address, value): 1 writes the value, 2 sends the word
    read there on USART1 (4 bytes, least significant first), 3 waits until all bits of the value
    are set there, 4 until none is; then b ."""
    base = 0x08000000
    m = Img(base, 0x800)
    m.word(0x00, 0x20010000)
    m.word(0x04, base + 0x101)
    for v in range(2, 16):
        m.word(4 * v, base + 0x1f1)
    o = m.ldr_lit(0x100, 4, 0x1e0)          # ldr r4, =script
    o = m.ldr_lit(o, 5, 0x1e4)              # ldr r5, =0x40011000 (USART1)
    loop = o
    o = m.code(o, 0xcc07)                   # ldmia r4!, {r0, r1, r2}
    o = m.code(o, 0x2801)                   # cmp r0, #1
    j_write = o
    o += 2                                  # beq write
    o = m.code(o, 0x2802)                   # cmp r0, #2
    j_send = o
    o += 2                                  # beq send
    o = m.code(o, 0x2803)                   # cmp r0, #3
    j_wait = o
    o += 2                                  # beq wait
    o = m.code(o, 0x2804)                   # cmp r0, #4
    j_clr = o
    o += 2                                  # beq waitclr
    o = m.code(o, B_SELF)                   # b .  (the end)
    write = o
    o = m.code(o, 0x600a)                   # str r2, [r1]
    o = m.code(o, b_cond(0xe, o, loop))
    send = o
    o = m.code(o, 0x680b, 0x2604)           # ldr r3, [r1]; movs r6, #4
    byte = o
    o = m.code(o, 0x682f, 0x063f)           # 1: ldr r7, [r5] (SR); lsls r7, r7, #24 (TXE to N)
    o = m.code(o, b_cond(0x5, o, byte))     #    bpl 1b
    o = m.code(o, 0x606b, 0x0a1b, 0x3e01)   #    str r3, [r5, #4] (DR); lsrs r3, r3, #8; subs r6, #1
    o = m.code(o, b_cond(0x1, o, byte))     #    bne 1b
    o = m.code(o, b_cond(0xe, o, loop))
    wait = o
    o = m.code(o, 0x680b, 0x4013, 0x4293)   # 2: ldr r3, [r1]; ands r3, r2; cmp r3, r2
    o = m.code(o, b_cond(0x1, o, wait))     #    bne 2b
    o = m.code(o, b_cond(0xe, o, loop))
    clr = o
    o = m.code(o, 0x680b, 0x4213)           # 3: ldr r3, [r1]; tst r3, r2
    o = m.code(o, b_cond(0x1, o, clr))      #    bne 3b
    o = m.code(o, b_cond(0xe, o, loop))
    assert o <= 0x1e0
    for at, to in ((j_write, write), (j_send, send), (j_wait, wait), (j_clr, clr)):
        m.code(at, b_cond(0x0, at, to))     # beq
    m.code(0x1f0, B_SELF)
    m.word(0x1e0, base + 0x200)
    m.word(0x1e4, 0x40011000)
    for i, (op, addr, val) in enumerate(script + [(0, 0, 0)]):
        m.word(0x200 + 12 * i, op)
        m.word(0x204 + 12 * i, addr)
        m.word(0x208 + 12 * i, val)
    assert 0x200 + 12 * len(script) + 12 <= 0x800
    return m.bytes()


RCC, CSR, CR, PLLCFGR, CFGR = 0x40023800, 0x40023874, 0x40023800, 0x40023804, 0x40023808
F4_SCRIPT = [
    (F4_W, RCC + 0x44, 0x10),               # APB2ENR: USART1
    (F4_W, 0x40011008, 139),                # BRR: 115200 at 16 MHz (HSI)
    (F4_W, 0x4001100c, 0x2008),             # CR1: UE, TE
    (F4_SEND, CSR, 0),                      # [0] the reset's flags
    (F4_W, CSR, 0x01000000),                # RMVF
    (F4_SEND, CSR, 0),                      # [1] cleared
    (F4_SEND, 0xe0042000, 0),               # [2] DBGMCU_IDCODE
    (F4_SEND, 0x1fff7a20, 0),               # [3] the flash size (KiB) in the top half
    (F4_SEND, 0x40020000, 0),               # [4] GPIOA_MODER, clock off: 0
    (F4_W, RCC + 0x30, 0x1),                # AHB1ENR: GPIOA
    (F4_SEND, 0x40020000, 0),               # [5] GPIOA_MODER after reset
    (F4_W, 0x40020000, 0xa8000001),         # PA0 an output
    (F4_W, 0x40020018, 0x1),                # BSRR: PA0 high
    (F4_SEND, 0x40020010, 0),               # [6] IDR
    (F4_W, CR, 0x00010081),                 # HSEON (Klipper's clock_setup: 8 MHz crystal, PLL to 84 MHz)
    (F4_WAIT, CR, 0x00020000),              # HSERDY
    (F4_W, PLLCFGR, 0x07412a04),            # HSE / 4 * 168 / 4, Q 7
    (F4_W, CR, 0x01010081),                 # PLLON
    (F4_W, 0x40023c00, 0x705),              # FLASH_ACR: 5 wait states, caches, prefetch
    (F4_WAIT, CR, 0x02000000),              # PLLRDY
    (F4_W, CFGR, 0x9002),                   # APB1, APB2 / 2; SW = PLL
    (F4_WAIT, CFGR, 0x8),                   # SWS = PLL
    (F4_W, 0x40011008, 84),                 # BRR: 500000 at 42 MHz (APB2)
    (F4_SEND, CFGR, 0),                     # [7] CFGR with SWS
    (F4_SEND, 0x40023c00, 0),               # [8] FLASH_ACR
    (F4_W, 0x40023c04, 0x45670123),         # FLASH_KEYR
    (F4_W, 0x40023c04, 0xcdef89ab),
    (F4_SEND, 0x40023c10, 0),               # [9] FLASH_CR: unlocked
    (F4_W, 0x40023c10, 0x1020a),            # sector 1 (0x08004000, 16 KiB: busy 250 ms), PSIZE 32, SER, STRT
    (F4_WAITCLR, 0x40023c0c, 0x10000),      # BSY
    (F4_W, 0x40023c10, 0x201),              # PG, PSIZE 32
    (F4_W, 0x08004000, 0x12345678),
    (F4_WAITCLR, 0x40023c0c, 0x10000),
    (F4_SEND, 0x08004000, 0),               # [10] the word written
    (F4_SEND, 0x08004004, 0),               # [11] erased next to it
    (F4_W, 0x40023c10, 0x80000000),         # LOCK
    (F4_SEND, 0x40023c10, 0),               # [12] locked
    (F4_SEND, 0x40023c0c, 0),               # [13] SR: no error
    (F4_W, RCC + 0x44, 0x110),              # APB2ENR: USART1, ADC1
    (F4_W, 0x40012304, 1 << 23),            # ADC_CCR: TSVREFE
    (F4_W, 0x40012008, 1),                  # ADC1_CR2: ADON
    (F4_W, 0x40012034, 17),                 # SQR3: VREFINT
    (F4_W, 0x40012008, 0x40000001),         # SWSTART
    (F4_WAIT, 0x40012000, 0x2),             # EOC
    (F4_SEND, 0x4001204c, 0),               # [14] DR
    (F4_W, 0x40003000, 0x5555),             # IWDG: PR 0, RLR 0xfff (Klipper's), start: 512 ms
    (F4_W, 0x40003004, 0),
    (F4_W, 0x40003008, 0xfff),
    (F4_W, 0x40003000, 0xcccc),
]
F4 = {'name': 'chip-fault-stm32f401', 'kinematics': 'corexy',
      'mcus': [{'name': 'mcu', 'family': 'stm32f401', 'crystal_hz': 8000000, 'app_at': 0x08000000}]}


def t_stm32f4(qemu, tmp, c):
    e = Emu(qemu, tmp, F4, img_f4_script(F4_SCRIPT), world=True)
    try:
        got = e.recv(4 * 15, timeout=10)
        w = [struct.unpack_from('<I', got, 4 * i)[0] for i in range(len(got) // 4)]
        c.eq('words sent', len(w), 15)
        want = [0x0e000000, 0, 0x10000423, None, 0, 0xa8000000, None, 0x900a, 0x705, 0, 0x12345678, 0xffffffff,
                0x80000000, 0, 1502]
        for i, (g, x) in enumerate(zip(w, want)):
            if x is not None:
                c.eq('word %d' % i, h(g), h(x))
        if len(w) == 15:
            c.eq('flash size', w[3] >> 16, 256)
            c.true('PA0 reads high', w[6] & 1, h(w[6]))
        # the watchdog: started (after the erase's 250 ms) and never fed, 4096 x 4 / 32 kHz later the chip resets; the script runs again
        again = e.recv(4, timeout=5)
        c.eq('CSR at the next start', h(struct.unpack('<I', again)[0]) if len(again) == 4 else None, h(0x24000000))
        r = e.fault()['resets']
        c.true('ring: watchdog/chip', any((x['why'], x['by']) == ('watchdog', 'chip') for x in r), r)
        bites = [x['chip_ms'] for x in r if x['why'] == 'watchdog']
        first = [x['chip_ms'] for x in r if x['why'] == 'start']
        # (not before 250 + 512 ms; the reset itself is the machine's, which an emulator behind the host's clock records later)
        c.true('not before 250 + 512 ms after the start (chip time)', bites and first and 760 <= bites[0] - first[0] < 3000, (first, bites))
    finally:
        e.close()


def t_sim_line(qemu, tmp, c):
    def chip(name, desc, clock, baud, extra=''):
        d = dict(SIM_DICT, config=dict(SIM_DICT['config'], CLOCK_FREQ=clock, SERIAL_BAUD=baud))
        fw = os.path.join(tmp, name + '.bin')
        with open(fw, 'wb') as f:
            f.write(b'\xff' * 0x400 + zlib.compress(json.dumps(d).encode(), 9))
        return Emu(qemu, tmp, desc, fw, name=name, machine_extra=',line-rate=on' + extra, sim=True)

    def said(e):
        ctl = e.ctl()
        return ctl.get('baud'), ctl.get('hz')

    v3se = {'name': 'sim-line-v3se', 'kinematics': 'cartesian', 'mcus': [{'name': 'mcu', 'family': 'gd32f303', 'board': 'e3v3se'}]}
    for baud, want in ((230400, '230032'), (250000, '250000')):
        e = chip('v3se-%d' % baud, v3se, 72000000, baud)
        try:
            c.eq('V3 SE at %d: baud, hz' % baud, said(e), (want, '72000000'))
            e.qmp('system_reset')
            time.sleep(0.3)
            c.eq('V3 SE at %d after a reset: baud, hz' % baud, said(e), (want, '72000000'))
        finally:
            e.close()
    e = chip('creality-f303', GD32, 72000000, 230400)
    try:
        c.eq("Creality's F303: baud, hz", said(e), ('230769', '120000000'))
        e.qmp('system_reset')
        time.sleep(0.3)
        c.eq("Creality's F303 after a reset: baud, hz", said(e), ('230769', '120000000'))
    finally:
        e.close()


TESTS = [('a', 'partial', t_partial), ('b', 'stack', t_stack), ('b2', 'vtor', t_vtor), ('c', 'empty', t_empty), ('d', 'loop', t_loop),
         ('e', 'causes', t_causes), ('f', 'rp2040', t_rp2040), ('g', 'partial-mark', t_partial_mark),
         ('h', 'creality', t_creality), ('i', 'creality-sim', t_creality_sim), ('j', 'fast-restart', t_fast_restart),
         ('k', 'stm32f4', t_stm32f4), ('l', 'sim-line', t_sim_line)]


def main(argv):
    verbose = '-v' in argv
    argv = [a for a in argv if a != '-v']
    if not argv or argv[0] in ('-h', '--help'):
        print(__doc__)
        return 2
    qemu, want = argv[0], set(argv[1:])
    failed = 0
    for letter, name, fn in TESTS:
        if want and letter not in want and name not in want:
            continue
        c = Check(name, verbose)
        tmp = tempfile.mkdtemp(prefix='chip-fault-')
        t0 = time.time()
        try:
            if verbose:
                print('(%s) %s' % (letter, name))
            fn(qemu, tmp, c)
        except (OSError, RuntimeError, KeyError, ValueError) as x:
            c.fails.append('%s: %s' % (type(x).__name__, x))
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
        print('(%s) %-13s %s  %.1f s' % (letter, name, 'ok' if not c.fails else 'FAILED', time.time() - t0))
        for f in c.fails:
            print('      ' + f)
        failed += bool(c.fails)
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
