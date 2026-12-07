#!/usr/bin/env python3
"""A/B test of input shapers on emulated printers: the same moves with no shaper, with Klipper's
SHAPER_CALIBRATE, and with a calibration of your own, each judged by the vibration recorder.

  shaper-ab.py GOLDEN [--variants none,klipper,custom] [--repeats 3] [--custom-gcode FILE]
               [--custom-cmd "CMD {id}"] [--gcode FILE.gcode] [--set KEY=VALUE]... [--out DIR]

For each variant and repeat, one after the other (one printer at a time):
  1. a copy of the golden printer GOLDEN (`scribbler create NAME from=GOLDEN`, with the --set
     settings: fast_heat=on, resonance=FILE ...), started (`scribbler start`, or --start-cmd);
  2. the calibration, with the vibration recorder on (its printer time and host time, the time
     factor) and Klipper's own CPU time read from the printer's /proc before and after:
       none     SET_INPUT_SHAPER SHAPER_FREQ_X=0 SHAPER_FREQ_Y=0 (shaping off);
       klipper  SHAPER_CALIBRATE with its defaults, then its recommended shapers set with
                SET_INPUT_SHAPER (read from Klipper's messages, else from printer.cfg's saved block);
       custom   your G-code lines (--custom-gcode, one command a line) and/or your command
                (--custom-cmd, {id} the copy's id: a recipe, FieldShaper's script ...);
  3. the moves (--gcode FILE through `scribbler run-test`, else a built-in pattern of sharp moves
     and pauses sent as G-code) with the recorder on: deviation RMS and peak, the energy left
     after each move, its frequency (src/vib.rs);
  4. stopped and deleted (--keep keeps them).
The report (DIR/report.json and a table): per variant, each figure's mean, min, max and spread
over the repeats.

What is measured is the model's vibration of the head (qemu printer_boards.c's resonance model:
its default, or the profile given with --set resonance=FILE) - not a real printer's. Klipper's
CPU time is the EMULATED processor's: it compares variants on the same printer, not with real
hardware in absolute terms. Shaper settings go only through Klipper's own commands or yours;
nothing here edits a printer's files. The installed `scribbler` is used (--scribbler PATH).
"""
import argparse
import json
import math
import os
import re
import shlex
import subprocess
import sys
import time

SHAPER_RE = re.compile(r"Recommended shaper_type_([xy]) = (\w+), shaper_freq_\1 = ([0-9.]+) Hz")
SAVED_RE = re.compile(r"#\*#\s*shaper_(type|freq)_([xy])\s*=\s*(\S+)")
CPU_LABEL = "emulated CPU - not comparable to real hardware in absolute terms"


def log(*a):
    print(time.strftime("%H:%M:%S"), *a, file=sys.stderr, flush=True)


class Scribbler:
    def __init__(self, exe, timeout):
        self.exe = exe
        self.timeout = timeout

    def run(self, *args, timeout=None, check=True):
        cmd = [self.exe] + [str(a) for a in args]
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout or self.timeout)
        if check and r.returncode != 0:
            raise RuntimeError("%s: exit %d: %s" % (" ".join(cmd[:4]), r.returncode, (r.stderr or r.stdout).strip()[-800:]))
        return r

    def json(self, *args, **kw):
        out = self.run(*args, **kw).stdout
        try:
            return json.loads(out)
        except ValueError:
            raise RuntimeError("%s: not JSON: %s" % (" ".join(map(str, args[:3])), out[-400:]))

    def gcode(self, pid, script, timeout=None):
        """A G-code command, and until Klipper has done it: over Creality's LAN service (a stock K1) the answer comes
        before the command has run, so the printer is waited for until it is idle again (not busy)."""
        r = self.run("gcode", pid, script, timeout=timeout)
        time.sleep(3)
        w = self.run("wait", pid, "idle", "--timeout", "%ds" % int(timeout or self.timeout), "--quiet", check=False, timeout=None)
        if w.returncode != 0:
            raise RuntimeError("%s: the printer did not come back to idle: %s" % (script.split()[0], (w.stderr or w.stdout).strip()[-300:]))
        return r

    def adb(self, pid, command):
        return self.run("adb", pid, command, check=False, timeout=120)


