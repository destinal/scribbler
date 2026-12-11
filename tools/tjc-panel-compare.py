#!/usr/bin/env python3
"""Compares the simulated TJC panel (qemu-system-arm -M tjc-x2,sim=on) with the emulated one (-M tjc-x2, the panel's
own firmware running) on a screen program: both start stand-alone from copies of the same flash file, each gets the
same `page N` for every page of the program, and their screens (screendumps) and the bytes they send back are compared.

  tjc-panel-compare.py --qemu QEMU --tft PROGRAM --out DIR [--pages 0-138] [--flash FLASH] [--wait 1.5] [--again 1.0]
                       [--sim-only] [--idle 10]

  QEMU     a qemu-system-arm built from this repository (both panels run on it)
  PROGRAM  the screen program (.tft), e.g. QIDI's QD_Plus4_UI for the Plus 4: never kept in the repository
  FLASH    a panel flash file to start both from (default: made by the emulated panel from PROGRAM, then copied)
  --wait   seconds from `page N` to the first screendump (a); --again: to the second (b), after the first
  --idle   seconds the simulated panel is left alone after its start, to measure its CPU at rest
  --primitives  after the tour, drawing instructions straight from the line (cls, fill, pic, xstr in every font,
           background kind, alignment, odd and even x, wrapping, line breaks, characters a font lacks), compared too

What may differ, as the panel's specification says: the rectangles of animations (gmov), which move on their own (and
pages without a background of their own inherit them from the page before). They are masked, from the program's own
component table, and listed. Everything else must be equal pixel for pixel (compared in RGB565, which both panels'
screendumps widen the same way). Replies: the bytes each panel sent from one `page` to the next, compared as they are.

Results in DIR: report.json, report.txt, and for each differing screen diff-pN{a,b}.png (the simulated screen with the
differing pixels in magenta and the masked rectangles darkened) beside both screendumps.
Exit status 0: all pages identical outside the masks and all replies equal; 1: differences; 2: could not be done.
Works on Linux, macOS and Windows (TCP on 127.0.0.1); the CPU figures need Linux's /proc or the psutil module.
"""
import argparse, json, os, shutil, socket, struct, subprocess, sys, threading, time, zlib

START = bytes.fromhex('000000ffffff88ffffff')

# drawing instructions sent straight on the line; each group ends with a screendump (our own test texts)
PRIMITIVES = [
    ['cls 0', 'fill 10,10,300,100,63488', 'fill 11,121,301,99,2016', 'fill 0,230,800,250,31',
     'xstr 20,20,260,40,0,65535,0,0,0,3,"Left top 012"', 'xstr 21,60,260,40,1,0,0,1,1,3,"Centre odd x"',
     'xstr 20,125,280,90,2,65535,0,2,2,3,"Right, bottom: wrapping a longer line of text here"',
     'xstr 320,10,200,100,0,0,65535,1,1,1,"Solid\\rtwo lines"', 'xstr 530,10,250,100,1,65535,0,0,1,1,"x\\r\\ry"',
     'xstr 320,120,470,100,2,2016,0,1,0,0,"crop of picture 0"'],
    ['cls 65535', 'pic 0,0,1', 'pic 400,0,2', 'pic -20,300,3', 'pic 700,400,4',
     'xstr 50,50,300,60,0,63488,0,1,1,3,"over a picture"', 'xstr 50,150,300,60,1,0,5,0,0,2,"picture 5"',
     'xstr 400,300,12,40,1,0,65535,0,0,1,"WM"', 'xstr 10,420,780,50,2,31,65535,0,1,1,"\xe4\xb8\xad\xe6\x96\x87 \xc3\xa9 \x80stray \xef\xbf\xbd"'],
]


# ---- the program's tables (enough for the masks): headers, pages, components

def crc(data, c=0xffffffff):
    for b in data:
        c ^= b
        for _ in range(32):
            c = ((c << 1) ^ 0x04c11db7) & 0xffffffff if c & 0x80000000 else (c << 1) & 0xffffffff
    return c


