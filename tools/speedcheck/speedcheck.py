#!/usr/bin/env python3
# tools/speedcheck/speedcheck.py: does a change of ours to QEMU cost speed?
#
#   speedcheck.py [virt]      the same small public guest on stock QEMU and on ours (minutes)
#   speedcheck.py printers    a Creality Hi and a K1C from the golden printers on our emulators, against the
#                             stored figures of the last release (baseline.json) - a quarter of an hour
#   ./build.sh speedcheck ... the same, from the repository's top
#
# "virt": one program (cbench.c, built static for the guest) runs as /init of a bare initramfs under a pinned public
# kernel (Debian 12's installer kernels, fetched once and checked against their SHA-256), on two of QEMU's own
# machines - ARM `virt` with two Cortex-A7 (the Allwinner T113 printers' processor) and MIPS `malta` with a 24Kf (the
# nearest stock QEMU has to the Ingenic printers' XBurst) - first on QEMU as released, then on ours.  The table gives
# units of work per second of the guest's CPU time for both and ours/stock; a row whose ratio is under its floor
# (expect.json) fails the check: exit 1.  Above the load limit nothing is judged: exit 2.
#
# Correctness, judged whatever the load: selfmod.c replaces its own code in every way a Linux program can and calls
# it in every way a program does; one call that runs the old code fails the check (exit 1).  It runs in both parts:
# in the virt guests (on stock and ours; ARM also with Thumb code) and in each printer at once after Klipper is
# ready.  Only the printers' own machines catch faults of a machine's set-up (the stock `virt` machine has 4 KiB
# pages; ours had ARM's 1 KiB until 2026-12: selfmod found that).
#
# "printers": the printers' own machines do not exist in stock QEMU, so there the yardstick is ourselves at the
# last release: time to Klipper ready, the same program and a Python set in the printer's own Linux, the host CPU
# an idle printer takes.  A figure worse than the baseline's by more than its allowance fails.
#
# Options:  --ours DIR    our emulators (default: $SCRIBBLER_QEMU, else <work>/build)
#           --stock DIR   QEMU 11.1.3 as released (default: $SPEEDCHECK_STOCK, else the one on the PATH if it is
#                         exactly that version, else <work>/speedcheck/stock/build - built there on first use)
#           --only arm|mipsel   one family           --runs N  runs of each (default 2; the best counts)
#           --load-limit L  1-minute load above which nothing is judged (default: 40 % of the processors)
#           --force       judge whatever the load      --update-baseline  (printers) store this run as the baseline
# Work directory: $SPEEDCHECK_DIR, else speedcheck/ in $SCRIBBLER_WORK (default ~/scribbler-work/vm).
# Needs python3 and a cross compiler for the guest program: zig (zig cc), else arm-linux-gnueabihf-gcc and
# mipsel-linux-gnu-gcc.  Nothing of a printer's firmware is read or run on this computer.
import gzip, hashlib, json, os, re, shutil, subprocess, sys, time, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
QEMU_VERSION = '11.1.3'
QEMU_GIT = 'https://gitlab.com/qemu-project/qemu.git'
EXE = '.exe' if os.name == 'nt' else ''
DEBIAN = 'https://deb.debian.org/debian/dists/bookworm/main/'
GUESTS = {
    'arm': {
        'qemu': 'qemu-system-arm',
        'machine': ['-M', 'virt', '-cpu', 'cortex-a7', '-smp', '2', '-m', '256'],
        'console': 'ttyAMA0',
        'kernel': (DEBIAN + 'installer-armhf/20230607/images/netboot/vmlinuz',
                   '5851e9c61465a26db810796db671c4729e66e81c365b3ebb1a4b7f772737605b'),
        'zig': ['-target', 'arm-linux-musleabihf', '-mcpu=cortex_a7'],
        'gcc': 'arm-linux-gnueabihf-gcc',
    },
    'mipsel': {
        'qemu': 'qemu-system-mipsel',
        'machine': ['-M', 'malta', '-cpu', '24Kf', '-m', '256'],
        'console': 'ttyS0', 'append': 'ieee754=relaxed',    # the 24Kf is legacy-NaN, the program nan2008
        'kernel': (DEBIAN + 'installer-mipsel/20230607/images/malta/netboot/vmlinuz-6.1.0-9-4kc-malta',
                   '213d13629d5b6ef2e509516a662a216eaa8a645fe9ab9b4b03c62e09d2b05050'),
        'zig': ['-target', 'mipsel-linux-musleabihf', '-mcpu=mips32r2', '-mnan=2008', '-mfpxx'],   # as the X2000's kernel wants (checked after the build)
        'gcc': 'mipsel-linux-gnu-gcc', 'gcc_flags': ['-mnan=2008', '-mfpxx'],
    },
}
ROWS = [('int', 'integer loop'), ('call', 'calls through a pointer'), ('far', 'direct calls to other pages'),
        ('prog', 'large program (1024 functions)'), ('float', 'floating point'), ('mem', 'memory, 64 KiB'),
        ('spread', 'memory, spread over 32 MiB'), ('copy', 'memcpy, MiB'), ('sys', 'system calls'),
        ('fault', 'page faults'), ('pp', 'process ping-pong'), ('ppf', 'ping-pong with floating point')]