def klipper_cpu(s, pid):
    """Klipper's processor time so far, s (utime + stime of the klippy processes), from the printer's /proc."""
    r = s.adb(pid, "for d in /proc/[0-9]*; do grep -q klippy.py $d/cmdline 2>/dev/null && cat $d/stat; done; "
                   "getconf CLK_TCK 2>/dev/null || echo 100")
    lines = [l for l in r.stdout.splitlines() if l.strip()]
    if r.returncode != 0 or not lines:
        return None
    try:
        tck = float(lines[-1])
    except ValueError:
        tck = 100.0
    total = 0
    for l in lines[:-1]:
        f = l.rsplit(")", 1)[-1].split()
        if len(f) > 13:
            total += int(f[11]) + int(f[12])       # utime, stime: fields 14 and 15 of stat
    return total / tck


def recommended(s, pid, cfg_path):
    """The shapers SHAPER_CALIBRATE recommended: {axis: (type, freq)}, from Klipper's messages, else printer.cfg's saved block."""
    out = {}
    r = s.run("messages", pid, check=False, timeout=60)
    for m in SHAPER_RE.finditer(r.stdout):
        out[m.group(1)] = (m.group(2), float(m.group(3)))
    if len(out) == 2:
        return out
    r = s.adb(pid, "cat %s" % shlex.quote(cfg_path))
    saved = {}
    for m in SAVED_RE.finditer(r.stdout):
        saved.setdefault(m.group(2), {})[m.group(1)] = m.group(3)
    for ax, v in saved.items():
        if "type" in v and "freq" in v and ax not in out:
            out[ax] = (v["type"], float(v["freq"]))
    return out


def pattern(center, span, speed, accel):
    """The built-in moves: sharp out-and-back moves in X, Y and diagonally, each followed by a pause to settle in."""
    cx, cy = center
    lines = ["G28", "G90", "M204 S%d" % accel, "G1 Z5 F600", "G1 X%.1f Y%.1f F%d" % (cx, cy, speed * 60), "G4 P500"]
    moves = [(span, 0), (0, span), (span * 0.7, span * 0.7), (span * 0.7, -span * 0.7), (span / 4, 0), (0, span / 4)]
    for rep in range(3):
        for dx, dy in moves:
            for sign in (1, -1):
                lines.append("G1 X%.2f Y%.2f F%d" % (cx + sign * dx / 2, cy + sign * dy / 2, speed * 60))
                lines.append("G4 P400")
            lines.append("G1 X%.1f Y%.1f F%d" % (cx, cy, speed * 60))
            lines.append("G4 P400")
    lines.append("M400")
    return lines


def vib_run(s, pid, path, body):
    """The recorder on around body(); -> the run's summary."""
    s.json("vib", pid, "start", path)
    try:
        body()
    finally:
        r = s.json("vib", pid, "stop")
    return r["run"]


