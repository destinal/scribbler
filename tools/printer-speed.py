#!/usr/bin/env python3
"""A whole printer's speed: how much of the time it runs at 1 (100 %), and why it is slowed.

Makes a printer that needs no firmware of a printer maker - a Creator 5 from OpenCreator from
Scratch (OCFS: public source, GPL; its package is fetched from GitHub by `create`, or given with
--package) - starts it, and watches it while its board's Linux comes up and OCFS's first start
flashes its four controller chips, which run in emulators of their own, and then for --after
seconds with the chips on their new firmware (at most --seconds in all). That is the
SoC's emulator, four chips' emulators and the `scribbler run` process together, as a person runs
them. Nothing inside the printer needs a network (it is made with none); Klipper ready is not
waited for (OCFS's first start would ask for the model on the touchscreen and then fetch Kalico).

What it reports (a table on standard output, the same in --out):
- the time factor in force (1 = the printer's time passes as this computer's; 20 = 5 % speed, the
  most it is slowed), read 20 times a second from the printer's shared clock file, over time
  (each 10 s: least, median, most) and in all; and the same, the reasons and each chip's lag
  apart for the time before and after OCFS said all chips were flashed (a chip erased, locked up
  or in its ROM loader is one case, a chip running Kalico another), with each emulator's CPU use
  in each (read every 10 s: Linux /proc; macOS ps; Windows GetProcessTimes on the processes one
  PowerShell call found; on macOS and Windows every qemu-system process on the computer is counted,
  and the report says so - a CI runner has only this printer's);
- who asks for it: the board's watch (its processors busy, or short of this computer's CPU:
  board_pct, with its busy and share figures), the chips' lag control ("slowed"), the chips'
  deadline and stall watch (deadlines), the SoC's co-processor;
- the slow-down reasons as the printer's window shows them (status's slow_for), each with its share;
- the chips' emulators' state line (factor=, board=, deadlines=, armed, moving, share=), sampled;
- the "stall at" and "lag at" lines in the chips' emulators' logs (*.err);
- the printer's status at the end.

It only reports: it fails (exit 1) only if the printer cannot be made or started.

  python3 tools/printer-speed.py [--cli PATH] [--package FILE] [--seconds 420] [--after 120] [--out FILE]
                                 [--name test-ciprinter-c5] [--show] [--keep] [--stall-watch 2|1|0]
                                 [--set KEY=VALUE] [--logs DIR] [--summary FILE]

--cli: the scribbler command line program (default: `scribbler` on PATH). SCRIBBLER_WORK says
which folder of printers (as for the program itself). --show: ask an open launcher to show the
printer's window. --keep: leave the printer (it is otherwise stopped and deleted). Only a printer
whose name begins with "test-ciprinter-" is ever deleted.
--stall-watch: SCRIBBLER_STALL_WATCH for the printer's emulators. 2 (the default): the chips'
stall watch runs although no Klipper talks to the chips (as `scribbler timing --emulators` has it);
1: only once Klipper talks to them, as a person's printer; 0: off.
"""

import argparse
import json
import os
import platform
import re
import shutil
import socket
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

PREFIX = "test-ciprinter-"
# OCFS's line on the board's console when its first start has flashed all chips ("ocfs chips: all chips are on ...")
FLASHED = "all chips are on"
CPU_EVERY = 10      # seconds between the readings of each emulator's CPU time
MODEL = "flashforge-creator5-ocfs"

# The printer's shared clock file (run/clock), as the emulators lay it out (patches/qemu-*.patch,
# ScribblerClock): int32 wanted, board_pct, board_busy, board_mean; uint32 board_seq; int32 klipper,
# core_pct, armed, chip_pct[8]; uint32 map_seq; int32 map_pct; int64 map_host, map_guest; int32
# unit_pct[8], moving, pressed, board_share.
CLOCK = struct.Struct("<iiiiIiii8iIiqq8iiii")
CLOCK_FIELDS = ["wanted", "board_pct", "board_busy", "board_mean", "board_seq", "klipper", "core_pct", "armed"] + \
    [f"chip_pct{i}" for i in range(8)] + ["map_seq", "map_pct", "map_host", "map_guest"] + \
    [f"unit_pct{i}" for i in range(8)] + ["moving", "pressed", "board_share"]