def say(*a):
    print(*a, flush=True)


def work_dir():
    base = os.environ.get('SCRIBBLER_WORK') or os.path.join(os.path.expanduser('~'), 'scribbler-work', 'vm')
    d = os.environ.get('SPEEDCHECK_DIR') or os.path.join(base, 'speedcheck')
    os.makedirs(d, exist_ok=True)
    return base, d


def load():
    try:
        return os.getloadavg()[0]
    except (AttributeError, OSError):
        return None                     # Windows: not known, not judged by it


def version_of(path):
    try:
        out = subprocess.run([path, '--version'], capture_output=True, text=True, timeout=20).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    m = re.search(r'version (\d+\.\d+\.\d+)', out)
    return m.group(1) if m else None


def fetch(url, sha, dest):
    if os.path.exists(dest) and hashlib.sha256(open(dest, 'rb').read()).hexdigest() == sha:
        return dest
    say('fetching', url)
    data = urllib.request.urlopen(urllib.request.Request(url, headers={'User-Agent': 'speedcheck'}), timeout=120).read()
    got = hashlib.sha256(data).hexdigest()
    if got != sha:
        sys.exit('speedcheck: %s has SHA-256 %s, not the pinned %s: not used' % (url, got, sha))
    with open(dest + '.part', 'wb') as f:
        f.write(data)
    os.replace(dest + '.part', dest)
    return dest


def build_guest_program(arch, out, source='cbench.c'):
    g = GUESTS[arch]
    src = os.path.join(HERE, source)
    if os.path.exists(out) and os.path.getmtime(out) >= os.path.getmtime(src):
        return out
    zig = shutil.which('zig')
    if zig:
        cache = os.path.join(os.path.dirname(out), 'zig-cache')
        env = dict(os.environ, ZIG_GLOBAL_CACHE_DIR=cache, ZIG_LOCAL_CACHE_DIR=cache)
        cmd = [zig, 'cc'] + g['zig'] + ['-O2', '-static', '-o', out, src]
    elif shutil.which(g['gcc']):
        env = None
        cmd = [g['gcc']] + g.get('gcc_flags', []) + ['-O2', '-static', '-pthread', '-o', out, src]
    else:
        sys.exit('speedcheck: no compiler for the %s guest program: install zig, or %s' % (arch, g['gcc']))
    r = subprocess.run(cmd, env=env, capture_output=True, text=True)
    if r.returncode:
        sys.exit('speedcheck: the guest program did not build for %s:\n%s' % (arch, r.stderr[-2000:]))
    if arch == 'mipsel':
        # the X2000's kernel refuses a program with the legacy NaN encoding: EF_MIPS_NAN2008 must be set.  zig
        # compiles for -mnan=2008 but its linker leaves the flag clear: set here (bit 0x400 of e_flags, at 0x24)
        with open(out, 'r+b') as f:
            f.seek(0x24)
            flags = int.from_bytes(f.read(4), 'little')
            if not flags & 0x400 and zig:
                f.seek(0x24)
                f.write((flags | 0x400).to_bytes(4, 'little'))
            elif not flags & 0x400:
                f.close()
                os.remove(out)
                sys.exit('speedcheck: %s was built without -mnan=2008 (EF_MIPS_NAN2008 clear)' % src)
    return out