def one(s, a, variant, rep, out_dir):
    name = "ab-%s-%d-%d" % (variant, rep, os.getpid())
    made = s.run("create", name, "from=%s" % a.golden, *a.set, timeout=1800).stdout
    m = re.search(r"made: (\S+)", made)
    if not m:
        raise RuntimeError("create: no id in %r" % made[-300:])
    pid = m.group(1)
    res = {"variant": variant, "repeat": rep, "printer": pid}
    try:
        log(variant, rep, "starting", pid)
        if a.start_cmd:
            subprocess.Popen(a.start_cmd.replace("{id}", shlex.quote(pid)), shell=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        else:
            s.run("start", pid, timeout=600)
        r = s.run("wait", pid, "idle", "--timeout", a.ready_timeout, timeout=None, check=False)
        if r.returncode != 0:
            raise RuntimeError("not idle: %s" % r.stderr.strip()[-300:])
        cpu0, t0 = klipper_cpu(s, pid), time.time()

        def calibrate():
            if variant == "none":
                s.gcode(pid, "SET_INPUT_SHAPER SHAPER_FREQ_X=0 SHAPER_FREQ_Y=0")
            elif variant == "klipper":
                s.gcode(pid, "G28", timeout=900)
                s.gcode(pid, "SHAPER_CALIBRATE", timeout=a.calibration_timeout)
                rec = recommended(s, pid, a.cfg_path)
                res["shapers"] = {ax: {"type": t, "freq": f} for ax, (t, f) in rec.items()}
                if len(rec) < 2:
                    raise RuntimeError("SHAPER_CALIBRATE: no recommended shapers found (%s)" % rec)
                s.gcode(pid, "SET_INPUT_SHAPER SHAPER_TYPE_X=%s SHAPER_FREQ_X=%.1f SHAPER_TYPE_Y=%s SHAPER_FREQ_Y=%.1f"
                        % (rec["x"][0], rec["x"][1], rec["y"][0], rec["y"][1]))
            else:
                if a.custom_gcode:
                    with open(a.custom_gcode) as f:
                        for line in f:
                            line = line.split(";", 1)[0].strip()
                            if line:
                                s.gcode(pid, line, timeout=a.calibration_timeout)
                if a.custom_cmd:
                    subprocess.run(a.custom_cmd.replace("{id}", shlex.quote(pid)), shell=True, check=True, timeout=a.calibration_timeout)
        res["calibration"] = vib_run(s, pid, os.path.join(out_dir, name + "-calibration.csv"), calibrate)
        res["calibration"]["host_s"] = round(time.time() - t0, 1)
        cpu1 = klipper_cpu(s, pid)
        res["klipper_cpu_s"] = round(cpu1 - cpu0, 2) if cpu0 is not None and cpu1 is not None else None

        def moves():
            if a.gcode:
                r = s.run("run-test", pid, a.gcode, "--timeout", a.print_timeout, "--logs", os.path.join(out_dir, name + "-logs"), timeout=None, check=False)
                res["print_result"] = r.stdout.strip()[-400:]
                if r.returncode != 0:
                    raise RuntimeError("run-test: %s" % r.stdout.strip()[-300:])
            else:
                # (a line at a time: Creality's LAN service takes one command a call)
                lines = pattern(a.center, a.span, a.speed, a.accel)
                for line in lines[:-1]:
                    s.run("gcode", pid, line, timeout=120)
                s.gcode(pid, lines[-1], timeout=1800)
        res["print"] = vib_run(s, pid, os.path.join(out_dir, name + "-print.csv"), moves)
    except Exception as e:
        res["error"] = str(e)
        log(variant, rep, "FAILED:", e)
    finally:
        if not a.keep:
            s.run("stop", pid, check=False, timeout=600)
            s.run("wait", pid, "off", "--timeout", "10m", "--quiet", check=False, timeout=700)
            s.run("delete", pid, check=False, timeout=600)
    return res


def stats(vals):
    vals = [v for v in vals if isinstance(v, (int, float))]
    if not vals:
        return None
    mean = sum(vals) / len(vals)
    sd = math.sqrt(sum((v - mean) ** 2 for v in vals) / (len(vals) - 1)) if len(vals) > 1 else 0.0
    return {"mean": round(mean, 4), "min": min(vals), "max": max(vals), "sd": round(sd, 4), "n": len(vals)}


FIGURES = [
    ("calibration printer s", lambda r: r["calibration"]["printer_s"]),
    ("calibration host s", lambda r: r["calibration"]["host_s"]),
    ("calibration time factor", lambda r: r["calibration"]["time_factor"]),
    ("calibration slow % (max)", lambda r: r["calibration"]["slow_pct"]["max"]),
    ("Klipper CPU s (emulated *)", lambda r: r["klipper_cpu_s"]),
    ("moves: residual energy um^2 s", lambda r: r["print"]["energy_um2s"]["settling"]),
    ("moves: total energy um^2 s", lambda r: r["print"]["energy_um2s"]["total"]),
    ("moves: settling RMS um (mean)", lambda r: r["print"]["settle_rms_um_mean"]),
    ("moves: peak X um", lambda r: r["print"]["peak_um"][0]),
    ("moves: peak Y um", lambda r: r["print"]["peak_um"][1]),
    ("moves: dominant Hz", lambda r: r["print"]["dominant_hz"]),
    ("moves: printer s", lambda r: r["print"]["printer_s"]),
]


def summarise(results, variants):
    out = {}
    for v in variants:
        runs = [r for r in results if r["variant"] == v and "error" not in r]
        figs = {}
        for name, get in FIGURES:
            vals = []
            for r in runs:
                try:
                    vals.append(get(r))
                except (KeyError, TypeError, IndexError):
                    pass
            figs[name] = stats(vals)
        out[v] = {"runs": len(runs), "failed": sum(1 for r in results if r["variant"] == v and "error" in r), "figures": figs,
                  "shapers": [r.get("shapers") for r in runs if r.get("shapers")]}
    return out


def table(summary, variants):
    w = max(len(n) for n, _ in FIGURES)
    lines = ["%-*s  %s" % (w, "", "  ".join("%22s" % v for v in variants))]
    for name, _ in FIGURES:
        cells = []
        for v in variants:
            st = summary[v]["figures"].get(name)
            cells.append("%22s" % ("-" if not st else "%.4g +- %.2g" % (st["mean"], st["sd"])))
        lines.append("%-*s  %s" % (w, name, "  ".join(cells)))
    if "none" in summary and summary["none"]["figures"].get("moves: residual energy um^2 s"):
        base = summary["none"]["figures"]["moves: residual energy um^2 s"]["mean"]
        for v in variants:
            st = summary[v]["figures"].get("moves: residual energy um^2 s")
            if v != "none" and st and base:
                lines.append("%s: residual energy %.1f %% of none's" % (v, 100 * st["mean"] / base))
    lines.append("* " + CPU_LABEL)
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    ap.add_argument("golden", help="the golden printer (snapshot) the copies are made from")
    ap.add_argument("--variants", default="none,klipper", help="none, klipper, custom (default none,klipper)")
    ap.add_argument("--repeats", type=int, default=3)
    ap.add_argument("--custom-gcode", help="the custom calibration: G-code, a command a line")
    ap.add_argument("--custom-cmd", help="the custom calibration: your own shell command, run on this computer as you ({id}: the copy's id, quoted)")
    ap.add_argument("--gcode", help="a G-code file to print (scribbler run-test) in place of the built-in moves")
    ap.add_argument("--set", action="append", default=[], metavar="KEY=VALUE", help="settings of the copies (as `scribbler set`)")
    ap.add_argument("--start-cmd", help="how to start a copy: your own shell command, run as you ({id}: its id, quoted; default: scribbler start ID)")
    ap.add_argument("--scribbler", default="scribbler", help="the scribbler program (default: on the PATH)")
    ap.add_argument("--cfg-path", default="/usr/data/printer_data/config/printer.cfg", help="printer.cfg on the printer (read only)")
    ap.add_argument("--center", nargs=2, type=float, default=[110, 110])
    ap.add_argument("--span", type=float, default=60, help="the built-in moves' length, mm")
    ap.add_argument("--speed", type=float, default=250, help="mm/s")
    ap.add_argument("--accel", type=float, default=10000, help="mm/s^2")
    ap.add_argument("--ready-timeout", default="40m")
    ap.add_argument("--print-timeout", default="2h")
    ap.add_argument("--calibration-timeout", type=float, default=7200)
    ap.add_argument("--out", default="shaper-ab-%s" % time.strftime("%Y%m%d-%H%M%S"))
    ap.add_argument("--keep", action="store_true", help="keep the copies (default: deleted at the end)")
    a = ap.parse_args()
    variants = [v.strip() for v in a.variants.split(",") if v.strip()]
    for v in variants:
        if v not in ("none", "klipper", "custom"):
            ap.error("variant %r: none, klipper or custom" % v)
    if "custom" in variants and not (a.custom_gcode or a.custom_cmd):
        ap.error("custom: --custom-gcode FILE and/or --custom-cmd CMD")
    out_dir = os.path.abspath(a.out)
    os.makedirs(out_dir, exist_ok=True)
    s = Scribbler(a.scribbler, 1800)
    results = []
    for rep in range(1, a.repeats + 1):
        for v in variants:
            results.append(one(s, a, v, rep, out_dir))
            with open(os.path.join(out_dir, "runs.json"), "w") as f:
                json.dump(results, f, indent=2)
    summary = summarise(results, variants)
    report = {"golden": a.golden, "settings": a.set, "variants": variants, "repeats": a.repeats,
              "moves": a.gcode or {"built_in": {"center": a.center, "span": a.span, "speed": a.speed, "accel": a.accel}},
              "measured": "the head's vibration in the emulator's resonance model (not a real printer's); "
                          "Klipper's CPU time: " + CPU_LABEL,
              "summary": summary, "runs": results}
    with open(os.path.join(out_dir, "report.json"), "w") as f:
        json.dump(report, f, indent=2)
    print(table(summary, variants))
    print("report: %s" % os.path.join(out_dir, "report.json"))
    return 0 if all("error" not in r for r in results) else 1


if __name__ == "__main__":
    sys.exit(main())