def say(*a):
    print(*a, flush=True)


class Cli:
    def __init__(self, path, env):
        self.path = path
        self.env = env

    def run(self, *args, check=True, timeout=600):
        """The program's output (and errors), into a file, not a pipe: `start` leaves the printer's run going, and on
        Windows that inherits every handle the program had - a pipe of ours would never see its end. Never waits
        longer than `timeout`: the program is then killed (TimeoutError)."""
        with tempfile.TemporaryFile() as f:
            p = subprocess.Popen([self.path, *args], env=self.env, stdin=subprocess.DEVNULL, stdout=f, stderr=subprocess.STDOUT)
            try:
                rc = p.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                p.kill()
                try:
                    p.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    pass
                f.seek(0)
                text = f.read().decode("utf-8", "replace")
                raise TimeoutError(f"scribbler {' '.join(args)}: no end in {timeout:.0f} s (killed)" + (f"; it said:\n{text.strip()}" if text.strip() else ""))
            f.seek(0)
            text = f.read().decode("utf-8", "replace")
        if check and rc:
            raise RuntimeError(f"scribbler {' '.join(args)}: exit {rc}\n{text.strip()}")
        return text

    def json(self, *args):
        try:
            return json.loads(self.run(*args, check=False, timeout=60))
        except (ValueError, TimeoutError, OSError):
            return None


def endpoint(run, name):
    """A socket of the running printer: a Unix socket in its run folder, or (Windows) a port in endpoints.json."""
    if os.name != "nt":
        p = run / f"{name}.sock"
        return ("unix", str(p)) if p.exists() else None
    try:
        port = json.loads((run / "endpoints.json").read_text()).get(name)
    except (OSError, ValueError):
        return None
    return ("tcp", int(port)) if port else None


def qmp(ep, execute, arguments=None, timeout=3.0):
    if ep is None:
        raise OSError("no such socket")
    if ep[0] == "unix":
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.settimeout(timeout)
        s.connect(ep[1])
    else:
        s = socket.create_connection(("127.0.0.1", ep[1]), timeout=timeout)
    f = s.makefile("rwb")
    try:
        def answer():
            while True:
                line = f.readline()
                if not line:
                    raise OSError("the emulator closed its monitor")
                m = json.loads(line)
                if "return" in m:
                    return m["return"]
                if "error" in m:
                    raise OSError(m["error"].get("desc", "error"))
        f.readline()    # the greeting
        f.write(b'{"execute": "qmp_capabilities"}\n')
        f.flush()
        answer()
        f.write(json.dumps({"execute": execute, "arguments": arguments or {}}).encode() + b"\n")
        f.flush()
        return answer()
    finally:
        f.close()
        s.close()


def read_clock(path):
    try:
        with open(path, "rb") as f:
            b = f.read(CLOCK.size)
    except OSError:
        return None
    if len(b) < CLOCK.size:
        return None
    return dict(zip(CLOCK_FIELDS, CLOCK.unpack(b)))