def initramfs(program, out):
    """A gzip'd newc cpio archive: /init (the program), /proc, /dev."""
    def entry(name, mode, data=b''):
        n = name.encode() + b'\0'
        h = '070701' + ''.join('%08X' % v for v in (0, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(n), 0))
        b = h.encode() + n
        b += b'\0' * (-len(b) % 4) + data
        return b + b'\0' * (-len(b) % 4)
    body = (entry('proc', 0o040755) + entry('dev', 0o040755) + entry('init', 0o100755, open(program, 'rb').read()) +
            entry('TRAILER!!!', 0))
    with gzip.GzipFile(out, 'wb', mtime=0) as f:
        f.write(body)
    return out


def find_stock(arch, given, sc):
    name = GUESTS[arch]['qemu'] + EXE
    places = [given, os.environ.get('SPEEDCHECK_STOCK'), os.path.join(sc, 'stock', 'build')]
    for d in places:
        if d and os.path.exists(os.path.join(d, name)):
            return os.path.join(d, name)
    onpath = shutil.which(name)
    if onpath and version_of(onpath) == QEMU_VERSION:
        return onpath
    return None


def build_stock(sc, archs):
    """QEMU as released, in its own clone and build folder under the speedcheck work folder."""
    if os.name == 'nt':
        sys.exit('speedcheck: no stock QEMU %s found; build one and give its folder with --stock' % QEMU_VERSION)
    src, bld = os.path.join(sc, 'stock', 'qemu'), os.path.join(sc, 'stock', 'build')
    say('building stock QEMU %s in %s (once; about ten minutes)' % (QEMU_VERSION, bld))
    if not os.path.isdir(src):
        subprocess.run(['git', 'clone', '--depth', '1', '-b', 'v' + QEMU_VERSION, QEMU_GIT, src], check=True)
    os.makedirs(bld, exist_ok=True)
    if not os.path.exists(os.path.join(bld, 'build.ninja')):
        subprocess.run([os.path.join(src, 'configure'), '--target-list=arm-softmmu,mipsel-softmmu', '--disable-docs',
                        '--disable-werror', '--disable-guest-agent', '--disable-tools', '--disable-gtk',
                        '--disable-sdl'], cwd=bld, check=True, stdout=subprocess.DEVNULL)
    subprocess.run(['nice', 'ninja'] + [GUESTS[a]['qemu'] for a in archs], cwd=bld, check=True,
                   stdout=subprocess.DEVNULL)


LINE = re.compile(r'^(\w+)\s+(\d+) units\s+wall\s+([\d.]+) s\s+cpu\s+([\d.]+) s\s+(\d+) /cpu-s\s+(\d+) /wall-s')


def boot_guest(arch, qemu, kernel, initrd, append, timeout=600):
    """Boots the guest with the program as /init; its console output."""
    g = GUESTS[arch]
    cmd = [qemu] + g['machine'] + ['-accel', 'tcg,tb-size=512', '-display', 'none', '-monitor', 'none', '-serial',
                                   'stdio', '-no-reboot', '-kernel', kernel, '-initrd', initrd, '-append',
                                   ' '.join(['console=' + g['console'], 'quiet', g.get('append', ''), append])]
    try:
        return subprocess.run(cmd, capture_output=True, timeout=timeout).stdout.decode('latin-1')
    except subprocess.TimeoutExpired as e:
        return (e.stdout or b'').decode('latin-1')