class Program:
    def __init__(self, data):
        self.f = f = data
        key = crc(b'A678ert' + f[46:50])
        h2 = bytes(b ^ ((key >> (8 * (i % 4))) & 0xff) for i, b in enumerate(f[0xc8:0xc8 + 76]))
        u = lambda o: struct.unpack_from('<I', h2, o)[0]
        self.cb, self.pages_at, self.objs_at = u(20), u(24), u(28)
        self.npages = struct.unpack_from('<H', h2, 56)[0]
        d = self.cb + 4
        gimg, glen = d + self.u32(d + 12), self.u32(d + 16)
        self.page_base = glen + self.u32(gimg + glen - 4)

    def u32(self, o):
        return struct.unpack_from('<I', self.f, o)[0]

    def page(self, n):
        o = self.pages_at + 16 * n
        first, count = struct.unpack_from('<HB', self.f, o)
        comps = []
        for i in range(count):
            r = self.objs_at + 206 * (first + i)
            ty = self.f[r]
            x, y, w, h = struct.unpack_from('<hhhh', self.f, r + 40)
            comps.append((ty, x, y, w, h))
        at = self.cb + self.u32(o + 4)
        at += 4 + self.u32(at)
        img = at + 4
        page_mem = self.u32(img)
        sta = self.f[img + (page_mem - self.page_base) + 60]
        return comps, sta

    def masks(self, n, prev):
        """The rectangles of page n that may differ: its animations, and what it inherits without a background."""
        comps, sta = self.page(n)
        m = [(x, y, w, h) for ty, x, y, w, h in comps if ty == 2]
        if sta == 0 and prev is not None:
            m += prev
        return m


# ---- pictures

def read_ppm(path):
    data = open(path, 'rb').read()
    parts, pos = [], 0
    while len(parts) < 4:
        while data[pos:pos + 1].isspace():
            pos += 1
        if data[pos:pos + 1] == b'#':
            pos = data.index(b'\n', pos)
            continue
        end = pos
        while not data[end:end + 1].isspace():
            end += 1
        parts.append(data[pos:end])
        pos = end
    w, h = int(parts[1]), int(parts[2])
    return w, h, data[pos + 1:pos + 1 + 3 * w * h]