class EmulatorCpu:
    """The CPU time (s) each of the printer's emulators has used so far, by its name: "board", or a chip's
    number ("chip=N" in its command line). Linux: /proc, only processes whose folder is the printer's run
    folder. macOS: ps. Windows: the processes found once by one PowerShell call (again when one has ended,
    or at most once a minute while fewer than one per chip and board are known - a simulated chip or a
    printer not yet started has none), their times then read in this process (GetProcessTimes) - a PowerShell
    every 10 s would itself take a good share of a 4-CPU runner. On macOS and Windows every qemu-system
    process on the computer is counted (machine_wide): on a CI runner only the printer's run."""

    def __init__(self, run, expected):
        self.run, self.expected = run, expected
        self.machine_wide = not sys.platform.startswith("linux")
        self.win = {}           # pid -> (name, start time) (Windows)
        self.win_found = None   # when the processes were last looked for (Windows)
        self.k32 = None

    @staticmethod
    def name_of(cmd):
        m = re.search(r"chip=(\d+)", cmd)
        return f"chip{m.group(1)}" if m else "board"

    def read(self):
        """{name: CPU seconds}; {} where it cannot be read."""
        found = {}
        try:
            if sys.platform.startswith("linux"):
                tick = os.sysconf("SC_CLK_TCK")
                here = os.path.realpath(self.run)
                for d in Path("/proc").iterdir():
                    if not d.name.isdigit():
                        continue
                    try:
                        if not (d / "comm").read_text().startswith("qemu-system") or os.path.realpath(d / "cwd") != here:
                            continue
                        stat = (d / "stat").read_text()
                        f = stat[stat.rfind(")") + 2:].split()
                        n = self.name_of((d / "cmdline").read_bytes().replace(b"\0", b" ").decode(errors="replace"))
                        found[n] = found.get(n, 0.0) + (int(f[11]) + int(f[12])) / tick
                    except OSError:
                        continue
            elif sys.platform == "darwin":
                ps = subprocess.run(["ps", "-axww", "-o", "time=,command="], capture_output=True, text=True, timeout=10).stdout
                for l in ps.splitlines():
                    parts = l.strip().split(None, 1)
                    if len(parts) == 2 and "qemu-system" in parts[1].split(" ", 1)[0]:
                        tm = parts[0].replace("-", ":").split(":")         # [[dd-]hh:]mm:ss.ss
                        secs = 0.0
                        for x, mul in zip(reversed(tm), (1, 60, 3600, 86400)):
                            secs += float(x) * mul
                        n = self.name_of(parts[1])
                        found[n] = found.get(n, 0.0) + secs
            elif sys.platform == "win32":
                found = self._read_windows()
        except (OSError, ValueError, subprocess.SubprocessError):
            return {}
        return found

    def _find_windows(self):
        ps = ("Get-CimInstance Win32_Process -Filter \"Name like 'qemu-system%'\" | "
              "ForEach-Object { \"$($_.ProcessId)`t$($_.CommandLine)\" }")
        out = subprocess.run(["powershell", "-NoProfile", "-NonInteractive", "-Command", ps],
                             capture_output=True, text=True, timeout=30).stdout
        self.win, self.win_found = {}, time.monotonic()
        for l in out.splitlines():
            if "\t" in l:
                pid, cmd = l.split("\t", 1)
                self.win[int(pid)] = (self.name_of(cmd), None)

    def _times(self, pid):
        """(created, CPU seconds) of a running process, or None (ended, or not to be opened)."""
        if self.k32 is None:
            import ctypes
            from ctypes import wintypes
            k32 = ctypes.WinDLL("kernel32", use_last_error=True)
            k32.OpenProcess.restype = wintypes.HANDLE
            k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
            k32.GetProcessTimes.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4
            k32.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
            k32.CloseHandle.argtypes = [wintypes.HANDLE]
            self.k32, self.ct = k32, (ctypes, wintypes)
        k32, (ctypes, wintypes) = self.k32, self.ct
        h = k32.OpenProcess(0x1000, False, pid)             # PROCESS_QUERY_LIMITED_INFORMATION
        if not h:
            return None
        try:
            code = wintypes.DWORD()
            if not k32.GetExitCodeProcess(h, ctypes.byref(code)) or code.value != 259:    # STILL_ACTIVE
                return None
            ft = [wintypes.FILETIME() for _ in range(4)]    # created, exited, kernel, user; 100 ns
            if not k32.GetProcessTimes(h, *[ctypes.byref(x) for x in ft]):
                return None
            v = [x.dwHighDateTime << 32 | x.dwLowDateTime for x in ft]
            return v[0], (v[2] + v[3]) / 1e7
        finally:
            k32.CloseHandle(h)

    def _read_windows(self):
        if self.win_found is None or (len(self.win) < self.expected and time.monotonic() - self.win_found >= 60):
            self._find_windows()
        for attempt in range(2):
            found, gone = {}, False
            for pid, (n, created) in list(self.win.items()):
                r = self._times(pid)
                if r is None or (created is not None and r[0] != created):
                    gone = True                 # ended (an emulator started again, or the printer stopped)
                    continue
                self.win[pid] = (n, r[0])       # its start time: a number used again is another process
                found[n] = found.get(n, 0.0) + r[1]
            if not gone or attempt:
                break
            self._find_windows()
        return found