def run_guest(arch, qemu, kernel, initrd, scale, timeout=600):
    out = boot_guest(arch, qemu, kernel, initrd, 'CS_SCALE=%s' % scale, timeout)
    best = {}
    for l in out.splitlines():
        m = LINE.match(l.strip())
        if m:
            best[m.group(1)] = max(best.get(m.group(1), 0), int(m.group(5)))
    return best


SELFMOD = re.compile(r'selfmod: (\d+) calls checked, (\d+) stale')


def selfmod_result(out):
    """(calls, stale) from selfmod's last line, None if it never got there."""
    m = None
    for m in SELFMOD.finditer(out):
        pass
    return (int(m.group(1)), int(m.group(2))) if m else None


def selfmod_ways(arch):
    """selfmod's runs for a guest: ARM's own code and Thumb code."""
    return [('', 'ARM'), ('-T', 'Thumb')] if arch == 'arm' else [('', 'native')]


def fmt(v):
    return '%.3g M' % (v / 1e6) if v >= 1e6 else '%.3g k' % (v / 1e3) if v >= 1e4 else '%d' % v


def part_virt(opts):
    base, sc = work_dir()
    archs = [opts['only']] if opts.get('only') else list(GUESTS)
    ours_dir = opts.get('ours') or os.environ.get('SCRIBBLER_QEMU') or os.path.join(base, 'build')
    expect = json.load(open(os.path.join(HERE, 'expect.json')))
    limit = opts.get('load_limit') or 0.4 * (os.cpu_count() or 4)
    if any(not find_stock(a, opts.get('stock'), sc) for a in archs):
        build_stock(sc, archs)
    failed, judged = [], True
    for arch in archs:
        g = GUESTS[arch]
        ours = os.path.join(ours_dir, g['qemu'] + EXE)
        stock = find_stock(arch, opts.get('stock'), sc)
        if not os.path.exists(ours):
            sys.exit('speedcheck: no %s in %s (build.sh first, or --ours DIR)' % (g['qemu'], ours_dir))
        if not stock:
            sys.exit('speedcheck: no stock %s' % g['qemu'])
        kernel = fetch(g['kernel'][0], g['kernel'][1], os.path.join(sc, 'kernel-' + arch))
        prog = build_guest_program(arch, os.path.join(sc, 'cbench-' + arch))
        initrd = initramfs(prog, os.path.join(sc, 'initramfs-%s.cpio.gz' % arch))
        res = {'stock': {}, 'ours': {}}
        loads = []
        for n in range(opts.get('runs', 2)):
            for who, q in (('stock', stock), ('ours', ours)):
                loads.append(load())
                for k, v in run_guest(arch, q, kernel, initrd, opts.get('scale', 1)).items():
                    res[who][k] = max(res[who].get(k, 0), v)
        known = [l for l in loads if l is not None]
        top = max(known) if known else None
        say('\n%s guest (%s) - units per second of guest CPU time, best of %d; host load %s' % (
            arch, ' '.join(g['machine']), opts.get('runs', 2), 'unknown' if top is None else 'up to %.1f' % top))
        say('  %-34s %10s %10s %7s %6s' % ('', 'stock', 'ours', 'ratio', 'floor'))
        for key, label in ROWS:
            s, o = res['stock'].get(key), res['ours'].get(key)
            floor = expect.get(arch, {}).get(key, expect['default'])
            if not s or not o:
                say('  %-34s %10s %10s   no figure' % (label, fmt(s) if s else '-', fmt(o) if o else '-'))
                failed.append('%s %s: no figure' % (arch, key))
                continue
            ratio = o / s
            bad = ratio < floor
            say('  %-34s %10s %10s %7.2f %6.2f%s' % (label, fmt(s), fmt(o), ratio, floor, '  SLOWER' if bad else ''))
            if bad:
                failed.append('%s %s: ours/stock %.2f, floor %.2f' % (arch, key, ratio, floor))
        if top is not None and top > limit and not opts.get('force'):
            judged = False
        # correctness, whatever the load: code a program replaces must never run in its old form
        sm = build_guest_program(arch, os.path.join(sc, 'selfmod-' + arch), 'selfmod.c')
        smrd = initramfs(sm, os.path.join(sc, 'initramfs-selfmod-%s.cpio.gz' % arch))
        for flag, way in selfmod_ways(arch):
            for who, q in (('stock', stock), ('ours', ours)):
                r = selfmod_result(boot_guest(arch, q, kernel, smrd, ('-- -n 300 -q ' + flag).strip()))
                say('  selfmod (%s code), %-5s %s' % (way, who, 'did not finish' if r is None else
                                                      '%d calls checked, %d stale' % r))
                if who == 'ours' and (r is None or r[1]):
                    failed.append('%s selfmod (%s): %s' % (arch, way, 'did not finish' if r is None else
                                                            '%d STALE of %d calls' % (r[1], r[0])))
    if [f for f in failed if 'selfmod' in f]:
        say('\nFAILED (correctness - judged whatever the load):\n  ' + '\n  '.join(failed))
        return 1
    if not judged:
        say('\nNOT JUDGED: the host load went above %.1f (--load-limit, --force); figures above are for the record' % limit)
        return 2
    if failed:
        say('\nFAILED:\n  ' + '\n  '.join(failed))
        return 1
    say('\nspeedcheck virt: nothing of ours is slower than its floor')
    return 0