def write_png(path, w, h, rgb):
    raw = b''.join(b'\x00' + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    chunk = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                           chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


def compare(emu, sim, masks, diff_png):
    """Differing pixels (RGB565) outside the masks: count, bounding box; a diff picture if any differ."""
    w, h, a = read_ppm(emu)
    w2, h2, b = read_ppm(sim)
    if (w, h) != (w2, h2):
        return {'error': 'sizes differ: %dx%d against %dx%d' % (w, h, w2, h2)}
    if a == b:
        return {'pixels': 0, 'box': None}
    masked = bytearray(w * h)
    for x, y, mw, mh in masks:
        for yy in range(max(y, 0), min(y + mh, h)):
            masked[yy * w + max(x, 0):yy * w + min(x + mw, w)] = b'\x01' * max(0, min(x + mw, w) - max(x, 0))
    n, box, out = 0, None, None
    for i in range(w * h):
        p = 3 * i
        if a[p] >> 3 != b[p] >> 3 or a[p + 1] >> 2 != b[p + 1] >> 2 or a[p + 2] >> 3 != b[p + 2] >> 3:
            if masked[i]:
                continue
            if out is None:
                out = bytearray(b)
            out[p:p + 3] = b'\xff\x00\xff'
            n += 1
            x, y = i % w, i // w
            box = [x, y, x, y] if box is None else [min(box[0], x), min(box[1], y), max(box[2], x), max(box[3], y)]
    if out is not None:
        for i in range(w * h):
            if masked[i]:
                out[3 * i:3 * i + 3] = bytes(v // 3 for v in out[3 * i:3 * i + 3])
        write_png(diff_png, w, h, bytes(out))
    return {'pixels': n, 'box': box}


# ---- the panels

def free_port():
    s = socket.socket()
    s.bind(('127.0.0.1', 0))
    port = s.getsockname()[1]
    s.close()
    return port


def cpu_seconds(pid):
    try:
        with open('/proc/%d/stat' % pid) as f:
            v = f.read().rsplit(')', 1)[1].split()
        return (int(v[11]) + int(v[12])) / os.sysconf('SC_CLK_TCK')
    except (OSError, ValueError, AttributeError):
        pass
    try:
        import psutil
        c = psutil.Process(pid).cpu_times()
        return c.user + c.system
    except Exception:
        return None


class Panel:
    def __init__(self, name, qemu, machine, out):
        self.name, self.out, self.got, self.lock = name, out, bytearray(), threading.Lock()
        self.line_port, self.mon_port = free_port(), free_port()
        cmd = [qemu, '-M', machine, '-display', 'none',
               '-chardev', 'socket,id=line,host=127.0.0.1,port=%d,server=on,wait=off' % self.line_port,
               '-serial', 'chardev:line', '-serial', 'null',
               '-monitor', 'tcp:127.0.0.1:%d,server=on,wait=off' % self.mon_port]
        self.log = open(os.path.join(out, 'qemu-%s.log' % name), 'wb')
        self.proc = subprocess.Popen(cmd, stdout=self.log, stderr=subprocess.STDOUT)
        self.line = self._connect(self.line_port)
        self.mon = self._connect(self.mon_port)
        self.mon.settimeout(10)
        self._mon_read()
        threading.Thread(target=self._reader, daemon=True).start()

    def _connect(self, port):
        for _ in range(100):
            try:
                return socket.create_connection(('127.0.0.1', port), timeout=1)
            except OSError:
                if self.proc.poll() is not None:
                    raise RuntimeError('%s: qemu ended (see qemu-%s.log)' % (self.name, self.name))
                time.sleep(0.1)
        raise RuntimeError('%s: no socket on port %d' % (self.name, port))

    def _reader(self):
        self.line.settimeout(None)
        while True:
            try:
                b = self.line.recv(4096)
            except OSError:
                return
            if not b:
                return
            with self.lock:
                self.got += b

    def _mon_read(self):
        buf = b''
        while not buf.endswith(b'(qemu) '):
            b = self.mon.recv(4096)
            if not b:
                break
            buf += b
        return buf

    def hmp(self, cmd):
        self.mon.sendall(cmd.encode() + b'\n')
        return self._mon_read()

    def take(self):
        with self.lock:
            b = bytes(self.got)
            self.got.clear()
        return b

    def peek(self):
        with self.lock:
            return bytes(self.got)

    def send(self, text):
        self.line.sendall((text.encode() if isinstance(text, str) else text) + b'\xff\xff\xff')

    def shot(self, path):
        self.hmp('screendump %s' % path.replace('\\', '/'))

    def stop(self):
        try:
            self.hmp('quit')
        except OSError:
            pass
        try:
            self.proc.wait(10)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        self.log.close()


def wait_start(panels, timeout=30):
    """Until each panel has sent its program's start-up bytes (and what its first page's start code sends)."""
    end = time.time() + timeout
    while time.time() < end:
        if all(START in p.peek() for p in panels):
            time.sleep(1.0)
            return {p.name: p.take().hex() for p in panels}
        time.sleep(0.05)
    raise RuntimeError('no start-up bytes from ' + ', '.join(p.name for p in panels if START not in p.peek()))


def page_list(spec, n):
    out = []
    for part in spec.split(','):
        a, _, b = part.partition('-')
        out += list(range(int(a), int(b or a) + 1))
    return [p for p in out if p < n]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--qemu', required=True)
    ap.add_argument('--tft', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--flash')
    ap.add_argument('--pages', default='0-999')
    ap.add_argument('--wait', type=float, default=1.5)
    ap.add_argument('--again', type=float, default=1.0)
    ap.add_argument('--idle', type=float, default=10.0)
    ap.add_argument('--sim-only', action='store_true', help='no emulated panel: only screendumps and CPU')
    ap.add_argument('--primitives', action='store_true')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    prog = Program(open(a.tft, 'rb').read())
    pages = page_list(a.pages, prog.npages)
    comma = lambda p: os.path.abspath(p).replace(',', ',,')

    flash = a.flash
    if not flash:
        flash = os.path.join(a.out, 'flash-start.bin')
        if os.path.exists(flash):
            os.unlink(flash)
        print('making the flash file with the emulated panel ...', flush=True)
        p = Panel('prep', a.qemu, 'tjc-x2,tft=%s,flash=%s' % (comma(a.tft), comma(flash)), a.out)
        try:
            wait_start([p], 40)
            time.sleep(2)
        finally:
            p.stop()
    for n in ('emu', 'sim'):
        shutil.copyfile(flash, os.path.join(a.out, 'flash-%s.bin' % n))

    panels = []
    sim = Panel('sim', a.qemu, 'tjc-x2,sim=on,flash=%s' % comma(os.path.join(a.out, 'flash-sim.bin')), a.out)
    panels.append(sim)
    if not a.sim_only:
        panels.append(Panel('emu', a.qemu, 'tjc-x2,flash=%s' % comma(os.path.join(a.out, 'flash-emu.bin')), a.out))
    report = {'qemu': a.qemu, 'pages': [], 'masked': {}}
    try:
        started = wait_start(panels)
        report['start'] = started
        for p in panels:
            p.send(b'')                          # a bare end of instruction first
        time.sleep(0.5)
        for p in panels:
            p.take()
        c0, t0 = cpu_seconds(sim.proc.pid), time.time()
        time.sleep(a.idle)
        c1, t1 = cpu_seconds(sim.proc.pid), time.time()
        if c0 is not None and c1 is not None:
            report['sim_cpu_idle_pct'] = round(100 * (c1 - c0) / (t1 - t0), 2)
        prev_mask, tour0 = None, (cpu_seconds(sim.proc.pid), time.time())
        for n in pages:
            for p in panels:
                p.send('page %d' % n)
            mask = prog.masks(n, prev_mask)
            prev_mask = mask
            time.sleep(a.wait)
            for p in panels:
                p.shot(os.path.join(a.out, '%s-p%da.ppm' % (p.name, n)))
            time.sleep(a.again)
            for p in panels:
                p.shot(os.path.join(a.out, '%s-p%db.ppm' % (p.name, n)))
            replies = {p.name: p.take().hex() for p in panels}
            entry = {'page': n, 'replies': replies}
            if not a.sim_only:
                entry['replies_equal'] = replies['emu'] == replies['sim']
                for k in 'ab':
                    entry[k] = compare(os.path.join(a.out, 'emu-p%d%s.ppm' % (n, k)),
                                       os.path.join(a.out, 'sim-p%d%s.ppm' % (n, k)), mask,
                                       os.path.join(a.out, 'diff-p%d%s.png' % (n, k)))
                if mask:
                    report['masked'][n] = mask
                print('page %3d: %s %s replies %s' % (n, entry['a'].get('pixels', entry['a']),
                                                       entry['b'].get('pixels', entry['b']),
                                                       'equal' if entry['replies_equal'] else 'DIFFER'), flush=True)
            report['pages'].append(entry)
        c2, t2 = cpu_seconds(sim.proc.pid), time.time()
        if a.primitives:
            for k, group in enumerate(PRIMITIVES):
                for line in group:
                    data = line.encode('latin-1')
                    for p in panels:
                        p.send(data)
                time.sleep(1.0)
                for p in panels:
                    p.shot(os.path.join(a.out, '%s-prim%d.ppm' % (p.name, k)))
                entry = {'primitives': k, 'replies': {p.name: p.take().hex() for p in panels}}
                if not a.sim_only:
                    entry['replies_equal'] = entry['replies']['emu'] == entry['replies']['sim']
                    entry['a'] = compare(os.path.join(a.out, 'emu-prim%d.ppm' % k),
                                         os.path.join(a.out, 'sim-prim%d.ppm' % k), [],
                                         os.path.join(a.out, 'diff-prim%d.png' % k))
                    print('primitives %d: %s replies %s' % (k, entry['a'], 'equal' if entry['replies_equal']
                                                            else 'DIFFER'), flush=True)
                report.setdefault('primitives', []).append(entry)
        if tour0[0] is not None and c2 is not None:
            report['sim_cpu_tour_pct'] = round(100 * (c2 - tour0[0]) / (t2 - tour0[1]), 2)
    finally:
        for p in panels:
            p.stop()
    ok = None
    if not a.sim_only:
        same = [e['page'] for e in report['pages'] if e['a'].get('pixels') == 0 and e['b'].get('pixels') == 0]
        differ = [e['page'] for e in report['pages'] if e['page'] not in same]
        rep_differ = [e['page'] for e in report['pages'] if not e['replies_equal']]
        report['identical'], report['differing'], report['replies_differ'] = same, differ, rep_differ
        ok = not differ and not rep_differ
        lines = ['pages compared: %d' % len(report['pages']),
                 'identical outside the masks (both screendumps): %d' % len(same),
                 'differing: %d %s' % (len(differ), differ),
                 'replies equal: %d of %d; differing: %s' % (len(report['pages']) - len(rep_differ),
                                                            len(report['pages']), rep_differ),
                 'masked (animations, inherited by pages without a background): pages %s' %
                 sorted(report['masked'])]
        for e in report['pages']:
            if e['page'] in differ:
                lines.append('  page %d: a %s, b %s' % (e['page'], e['a'], e['b']))
            if e['page'] in rep_differ:
                lines.append('  page %d replies: emulated %s, simulated %s' % (e['page'], e['replies']['emu'],
                                                                                e['replies']['sim']))
    else:
        lines = ['simulated panel only: %d pages' % len(report['pages'])]
    for e in report.get('primitives', []):
        if 'a' in e:
            lines.append('primitives %d: %s differing pixels, replies %s' % (
                e['primitives'], e['a'].get('pixels', e['a']), 'equal' if e['replies_equal'] else 'differ'))
            if e['a'].get('pixels') or not e['replies_equal']:
                ok = False
    for k in ('sim_cpu_idle_pct', 'sim_cpu_tour_pct'):
        if k in report:
            lines.append('%s: %s %% of a core' % (k, report[k]))
    open(os.path.join(a.out, 'report.json'), 'w').write(json.dumps(report, indent=1))
    open(os.path.join(a.out, 'report.txt'), 'w').write('\n'.join(lines) + '\n')
    print('\n'.join(lines))
    sys.exit(0 if ok or ok is None else 1)


if __name__ == '__main__':
    try:
        main()
    except RuntimeError as e:
        print('tjc-panel-compare: %s' % e, file=sys.stderr)
        sys.exit(2)