def cpu_between(samples, lo, hi):
    """Each emulator's CPU use between the samples nearest lo and hi (per cent of one CPU); an emulator
    whose count went down (it was started again) is counted from its new start."""
    inside = [s for s in samples if lo <= s[0] <= hi]
    if len(inside) < 2 or inside[-1][0] - inside[0][0] < 5:
        return None, 0.0
    use = {}
    for (t0, c0), (t1, c1) in zip(inside, inside[1:]):
        for name, v in c1.items():
            use[name] = use.get(name, 0.0) + (v - c0[name] if c0.get(name, v + 1) <= v else v)
    span = inside[-1][0] - inside[0][0]
    return {n: 100.0 * v / span for n, v in use.items()}, span


def field(line, key):
    m = re.search(r"(?:^|\s)" + re.escape(key) + r"(\S+)", line)
    return m.group(1) if m else None


def pct(x):
    return f"{100.0 * x:.1f} %"


def fx(v):
    return f"{v:.2f}"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--cli", default=os.environ.get("SCRIBBLER_CLI") or shutil.which("scribbler") or "scribbler")
    ap.add_argument("--package", help="the OCFS package (.ingenic); without it `create` fetches the pinned one from GitHub")
    ap.add_argument("--model", default=MODEL)
    ap.add_argument("--name", default=PREFIX + "c5")
    ap.add_argument("--seconds", type=float, default=420, help="the longest it is watched")
    ap.add_argument("--after", type=float, default=120,
                    help="how long it is watched after OCFS said all chips were flashed (0: to --seconds)")
    ap.add_argument("--out", help="also write the report here")
    ap.add_argument("--show", action="store_true", help="ask an open launcher to show the printer's window")
    ap.add_argument("--keep", action="store_true", help="leave the printer (stopped) instead of deleting it")
    ap.add_argument("--stall-watch", default="2", choices=["0", "1", "2"])
    ap.add_argument("--set", action="append", default=[], metavar="KEY=VALUE",
                    help="a setting of the printer's (scribbler set), e.g. lag_slow=1; again for more")
    ap.add_argument("--logs", help="copy the printer's logs (its emulators' .err, the console, the start's launch.log; "
                    "each up to its last 512 KiB) into this folder before it is deleted")
    ap.add_argument("--summary", help="also append the report to this Markdown file (a GitHub job's summary)")
    a = ap.parse_args()
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except AttributeError:
        pass
    if not a.name.startswith(PREFIX):
        sys.exit(f"the printer's name must begin with {PREFIX} (it is deleted afterwards)")

    env = dict(os.environ)
    if a.stall_watch == "1":
        env.pop("SCRIBBLER_STALL_WATCH", None)
    else:
        env["SCRIBBLER_STALL_WATCH"] = a.stall_watch
    cli = Cli(a.cli, env)
    report = []

    def out(line=""):
        report.append(line)
        say(line)

    # ---- the printer (whatever fails, the report is still written with what is known, and the printer taken away)
    failure = None
    made_s = started_s = None
    machine = None
    run = None
    chips = []
    st = {}
    try:
        if cli.json("status", a.name) is not None:
            say(f"{a.name} is there from before: deleted first")
            cli.run("stop", a.name, check=False, timeout=120)
            cli.run("delete", a.name, check=False, timeout=120)
        t0 = time.time()
        args = ["create", a.name, a.model] + ([a.package] if a.package else []) + ["adb=off"]
        say("$ scribbler " + " ".join(args))
        say(cli.run(*args, timeout=600).strip())
        made_s = time.time() - t0
        cli.run("set", a.name, "network=none", *a.set, timeout=120)
        st = cli.json("status", a.name) or {}
        if not st.get("dir"):
            raise RuntimeError(f"scribbler status {a.name}: no printer folder")
        machine = Path(st["dir"])
        run = machine / "run"
        chips = [c.get("name") for c in st.get("chips") or [] if c.get("name")]
        t0 = time.time()
        say(f"$ scribbler start {a.name}   (SCRIBBLER_STALL_WATCH={env.get('SCRIBBLER_STALL_WATCH', 'unset')})")
        say(cli.run("start", a.name, timeout=150).strip())
        started_s = time.time() - t0
        if a.show:
            cli.run("window", a.name, "open", check=False, timeout=60)
    except Exception as e:  # noqa: BLE001 - reported, not hidden
        failure = f"{type(e).__name__}: {e}"
        say(f"FAILED: {failure}")

    # ---- watching it
    clock_samples = []          # (t, clock dict) 20 a second
    stop = threading.Event()

    def clock_reader():
        path = run / "clock"
        t_start = time.monotonic()
        while not stop.is_set():
            c = read_clock(path)
            if c:
                clock_samples.append((time.monotonic() - t_start, c))
            stop.wait(0.05)

    reader = threading.Thread(target=clock_reader, daemon=True)
    # (after a failed start too, if the printer's run went on: what it did is the point)
    watch = run is not None and (failure is None or (run / "clock").exists())
    if watch:
        reader.start()
    status_samples = []         # (t, slow, slow_for, behind_ms)
    progress = []               # (t, line): OCFS's own lines on the board's console
    console_at = 0
    state_samples = []          # (t, chip, state line)
    cpu_samples = []            # (t, {emulator: CPU seconds so far}), every CPU_EVERY s
    emu_cpu = EmulatorCpu(run, len(chips) + 1) if run else None
    errors = {}
    t_start = time.monotonic()
    next_t = 0.0
    while watch and time.monotonic() - t_start < a.seconds:
        t = time.monotonic() - t_start
        flashed = next((pt for pt, pl in progress if FLASHED in pl), None)
        if flashed is not None and a.after > 0 and t - flashed >= a.after:
            break
        first = endpoint(run, f"{chips[0]}-qmp") if chips else None
        try:
            s = json.loads(qmp(first, "qom-get", {"path": "/machine", "property": "status"}))
            status_samples.append((t, s.get("slow", 1.0), s.get("slow_for", ""), s.get("behind_ms", [])))
        except (OSError, ValueError) as e:
            errors["status"] = errors.get("status", 0) + 1
        try:
            with open(run / "console.log", "rb") as f:
                f.seek(console_at)
                more = f.read()
            cut = more.rfind(b"\n") + 1
            console_at += cut
            for l in more[:cut].decode("utf-8", "replace").splitlines():
                if l.startswith("ocfs"):
                    progress.append((t, l.strip()))
        except OSError:
            pass
        for c in chips:
            try:
                line = qmp(endpoint(run, f"{c}-qmp"), "qom-get", {"path": "/machine", "property": "state"})
                state_samples.append((t, c, line))
            except (OSError, ValueError):
                errors[f"state {c}"] = errors.get(f"state {c}", 0) + 1
        if emu_cpu and next_t % CPU_EVERY == 0:
            c = emu_cpu.read()
            if c:
                cpu_samples.append((time.monotonic() - t_start, c))
        next_t += 1.0
        time.sleep(max(0.0, next_t - (time.monotonic() - t_start)))
    stop.set()
    if watch:
        reader.join()

    # ---- what the printer is at the end
    st = (cli.json("status", a.name) or st) if machine else st
    errs = {}
    for f in sorted(run.glob("*.err")) if run else []:
        try:
            errs[f.stem] = f.read_text(errors="replace").splitlines()
        except OSError:
            pass
    console = []
    launch = []
    try:
        console = (run / "console.log").read_text(errors="replace").splitlines()
    except (OSError, TypeError):
        pass
    try:
        launch = (machine / "launch.log").read_text(errors="replace").splitlines()
    except (OSError, TypeError):
        pass

    # ---- the report
    out("== scribbler: a whole printer's speed (tools/printer-speed.py)")
    out(f"host: {platform.system()} {platform.release()} ({platform.version()}), {platform.machine()}, {os.cpu_count()} logical CPUs")
    out(f"printer: {a.model}, chips {', '.join(chips) or '?'} ({', '.join(c.get('kind', '?') for c in st.get('chips') or [])}); "
        f"network none, adb off{''.join(', ' + x for x in a.set)}; SCRIBBLER_STALL_WATCH={env.get('SCRIBBLER_STALL_WATCH', 'unset')}")
    if failure:
        out(f"FAILED: {failure}")
    out(f"made in {made_s if made_s is None else round(made_s)} s, started in {started_s if started_s is None else round(started_s, 1)} s; watched {time.monotonic() - t_start:.0f} s: {len(clock_samples)} readings of the clock file, "
        f"{len(status_samples)} of the status, {len(state_samples)} chip state lines" + (f"; failed reads: {errors}" if errors else ""))
    out()
    if clock_samples:
        def factor(c):
            return max(c["map_pct"], 100) / 100.0
        fs = [factor(c) for _, c in clock_samples]
        out("-- the time factor in force (1 = full speed; 20 = 5 %), from the clock file")
        out(f"{'seconds':>9} {'least':>7} {'median':>7} {'most':>7} {'>1.05':>8} {'at 20':>8}  {'board':>7} {'lag':>7} {'chips':>7} {'busy>93%':>8} {'share<1000':>10} {'share0':>7} {'share~':>7}")
        step = 10.0
        end = clock_samples[-1][0]
        b = 0.0
        while b <= end:
            part = [c for t, c in clock_samples if b <= t < b + step]
            if part:
                v = [factor(c) for c in part]
                n = len(part)
                out(f"{b:4.0f}-{b + step:<4.0f} {min(v):7.2f} {statistics.median(v):7.2f} {max(v):7.2f} "
                    f"{sum(x > 1.05 for x in v) / n * 100:7.0f}% {sum(x >= 19.99 for x in v) / n * 100:7.0f}%  "
                    f"{sum(c['board_pct'] > 100 for c in part) / n * 100:6.0f}% "
                    f"{sum(c['wanted'] > 100 for c in part) / n * 100:6.0f}% "
                    f"{sum(max(c[f'chip_pct{i}'] for i in range(8)) > 100 for c in part) / n * 100:6.0f}% "
                    f"{sum(c['board_busy'] > 930 for c in part) / n * 100:7.0f}% "
                    f"{sum(c['board_share'] < 1000 for c in part) / n * 100:9.0f}% "
                    f"{sum(c['board_share'] == 0 for c in part) / n * 100:6.0f}% "
                    f"{statistics.median(c['board_share'] for c in part):7.0f}")
            b += step
        n = len(fs)
        out(f"{'all':>9} {min(fs):7.2f} {statistics.median(fs):7.2f} {max(fs):7.2f} {sum(x > 1.05 for x in fs) / n * 100:7.0f}% "
            f"{sum(x >= 19.99 for x in fs) / n * 100:7.0f}%")
        out(f"mean factor {statistics.mean(fs):.2f}: the printer ran at {100.0 / statistics.mean(fs):.0f} % of full speed on average")
        out("(board: the board's watch asked (board_pct); lag: the chips' lag control (wanted); chips: a chip's deadline or stall "
            "watch (chip_pct); busy>93%: the board's busiest processor; share<1000: the board got less of this computer's CPU than "
            "its running processors take; share0: it read 0; share~: its median, per mille)")
        last = clock_samples[-1][1]
        kl = 0
        mv = 0
        ar = 0
        for _, c in clock_samples:
            kl |= c["klipper"]
            mv |= c["moving"]
            ar |= c["armed"]
        out(f"Klipper seen on chips (bits) {kl:#x}, moving {mv:#x}, deadlines open {ar:#x}; co-processor asked {sum(c['core_pct'] > 100 for _, c in clock_samples)} times; "
            f"units asked {sum(max(c[f'unit_pct{i}'] for i in range(8)) > 100 for _, c in clock_samples)} times")
        shares = [c["board_share"] for _, c in clock_samples]
        busy = [c["board_busy"] for _, c in clock_samples]
        out("-- the board's watch (its own figures, published whether or not Klipper runs)")
        out(f"busiest processor not halted (per mille of each 10 ms): median {statistics.median(busy):.0f}, most {max(busy)}; "
            f"above 930 in {sum(x > 930 for x in busy) / n * 100:.0f} % of readings")
        out(f"board_share (the CPU this computer gave the board's emulator against what its running processors take, "
            f"per mille): least {min(shares)}, median {statistics.median(shares):.0f}, most {max(shares)}; "
            f"0 in {sum(x == 0 for x in shares) / n * 100:.1f} % of readings, under 500 in {sum(x < 500 for x in shares) / n * 100:.1f} %")
        hot = [c for _, c in clock_samples if c["board_busy"] > 930]
        if hot:
            hs = [c["board_share"] for c in hot]
            would = [min(20.0, 1000.0 / max(x, 50)) for x in hs]
            out(f"  while the board was busy (busiest > 930, {len(hot)} readings): board_share least {min(hs)}, "
                f"median {statistics.median(hs):.0f}, 0 in {sum(x == 0 for x in hs) / len(hs) * 100:.1f} %; the factor the watch's floor "
                f"would ask for there once Klipper moves something (1000 / share, at most 20): median {statistics.median(would):.2f}, "
                f"at 20 in {sum(x >= 19.99 for x in would) / len(would) * 100:.0f} %")
        else:
            out("  the board was never busy above 930 per mille: the watch's floor would not have been reached")
        out(f"board_pct (what the watch asked for): above 100 in {sum(c['board_pct'] > 100 for _, c in clock_samples) / n * 100:.0f} % of readings, "
            f"most {max(c['board_pct'] for _, c in clock_samples) / 100:.2f}")
        out()
    out("-- the slow-down reasons as the window shows them (status slow_for), each with its share of the status readings")
    if status_samples:
        n = len(status_samples)
        counts = {}
        for _, slow, why, _ in status_samples:
            for w in [x.strip() for x in why.split(",") if x.strip()] or ["(none)"]:
                counts[w] = counts.get(w, 0) + 1
        for w, k in sorted(counts.items(), key=lambda x: -x[1]):
            out(f"  {w:<32} {k * 100 / n:5.1f} %")
        slows = [x[1] for x in status_samples]
        out(f"  status's factor: median {statistics.median(slows):.2f}, most {max(slows):.2f}")
        behind = [x[3] for x in status_samples if x[3]]
        if behind:
            out("  each chip behind this computer's clock (ms; in the order status lists the chips):")
            for i in range(max(len(b) for b in behind)):
                v = [b[i] for b in behind if len(b) > i]
                name = chips[i] if i < len(chips) else f"chip {i}"
                out(f"    {name:<14} median {statistics.median(v):7.1f}, most {max(v):7.1f}, over 1.5 in {sum(x > 1.5 for x in v) / len(v) * 100:3.0f} %")
    else:
        out("  (no status read)")
    out()
    out("-- the chips' emulators' state line (factor, board busy/factor, deadlines, armed, moving, late, share), sampled")
    if state_samples:
        keys = ["factor=", "board=", "deadlines=", "slowed=", "armed=", "moving=", "late=", "share="]
        shown = 0
        prev = None
        for t, c, line in state_samples:
            if c != chips[0]:
                continue
            summary = " ".join(f"{k}{field(line, k)}" for k in keys if field(line, k) is not None)
            if summary != prev or t >= state_samples[-1][0]:
                if shown < 40:
                    out(f"  {t:6.1f} s {c}: {summary}")
                shown += 1
                prev = summary
        if shown > 40:
            out(f"  ... {shown - 40} more changes")
    else:
        out("  (none read)")
    out()
    out("-- how far OCFS's first start got (its lines on the board's console, with the second they were seen)")
    for t, l in progress[:30]:
        out(f"  {t:6.1f} s  {l[:150]}")
    if not progress:
        out("  (none)")
    out()
    out("-- the chips' emulators' logs: \"stall at\" and \"lag at\" lines, and warnings")
    any_line = False
    for name, lines in errs.items():
        st_l = [l for l in lines if l.startswith("stall at")]
        lg_l = [l for l in lines if l.startswith("lag at")]
        if st_l or lg_l:
            any_line = True
            out(f"  {name}.err: {len(st_l)} stall, {len(lg_l)} lag")
            for l in (st_l[:5] + lg_l[:5]):
                out(f"    {l}")
    for name, lines in errs.items():
        for l in [l for l in lines if "warning:" in l and "has no peer" not in l][:3]:
            any_line = True
            out(f"  {name}.err: {l[:200]}")
    if not any_line:
        out("  none")
    out()
    out("-- the printer at the end")
    for l in launch[-15:]:
        out(f"  launch.log: {l[:200]}")
    out(f"  running: {st.get('running')}; chips: " + ", ".join(f"{c.get('name')} {c.get('running_as', c.get('kind'))} {c.get('state', '?')}" for c in st.get("chips") or []))
    pr = st.get("printer") or {}
    out(f"  slow {pr.get('slow')} for \"{pr.get('slow_for', '')}\", behind_ms {pr.get('behind_ms')}")
    tail = [l for l in console if l.strip()][-3:]
    for l in tail:
        out(f"  console: {l[:160]}")
    for name in ("pad",):
        for l in errs.get(name, [])[-(15 if failure else 3):]:
            out(f"  {name}.err: {l[:160]}")
    flashed = next((pt for pt, pl in progress if FLASHED in pl), None)
    out("-- before and after OCFS said all chips were flashed" + (f" ({flashed:.0f} s)" if flashed is not None else ": it did not say so"))
    for label, lo, hi in (("before", 0.0, flashed if flashed is not None else float("inf")), ("after", flashed, float("inf"))):
        if lo is None:
            continue
        v = [max(c["map_pct"], 100) / 100.0 for t, c in clock_samples if lo <= t < hi]
        ss = [x for x in status_samples if lo <= x[0] < hi]
        if not v:
            out(f"  {label}: no reading")
            continue
        why = {}
        for _, _, w, _ in ss:
            for x in [x.strip() for x in w.split(",") if x.strip()] or ["(none)"]:
                why[x] = why.get(x, 0) + 1
        out(f"  {label} ({hi - lo if hi != float('inf') else (clock_samples[-1][0] - lo):.0f} s): factor least {min(v):.2f}, median {statistics.median(v):.2f}, "
            f"most {max(v):.2f}, mean {statistics.mean(v):.2f}, at 20 in {sum(x >= 19.99 for x in v) * 100 / len(v):.0f} %; reasons: "
            + (", ".join(f"{w} {k * 100 / len(ss):.0f} %" for w, k in sorted(why.items(), key=lambda x: -x[1])) or "-"))
        behind = [x[3] for x in ss if x[3]]
        for i in range(max((len(b) for b in behind), default=0)):
            b = [x[i] for x in behind if len(x) > i]
            name = chips[i] if i < len(chips) else f"chip {i}"
            out(f"    {name:<14} behind median {statistics.median(b):7.1f} ms, most {max(b):7.1f}")
        use, span = cpu_between(cpu_samples, lo, hi)
        if use:
            def label_of(n):
                return chips[int(n[4:])] if n.startswith("chip") and int(n[4:]) < len(chips) else n
            out(f"    CPU (per cent of one of this computer's {os.cpu_count()}, over {span:.0f} s"
                + ("; every qemu-system process on this computer, not only this printer's" if emu_cpu.machine_wide else "") + "): "
                + ", ".join(f"{label_of(n)} {v:.0f}" for n, v in sorted(use.items())) + f"; in all {sum(use.values()):.0f}")
        else:
            out("    CPU: not read")
    out()
    fs = [max(c["map_pct"], 100) / 100.0 for _, c in clock_samples]
    if fs:
        verdict = "FULL SPEED" if statistics.median(fs) <= 1.05 else ("AT THE FLOOR (1/20)" if statistics.median(fs) >= 19.99 else "SLOWED")
        sh = [c["board_share"] for _, c in clock_samples]
        out(f"RESULT: {verdict}: median factor {statistics.median(fs):.2f}, slowed (>1.05) {sum(x > 1.05 for x in fs) * 100 / len(fs):.0f} % of the time; "
            f"board_share median {statistics.median(sh):.0f}, 0 in {sum(x == 0 for x in sh) * 100 / len(sh):.1f} % of readings")
    else:
        out("RESULT: no reading of the clock file" + (f" ({failure})" if failure else ""))
    if a.out:
        Path(a.out).write_text("\n".join(report) + "\n", encoding="utf-8")
    if a.summary:
        with open(a.summary, "a", encoding="utf-8") as f:
            f.write(f"### A whole printer's speed: {platform.system()}\n\n```\n" + "\n".join(report) + "\n```\n")

    # ---- the logs, then away with it
    if a.logs:
        dest = Path(a.logs)
        dest.mkdir(parents=True, exist_ok=True)
        files = ([machine / "launch.log"] if machine else []) + (sorted(run.glob("*.err")) + [run / "console.log"] if run else [])
        for f in files:
            try:
                with open(f, "rb") as src:
                    src.seek(0, os.SEEK_END)
                    size = src.tell()
                    src.seek(max(0, size - (512 << 10)))
                    (dest / f.name).write_bytes(src.read())
            except OSError:
                pass
    for args in (["stop", a.name], [] if a.keep else ["delete", a.name]):
        if args and machine:
            try:
                cli.run(*args, check=False, timeout=120)
            except (TimeoutError, OSError) as e:
                say(f"{' '.join(args)}: {e}")
    return 1 if failure else 0


if __name__ == "__main__":
    sys.exit(main())