# ---- printers -------------------------------------------------------------------------------------------------------

PRINTERS = [('hi', 'hi-cfs-stock', 'arm'), ('k1c', 'k1c-stock', 'mipsel')]
PY_SET = r'''
import os, sys, time
def cpu():
    t = os.times(); return t[0] + t[1]
def run(name, n, fn):
    c = cpu(); fn(n); c = cpu() - c
    print('%-8s %d units  wall 0 s  cpu %.3f s  %d /cpu-s  0 /wall-s' % (name, n, c, n / max(c, 1e-3))); sys.stdout.flush()
def pyint(n):
    x = 0
    for i in range(n): x = (x + i) & 65535
def pyfloat(n):
    x = 0.5
    for i in range(n): x = x * 1.0000001 + 0.25
def g(a): return a + 1
def pycall(n):
    x = 0
    for i in range(n): x = g(x)
run('pyint', 300000, pyint); run('pyfloat', 300000, pyfloat); run('pycall', 200000, pycall)
'''


def cli():
    c = os.environ.get('SCRIBBLER_CLI') or shutil.which('scribbler')
    if not c:
        c = os.path.join(HERE, '..', '..', 'host', 'target', 'release', 'scribbler' + EXE)
    if not os.path.exists(c):
        sys.exit('speedcheck: no scribbler command (SCRIBBLER_CLI, the PATH, or host/target/release)')
    return c


def sh(cmd, timeout=None, env=None):
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, env=env)
    return r.returncode, r.stdout + r.stderr


def host_cpu(ident, seconds):
    """Percent of one host processor the printer's emulators take (Linux: /proc); None elsewhere."""
    if not os.path.isdir('/proc/self/task'):
        return None
    def snap():
        t = 0
        for p in os.listdir('/proc'):
            if not p.isdigit():
                continue
            try:
                cl = open('/proc/%s/cmdline' % p, 'rb').read()
                if b'qemu-system' in cl and ident.encode() in cl:
                    f = open('/proc/%s/stat' % p).read().rsplit(')', 1)[1].split()
                    t += int(f[11]) + int(f[12])
            except OSError:
                pass
        return t
    a, t0 = snap(), time.time()
    time.sleep(seconds)
    return 100.0 * (snap() - a) / os.sysconf('SC_CLK_TCK') / (time.time() - t0)


def part_printers(opts):
    base, sc = work_dir()
    s = cli()
    basefile = os.path.join(HERE, 'baseline.json')
    baseline = json.load(open(basefile)) if os.path.exists(basefile) else {}
    ours_dir = opts.get('ours') or os.environ.get('SCRIBBLER_QEMU')
    env = dict(os.environ, SCRIBBLER_QEMU=ours_dir) if ours_dir else None
    rc, snaps = sh([s, 'snapshots'])
    limit = opts.get('load_limit') or 0.4 * (os.cpu_count() or 4)
    now, failed, skipped, tops, correctness = {}, [], [], [], []
    for model, golden, arch in PRINTERS:
        if opts.get('only') and opts['only'] != arch:
            continue
        if golden not in snaps:
            skipped.append('%s: no golden printer %s here - skipped' % (model, golden))
            continue
        name = 'test - speedcheck ' + model
        ident = 'test-speedcheck-' + model
        sh([s, 'stop', ident]); sh([s, 'delete', ident])
        rc, out = sh([s, 'create', name, 'from=' + golden, 'fast_heat=on'])
        if rc:
            failed.append('%s: could not be made: %s' % (model, out.strip()[-200:]))
            continue
        fig = {}
        try:
            l0 = load()
            t0 = time.time()
            rc, out = sh([s, 'start', ident], timeout=300, env=env)
            rc, out = sh([s, 'wait', ident, 'ready', '--timeout', '1200'], timeout=1300)
            if rc:
                failed.append('%s: not ready: %s' % (model, out.strip()[-200:]))
                continue
            fig['ready_s'] = round(time.time() - t0)
            # correctness first, at once after ready (a busy system): code a program replaces must never run old
            sm = build_guest_program(arch, os.path.join(sc, 'selfmod-' + arch), 'selfmod.c')
            sh([s, 'push', ident, sm, '/tmp'], timeout=120)
            smb = os.path.basename(sm)
            for flag, way in selfmod_ways(arch):
                rc, out = sh([s, 'adb', ident, 'chmod +x /tmp/%s; /tmp/%s -s 30 -q %s' % (smb, smb, flag)], timeout=300)
                r = selfmod_result(out)
                fig_sm = 'did not finish' if r is None else '%d calls checked, %d stale' % r
                say('%s: selfmod (%s code) %s' % (model, way, fig_sm))
                if r is None or r[1]:
                    correctness.append('%s selfmod (%s code): %s' % (model, way, fig_sm))
            sh([s, 'adb', ident, 'rm -f /tmp/' + smb])
            sh([s, 'wait', ident, 'idle', '--timeout', '300'], timeout=400)
            time.sleep(30)
            hc = host_cpu(ident, 60)
            if hc is not None:
                fig['idle_host_cpu_pct'] = round(hc)
            prog = build_guest_program(arch, os.path.join(sc, 'cbench-' + arch))
            py = os.path.join(sc, 'pyset.py')
            open(py, 'w').write(PY_SET)
            sh([s, 'push', ident, prog, py, '/tmp'], timeout=120)
            b = os.path.basename(prog)
            rc, out = sh([s, 'adb', ident, 'chmod +x /tmp/%s; /tmp/%s 1; python3 -I /tmp/pyset.py; rm -f /tmp/%s /tmp/pyset.py'
                          % (b, b, b)], timeout=900)
            for l in out.splitlines():
                m = LINE.match(l.strip())
                if m:
                    fig[m.group(1)] = int(m.group(5))
            rc, st = sh([s, 'status', ident])
            m = re.search(r'"slow":\s*([\d.]+)', st)
            fig['factor_after'] = float(m.group(1)) if m else None
            fig['load'] = [l0, load()]
            tops.append(max(x for x in fig['load'] if x is not None) if l0 is not None else 0)
        finally:
            sh([s, 'stop', ident], timeout=120)
            sh([s, 'delete', ident], timeout=120)
        now[model] = fig
        was = baseline.get('printers', {}).get(model, {})
        say('\n%s (from %s, fast heating on; host load %s)' % (model, golden, fig.get('load')))
        say('  %-22s %10s %10s %7s' % ('', 'baseline', 'now', 'ratio'))
        for k in sorted(fig):
            if k in ('load', 'factor_after'):
                continue
            v, w = fig[k], was.get(k)
            lower_better = k in ('ready_s', 'idle_host_cpu_pct')
            if not w:
                say('  %-22s %10s %10s' % (k, '-', fmt(v)))
                continue
            ratio = (w / v) if lower_better else (v / w)        # above 1: better than the baseline
            allow = baseline.get('allow', {}).get(k, baseline.get('allow', {}).get('default', 0.8))
            bad = ratio < allow
            say('  %-22s %10s %10s %7.2f%s' % (k, fmt(w), fmt(v), ratio, '  WORSE' if bad else ''))
            if bad:
                failed.append('%s %s: %s now, %s in the baseline (%.2f, allowed %.2f)' % (model, k, fmt(v), fmt(w), ratio, allow))
        if fig.get('factor_after') not in (None, 1.0):
            say('  the printer\'s time was slowed (factor %s) when the figures were taken: per-second figures are low' % fig['factor_after'])
    for l in skipped:
        say(l)
    if correctness:
        say('\nFAILED (correctness - judged whatever the load):\n  ' + '\n  '.join(correctness + failed))
        return 1
    if opts.get('update_baseline') and now:
        rc, rev = sh(['git', '-C', HERE, 'rev-parse', '--short', 'HEAD'])
        baseline.setdefault('allow', {'default': 0.8, 'ready_s': 0.75, 'idle_host_cpu_pct': 0.75})
        baseline['build'] = rev.strip()
        baseline['date'] = time.strftime('%Y-%m-%d')
        baseline.setdefault('printers', {}).update(now)
        json.dump(baseline, open(basefile, 'w'), indent=1, sort_keys=True)
        say('\nbaseline stored in', basefile)
        return 0
    if tops and max(tops) > limit and not opts.get('force'):
        say('\nNOT JUDGED: the host load went above %.1f (--load-limit, --force)' % limit)
        return 2
    if failed:
        say('\nFAILED:\n  ' + '\n  '.join(failed))
        return 1
    if not now:
        say('\nNOTHING RUN: no printer could be checked')
        return 2
    say('\nspeedcheck printers: nothing worse than the baseline allows')
    return 0


def main(argv):
    opts, part = {}, 'virt'
    i = 0
    while i < len(argv):
        a = argv[i]
        if a in ('virt', 'printers'):
            part = a
        elif a in ('--ours', '--stock', '--only', '--runs', '--load-limit', '--scale'):
            i += 1
            if i >= len(argv):
                sys.exit('speedcheck: %s needs a value' % a)
            key = a[2:].replace('-', '_')
            opts[key] = float(argv[i]) if key in ('load_limit', 'scale') else int(argv[i]) if key == 'runs' else argv[i]
        elif a == '--force':
            opts['force'] = True
        elif a == '--update-baseline':
            opts['update_baseline'] = True
        else:
            sys.exit(__doc__ or 'usage: speedcheck.py [virt|printers] [--ours DIR] [--stock DIR] [--only arm|mipsel] '
                     '[--runs N] [--load-limit L] [--force] [--update-baseline]')
        i += 1
    if opts.get('only') and opts['only'] not in GUESTS:
        sys.exit('speedcheck: --only arm or mipsel')
    return part_virt(opts) if part == 'virt' else part_printers(opts)


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
