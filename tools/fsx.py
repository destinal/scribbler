#!/usr/bin/env python3
"""Read scribbler's synchronised export, for work that needs phase (motor-phase correction, input shaping).

  fsx.py info INDEX                       what is in it
  fsx.py csv INDEX [-o DIR]               every stream as CSV (steps, samples, reads, head, clock, trapq, klipper steps)
  fsx.py capture-check INDEX CAPTURE_DIR  the step pulses against a logic analyzer capture of the same run
  fsx.py klipper-check INDEX              Klipper's step queues, mapped onto the shared clock, against the pulses
  fsx.py kat INDEX --profile PLANTED.json known-answer test: the profile's planted disturbances found again
  fsx.py selftest                         the reader and the analysis on made-up data

INDEX is the `<recording>-export.json` that `scribbler vib ID start FILE --export` writes beside its
recording. From Python:

    import fsx                                  # (this file)
    x = fsx.load("vib-123-export.json")
    x.steps(motor=0)        # [(t_ns, dir_high, up, held, mscnt, cur_a, cur_b, count, err_um)], every step pulse of X (CoreXY: A)
    x.samples(sensor=0)     # [(t_ns, raw_x, raw_y, raw_z, ideal_x, ideal_y, ideal_z, mms2_per_raw)]
    x.reads(sensor=0)       # [(t_ns, sample_t_ns, raw_x, raw_y, raw_z)]
    x.head()                # [(t_ns, x_mm, y_mm, dev_x_um, dev_y_um, z_mm, slow_pct)]
    x.true_ns(chip, cycles) # a chip's cycle counter (Klipper's clock for it) -> the shared clock
    x.trapq()               # Klipper's commanded moves, each with t_ns: its print time on the shared clock
    x.klipper_steps("stepper_x")   # Klipper's step queue, each step with its clock and t_ns

The clock: every t is ns on the printer's shared clock, the one the logic analyzer
(`scribbler capture`) uses. Klipper's print time is its main MCU's clock over that MCU's CLOCK_FREQ;
the main MCU's CLOCK records (its cycle counter against the shared clock) put it on the same clock.

The files (qemu/hw/arm/fieldshaper.c.inc writes them): a 32-byte header ("SCRIBBLER-FSX", three
NULs, u32 version 1, u32 record size 32, u32 JSON length, u32 0), a JSON text (spaces to a multiple
of 32), then records of 32 bytes, little-endian: i64 t, u8 kind, then by kind (see RECORDS below).

Plain Python reads and converts; `kat` uses numpy when it is there. Run it with `python3 -I`. It
reads files only: nothing reaches the network or the printer.
"""
import argparse
import cmath
import json
import math
import statistics
import os
import struct
import sys

REC = 32
MAGIC = b"SCRIBBLER-FSX"
# kind: (name, struct format after the 9 bytes of t and kind, field names)
RECORDS = {
    1: ("step", "<BHHhqhHf", ("motor", "flags", "mscnt", "cur_a", "count", "cur_b", "per_pulse", "err_um")),
    2: ("sample", "<Bhhhffff", ("sensor", "raw_x", "raw_y", "raw_z", "ideal_x", "ideal_y", "ideal_z", "lsb")),
    3: ("read", "<BHIqhhhH", ("sensor", "_a", "_b", "sample_t", "raw_x", "raw_y", "raw_z", "_c")),
    4: ("head", "<BHfffff", ("_a", "slow_pct", "x", "y", "dev_x_um", "dev_y_um", "z")),
    5: ("clock", "<BHIQq", ("chip", "_a", "hz", "cycles", "virt_ns")),
}
for _k, (_n, _f, _names) in RECORDS.items():
    assert 9 + struct.calcsize(_f) <= REC, _n


def read_fsx(path):
    """(header, {kind name: [tuple of (t, fields...)]}) of one chip's file; a cut-off last record is left out."""
    with open(path, "rb") as f:
        b = f.read()
    if len(b) < 32 or b[:13] != MAGIC:
        raise ValueError("%s: not a scribbler export file" % path)
    version, size, n = struct.unpack_from("<III", b, 16)
    if version != 1 or size != REC:
        raise ValueError("%s: format %d, records of %d bytes: this reader knows 1 and %d" % (path, version, size, REC))
    header = json.loads(b[32:32 + n].decode())
    out = {name: [] for name, _, _ in RECORDS.values()}
    unpackers = {k: struct.Struct(fmt) for k, (_, fmt, _) in RECORDS.items()}
    at = 32 + n
    while at + REC <= len(b):
        t, kind = struct.unpack_from("<qB", b, at)
        if kind in RECORDS:
            out[RECORDS[kind][0]].append((t,) + unpackers[kind].unpack_from(b, at + 9))
        at += REC
    return header, out


class Export:
    """An export: its index, each chip's header and records, Klipper's messages."""

    def __init__(self, index_path):
        self.path = index_path
        with open(index_path) as f:
            self.index = json.load(f)
        self.dir = os.path.dirname(os.path.abspath(index_path))
        self.chips = {}
        for c in self.index.get("chips", []):
            p = os.path.join(self.dir, c["file"])
            if os.path.exists(p):
                h, recs = read_fsx(p)
                self.chips[c["chip"]] = {"name": c.get("name"), "header": h, "recs": recs}
        self.klipper = []
        k = self.index.get("klipper")
        if k and os.path.exists(os.path.join(self.dir, k)):
            with open(os.path.join(self.dir, k)) as f:
                for line in f:
                    line = line.strip()
                    if line:
                        try:
                            self.klipper.append(json.loads(line))
                        except ValueError:
                            pass
        self._fits = {}
        self._offsets = {}

    # ---- the streams
    def steps(self, motor):
        out = []
        for c in self.chips.values():
            for r in c["recs"]["step"]:
                t, m, flags, mscnt, cur_a, count, cur_b, per, err = r
                if m == motor:
                    out.append((t, bool(flags & 1), bool(flags & 2), bool(flags & 4), mscnt, cur_a, cur_b, count, err))
        out.sort()
        return out

    def motor_info(self, motor):
        for c in self.chips.values():
            for m in c["header"].get("motors", []):
                if m["motor"] == motor:
                    return m
        return None

    def samples(self, sensor):
        out = []
        for c in self.chips.values():
            out += [(r[0],) + r[2:] for r in c["recs"]["sample"] if r[1] == sensor]
        out.sort()
        return out

    def reads(self, sensor):
        out = []
        for c in self.chips.values():
            out += [(r[0], r[4], r[5], r[6], r[7]) for r in c["recs"]["read"] if r[1] == sensor]
        out.sort()
        return out

    def head(self):
        out = []
        for c in self.chips.values():
            out += [(r[0], r[3], r[4], r[5], r[6], r[7], r[2]) for r in c["recs"]["head"]]
        out.sort()
        return out

    def sensors(self):
        s = set()
        for c in self.chips.values():
            for r in c["recs"]["sample"]:
                s.add(r[1])
        return sorted(s)

    # ---- clocks
    def clock_fit(self, chip):
        """the chip's CLOCK records as two sorted lists, shared ns and cycles, and its frequency: (ts, cs, hz)"""
        if chip in self._fits:
            return self._fits[chip]
        recs = sorted(self.chips[chip]["recs"]["clock"])
        if not recs:
            raise ValueError("chip %s: no CLOCK records" % chip)
        fit = ([r[0] for r in recs], [r[4] for r in recs], recs[0][3])
        self._fits[chip] = fit
        return fit

    def _between(self, xs, ys, x, hz_scale):
        """linear between the two records around x (beyond the ends: the last pair, or the nominal rate)"""
        import bisect
        if len(xs) < 2:
            return ys[0] + (x - xs[0]) * hz_scale
        i = min(max(bisect.bisect_right(xs, x) - 1, 0), len(xs) - 2)
        x0, x1, y0, y1 = xs[i], xs[i + 1], ys[i], ys[i + 1]
        return y0 + (x - x0) * (y1 - y0) / (x1 - x0) if x1 != x0 else y0

    def true_ns(self, chip, cycles):
        """a chip's cycle count -> shared ns, between its CLOCK records (every 100 ms: the emulator's clock against
        the shared one need not be one straight line over a long run)"""
        ts, cs, hz = self.clock_fit(chip)
        return self._between(cs, ts, cycles, 1e9 / hz)

    def cycles_at(self, chip, t_ns):
        ts, cs, hz = self.clock_fit(chip)
        return self._between(ts, cs, t_ns, hz / 1e9)

    def chip_named(self, name):
        for k, c in self.chips.items():
            if c["name"] == name:
                return k
        return None

    def main_chip(self):
        """the chip of Klipper's [mcu]: the one named "mcu", else the first"""
        k = self.chip_named("mcu")
        return k if k is not None else min(self.chips)

    def klipper_mcus(self):
        """{Klipper's MCU name: CLOCK_FREQ} from the capture's objects/query"""
        out = {}
        for m in self.klipper:
            st = (m.get("result") or {}).get("status") or {}
            for name, o in st.items():
                if name == "mcu" or name.startswith("mcu "):
                    f = ((o or {}).get("mcu_constants") or {}).get("CLOCK_FREQ")
                    if f:
                        out[name] = float(f)
        return out

    def klipper_offset(self, chip):
        """Klipper's 64-bit clock of a chip less the emulator's cycle counter: the same low 32 bits, so a multiple of
        2^32, the same over the run (each extends the chip's 32-bit counter from where it began). Found where Klipper's
        queued steps of a motor on the chip meet the pulses the emulator saw (the one multiple that lines them up
        within microseconds); without steps, the multiple that puts the first queued step nearest the export's start
        (right only within 2^31 cycles of it: 17.9 s at 120 MHz)."""
        if chip in self._offsets:
            return self._offsets[chip]
        import bisect
        t0 = self.index.get("t0_ns", 0)
        k0 = None
        raw, pulses = [], []
        for m in self.chips.get(chip, {}).get("header", {}).get("motors", []):
            name = {0: "stepper_x", 1: "stepper_y", 2: "stepper_z", 3: "extruder"}.get(m["motor"])
            clocks = [c for c, _, _ in self._klipper_raw_steps(name)]
            if clocks and len(clocks) > len(raw):
                raw, pulses = clocks, [st[0] for st in self.steps(m["motor"]) if not st[3]]
        if raw:
            k0 = round((raw[0] - self.cycles_at(chip, t0)) / 2.0 ** 32)
        best = (k0 or 0, -1)
        if raw and pulses:
            pick = raw[:: max(1, len(raw) // 2000)]
            for k in range(k0 - 64, k0 + 65):
                n = 0
                for c in pick:
                    t = self.true_ns(chip, c - k * 2 ** 32)
                    i = bisect.bisect_left(pulses, t)
                    if any(0 <= j < len(pulses) and abs(pulses[j] - t) < 5000 for j in (i - 1, i)):
                        n += 1
                if n > best[1]:
                    best = (k, n)
        self._offsets[chip] = best[0] * 2 ** 32
        return self._offsets[chip]

    def klipper_clock_to_true(self, chip, clock):
        """a Klipper 64-bit clock of a chip -> shared ns"""
        return self.true_ns(chip, clock - self.klipper_offset(chip))

    def print_time_to_true(self, print_time):
        chip = self.main_chip()
        freq = self.klipper_mcus().get("mcu") or self.clock_fit(chip)[2]
        return self.klipper_clock_to_true(chip, print_time * freq)

    # ---- Klipper's own view
    def _q(self, q):
        for m in self.klipper:
            if m.get("q") == q:
                yield m.get("params", {})

    def trapq(self):
        """Klipper's commanded moves: (t_ns, print_time, duration, start_v, accel, start_pos[3], axes_r[3])"""
        out = []
        for p in self._q("trapq toolhead"):
            for d in p.get("data", []):
                pt, dur, v0, acc, pos, axes = d[0], d[1], d[2], d[3], d[4], d[5]
                out.append((self.print_time_to_true(pt), pt, dur, v0, acc, pos, axes))
        out.sort(key=lambda m: m[1])
        dedup = []
        for m in out:
            if not dedup or m[1] > dedup[-1][1] + 1e-12:
                dedup.append(m)
        return dedup

    def commanded_at(self, moves, t_ns):
        """Klipper's commanded position (mm) at shared time t_ns, from its trapq (None: outside every move)"""
        import bisect
        times = [m[0] for m in moves]
        i = bisect.bisect_right(times, t_ns) - 1
        if i < 0:
            return None
        tm, pt, dur, v0, acc, pos, axes = moves[i]
        dt = min(max((t_ns - tm) / 1e9, 0.0), dur)
        s = (v0 + 0.5 * acc * dt) * dt
        return [pos[j] + axes[j] * s for j in range(3)]

    def klipper_steps(self, stepper):
        """Klipper's step queue of a stepper (motion_report/dump_stepper), each step: (t_ns, clock, klipper_time, position)
        - t_ns from the clock through the chip that steps it (exact), klipper_time Klipper's own print time for it"""
        motor = {"stepper_x": 0, "stepper_y": 1, "stepper_z": 2, "extruder": 3}.get(stepper)
        chip = None
        for k, c in self.chips.items():
            if any(m["motor"] == motor for m in c["header"].get("motors", [])):
                chip = k
        if chip is None:
            return []
        return [(self.klipper_clock_to_true(chip, c), c, pt, pos) for c, pt, pos in self._klipper_raw_steps(stepper)]

    def _klipper_raw_steps(self, stepper):
        """Klipper's step queue of a stepper as it sent it: [(clock, print time, position)], each step once"""
        out, last = [], None
        for j in self._q("stepper " + stepper):
            if not j.get("data"):
                continue
            first_clock, first_time = j["first_clock"], j["first_step_time"]
            cdiff = j["last_clock"] - first_clock
            inv = (j["last_step_time"] - first_time) / cdiff if cdiff else 0.0
            step_clock = first_clock - j["data"][0][0]
            pos = j["start_position"]
            dist = abs(j.get("step_distance") or 0)
            for interval, count, add in j["data"]:
                qs = dist if count >= 0 else -dist
                for _ in range(abs(count)):
                    step_clock += interval
                    interval += add
                    pos += qs
                    if last is not None and step_clock <= last:
                        continue
                    last = step_clock
                    out.append((step_clock, first_time + (step_clock - first_clock) * inv, pos))
        return out


def load(index_path):
    return Export(index_path)


# ---- info and CSV

def info(x):
    out = {"index": x.path, "printer": x.index.get("printer"), "chips": []}
    for k, c in sorted(x.chips.items()):
        r = c["recs"]
        ts = [v[0] for name in r for v in r[name]]
        out["chips"].append({"chip": k, "name": c["name"], "motors": [m["axis"] for m in c["header"].get("motors", [])],
                             "sensors": c["header"].get("sensors"), **{n: len(v) for n, v in r.items()},
                             "span_s": round((max(ts) - min(ts)) / 1e9, 3) if ts else 0})
    out["klipper_messages"] = len(x.klipper)
    out["klipper_mcus"] = x.klipper_mcus()
    return out


def write_csv(x, d):
    os.makedirs(d, exist_ok=True)
    made = []

    def put(name, head, rows):
        p = os.path.join(d, name)
        with open(p, "w") as f:
            f.write(head + "\n")
            for r in rows:
                f.write(",".join(fmt(v) for v in r) + "\n")
        made.append((p, len(rows)))

    for m in range(4):
        s = x.steps(m)
        if s:
            put("steps-%s.csv" % "xyze"[m], "t_ns,dir_high,up,held,mscnt,cur_a,cur_b,count,err_um",
                [(t, int(a), int(b), int(c), ms, ca, cb, n, e) for t, a, b, c, ms, ca, cb, n, e in s])
    for s in x.sensors():
        put("samples-%d.csv" % s, "t_ns,raw_x,raw_y,raw_z,ideal_x_mms2,ideal_y_mms2,ideal_z_mms2,mms2_per_raw", x.samples(s))
        put("reads-%d.csv" % s, "t_ns,sample_t_ns,raw_x,raw_y,raw_z", x.reads(s))
    h = x.head()
    if h:
        put("head.csv", "t_ns,x_mm,y_mm,dev_x_um,dev_y_um,z_mm,slow_pct", h)
    for k, c in sorted(x.chips.items()):
        put("clock-chip%d.csv" % k, "t_ns,chip,hz,cycles,virt_ns", [(r[0], r[1], r[3], r[4], r[5]) for r in c["recs"]["clock"]])
    if x.klipper:
        mv = x.trapq()
        if mv:
            put("trapq.csv", "t_ns,print_time,duration_s,start_v,accel,x,y,z,axis_x,axis_y,axis_z",
                [(m[0], m[1], m[2], m[3], m[4]) + tuple(m[5]) + tuple(m[6]) for m in mv])
        for st in ("stepper_x", "stepper_y", "stepper_z", "extruder"):
            ks = x.klipper_steps(st)
            if ks:
                put("klipper-steps-%s.csv" % st, "t_ns,clock,klipper_print_time,position_mm", ks)
    return made


def fmt(v):
    if isinstance(v, float):
        return "%.9g" % v
    return str(v)


# ---- the logic analyzer's capture of the same run

def varint(b, at):
    v = shift = 0
    while True:
        c = b[at]
        at += 1
        v |= (c & 0x7f) << shift
        if not c & 0x80:
            return v, at
        shift += 7


def capture_edges(path, pins):
    """{pin: [(t_ns, level)]} of the chip's own outputs among pins, from a capture's events/<chip>.evt"""
    out = {p: [] for p in pins}
    with open(path, "rb") as f:
        b = f.read()
    at = 0
    while at + 16 <= len(b):
        if b[at:at + 4] != b"SCK1":
            break
        n, base = struct.unpack_from("<Iq", b, at + 4)
        end, at, t = at + 16 + n, at + 16, base
        while at < end:
            d, at = varint(b, at)
            t += (d >> 1) ^ -(d & 1)
            tag = b[at]
            at += 1
            if tag in (1, 2, 7):
                pin, at = varint(b, at)
                level = b[at]
                at += 1
                if tag == 1 and pin in out:
                    out[pin].append((t, level))
            elif tag in (3, 4):
                if tag == 4:
                    _, at = varint(b, at)
                at += 1
                c, at = varint(b, at)
                at += c
            elif tag == 5:
                _, at = varint(b, at)
                _, at = varint(b, at)
            elif tag == 6:
                c, at = varint(b, at)
                at += c
            else:
                raise ValueError("%s: unknown record %d" % (path, tag))
        at = end
    return out


def capture_check(x, cap_dir):
    """each motor's step pulses in the export against its step pin's edges in the capture"""
    with open(os.path.join(cap_dir, "capture.json")) as f:
        cj = json.load(f)
    names = {c.get("index"): c.get("name") for c in cj.get("chips", [])}
    out = []
    for k, c in sorted(x.chips.items()):
        evt = os.path.join(cap_dir, "events", "%s.evt" % (names.get(k) or c["name"]))
        motors = c["header"].get("motors", [])
        if not motors or not os.path.exists(evt):
            continue
        edges = capture_edges(evt, [m["step_pin"] for m in motors])
        for m in motors:
            st = [s[0] for s in x.steps(m["motor"])]
            ed = edges[m["step_pin"]]
            ups = [t for t, lv in ed if lv == 1]
            both = [t for t, _ in ed]
            if not st or not ed:
                out.append({"chip": k, "motor": m["axis"], "steps": len(st), "edges": len(ed), "verdict": "nothing to compare"})
                continue
            lo, hi = max(st[0], ed[0][0]), min(st[-1], ed[-1][0])
            st_in = [t for t in st if lo <= t <= hi]
            # the pulses step on rising edges, or on both (the driver's dedge): whichever the counts say
            ref = ups if abs(len([t for t in ups if lo <= t <= hi]) - len(st_in)) <= abs(len([t for t in both if lo <= t <= hi]) - len(st_in)) else both
            ref_in = [t for t in ref if lo <= t <= hi]
            import bisect
            diffs = []
            for t in st_in:
                i = bisect.bisect_left(ref_in, t)
                best = min((abs(ref_in[j] - t) for j in (i - 1, i) if 0 <= j < len(ref_in)), default=None)
                if best is not None:
                    diffs.append(best)
            exact = sum(1 for d in diffs if d == 0)
            out.append({"chip": k, "motor": m["axis"], "overlap_s": round((hi - lo) / 1e9, 3), "steps": len(st_in),
                        "edges": len(ref_in), "edge_kind": "rising" if ref is ups else "both",
                        "same_time": exact, "max_diff_ns": max(diffs) if diffs else None,
                        "verdict": "agree" if diffs and exact == len(st_in) == len(ref_in) else "differ"})
    return out


def _step_pairs(x, stepper, motor):
    """Klipper's queued steps of a stepper and the pulses the emulator saw, paired one to one in order - the chip
    makes exactly the steps it is sent, so the n-th step queued is the n-th pulse. Each pair is checked by the motor's
    position (Klipper's, in steps, less the emulator's count: the same all along). -> [(t_queued, t_pulse)] or None
    (no step distance, or no queued step meets a pulse within 50 us to start from)"""
    import bisect
    dist = 0.0
    for j in x._q("stepper " + stepper):
        dist = abs(j.get("step_distance") or 0)
        if dist:
            break
    ks = x.klipper_steps(stepper)
    ps = [(s[0], s[7]) for s in x.steps(motor) if not s[3]]
    if not dist or not ks or not ps:
        return None
    pt = [p[0] for p in ps]
    want = [int(round(k[3] / dist)) for k in ks]
    i = j = off = None
    for a in range(min(len(ks), 2000)):
        b = bisect.bisect_left(pt, ks[a][0])
        near = [c for c in (b - 1, b) if 0 <= c < len(ps) and abs(pt[c] - ks[a][0]) < 50000]
        if near:
            i, j = a, near[0]
            off = ps[j][1] - want[i]
            break
    if i is None:
        return None

    def agree(a, b, n=8):
        return all(a + k < len(ks) and b + k < len(ps) and ps[b + k][1] - want[a + k] == off for k in range(n))
    out = []
    while i < len(ks) and j < len(ps):
        if ps[j][1] - want[i] != off:
            # a step on one side only (where a stream starts or ends): the nearest point both agree again
            again = next(((di, dj) for n in range(1, 41) for di in range(n + 1) for dj in (n - di,) if agree(i + di, j + dj)), None)
            if again is None:
                break
            i, j = i + again[0], j + again[1]
            continue
        out.append((ks[i][0], pt[j]))
        i += 1
        j += 1
    return out


def step_shifts(pairs, jump_ns=20000, run=16, least=4):
    """where a stepper's pulses fell behind (or ahead of) Klipper's queue and stayed so: [(t_queued, by_ns, late_after_ns)].
    Creality's MCU firmware (the K1 family, the KE) starts a move that reaches it after its first step was due at once,
    and every later step of that motor keeps the delay: its "Timer too close" is only a line in klippy.log.
    The lateness is cut where it jumps by more than jump_ns; stretches shorter than `least` steps (a pulse or two late,
    then back) are left out; a shift is where the level (median of up to `run` steps) changes between two stretches."""
    d = [p - q for q, p in pairs]
    if not d:
        return []
    cuts = [0] + [k for k in range(1, len(d)) if abs(d[k] - d[k - 1]) > jump_ns] + [len(d)]
    segs = [(cuts[i], cuts[i + 1]) for i in range(len(cuts) - 1) if cuts[i + 1] - cuts[i] >= least]

    def med(v):
        v = sorted(v)
        return v[len(v) // 2]
    out = []
    for (a0, a1), (b0, b1) in zip(segs, segs[1:]):
        before, after = med(d[max(a0, a1 - run):a1]), med(d[b0:min(b1, b0 + run)])
        if abs(after - before) > jump_ns:
            out.append((pairs[b0][0], after - before, after))
    return out


def klipper_check(x):
    """each stepper's steps as Klipper queued them (their clock, mapped onto the shared clock) against the pulses the
    emulator saw, paired in order: how late each pulse came after its queued time (the MCU's own timer and interrupt
    latency), and where a motor's steps fell behind the queue for good (step_shifts())"""
    import bisect
    out = []
    t0 = x.index.get("t0_ns", 0)
    for motor, st in enumerate(("stepper_x", "stepper_y", "stepper_z", "extruder")):
        ks = x.klipper_steps(st)
        pulses = [s[0] for s in x.steps(motor) if not s[3]]
        if not ks or not pulses:
            continue
        lo, hi = pulses[0], pulses[-1]
        pairs = _step_pairs(x, st, motor)
        if pairs is None:
            # (without a step distance: each queued step against the pulse nearest it)
            pairs = []
            for t, _, _, _ in ks:
                if not lo <= t <= hi:
                    continue
                i = bisect.bisect_left(pulses, t)
                near = min((pulses[j] for j in (i - 1, i) if 0 <= j < len(pulses)), key=lambda p: abs(p - t))
                if abs(near - t) < 200000:
                    pairs.append((t, near))
        if not pairs:
            out.append({"stepper": st, "queued": len(ks), "pulses": len(pulses), "matched": 0})
            continue
        late = sorted(p - q for q, p in pairs)
        n = len(late)
        r = {"stepper": st, "queued_in_span": sum(1 for k in ks if lo <= k[0] <= hi), "pulses": len(pulses),
             "matched": n, "late_us_median": round(late[n // 2] / 1e3, 3),
             "late_us_p1": round(late[n // 100] / 1e3, 3), "late_us_p99": round(late[n * 99 // 100] / 1e3, 3),
             "late_us_min": round(late[0] / 1e3, 3), "late_us_max": round(late[-1] / 1e3, 3)}
        shifts = step_shifts(pairs)
        if shifts:
            r["shifts"] = [{"at_s": round((q - t0) / 1e9, 6), "by_us": round(by / 1e3, 3), "late_us_after": round(after / 1e3, 3)}
                           for q, by, after in shifts]
            r["note"] = ("from at_s on, this motor's steps came late_us_after later than Klipper queued them: a move reached "
                         "the MCU after its first step was due (Klipper's step queue had run dry), and the MCU's firmware "
                         "started it then; every later step keeps the delay (Creality's firmware: \"Timer too close\" in "
                         "klippy.log, no shutdown)")
        out.append(r)
    return out


# ---- known answers: planted disturbances found again

def mode_h(hz, z, w_rad):
    """a mode's response to its input at w_rad (rad/s, either sign: a negative one turns backwards)"""
    w = 2 * math.pi * hz
    h = w * w / complex(w * w - w_rad * w_rad, 2 * z * w * abs(w_rad))
    return h if w_rad >= 0 else h.conjugate()


def motor_axes(corexy, motor, v):
    out = [0.0, 0.0, 0.0]
    if motor <= 1 and corexy:
        out[0] += v / 2
        out[1] += -v / 2 if motor else v / 2
    elif motor <= 2:
        out[motor] += v
    return out


def expected(profile, dist, corexy, w_rad, what):
    """the complex amplitude per printer axis (um for "head", mm/s^2 for "accel") of a unit term (1 um or 1 mm/s^2,
    phase 0) at angular rate w_rad, through the profile's "steps" modes (the head's own modes are left out)"""
    kind = dist.get("kind", "motor")
    force = kind in ("ripple", "extruder", "fan")
    if kind == "fan":
        pl = dist.get("plane") or [[1, 0, 0], [0, 0, 1]]
        d = [complex(pl[1][j], pl[0][j]) for j in range(3)]       # cos on plane[0] = sin a quarter turn on
    elif force and any(dist.get("dir") or [0, 0, 0]):
        d = [complex(v) for v in dist["dir"]] + [0j] * (3 - len(dist["dir"]))
    else:
        motor = 3 if kind == "extruder" else {"x": 0, "a": 0, "y": 1, "b": 1, "z": 2}.get(dist.get("motor", "x")[0], 3)
        d = [complex(v) for v in motor_axes(corexy, motor, 1.0)]
    out = [0j, 0j, 0j] if force or what == "accel" else list(d)
    for m in profile.get("modes", []):
        if m.get("base", "steps") != "steps":
            continue
        w = 2 * math.pi * m["hz"]
        drive = (m.get("drive") + [0, 0, 0])[:3]
        sense = (m.get("sense") + [0, 0, 0])[:3]
        h = mode_h(m["hz"], m.get("damping", 0.07), w_rad)
        inp = sum(drive[j] * d[j] for j in range(3))
        if force:
            inp = inp / (w * w) * 1000          # um
            resp = h * inp
        else:
            resp = (h - 1) * inp if what == "head" else h * inp
        if what == "accel":
            resp = -(w_rad ** 2) * resp / 1000  # mm/s^2
        for j in range(3):
            out[j] += sense[j] * resp
    return out


def term_size(profile, dist, v, elec_mm, last_way=1):
    """a motor term's size (its own unit) and what it adds to its phase (rad) at its motor's signed speed v (mm/s, +:
    the count going up), as the emulator has it (fieldshaper_model.c.inc fs_term_size()): "source", "moving",
    "speeds" and the profile's "motors" block.  elec_mm: the motor's electrical period (four full steps)"""
    kind = dist.get("kind", "motor")
    amp = dist.get("um") if kind in ("motor", "belt") else dist.get("mms2")
    amp = amp or 0.0
    src, moving, table = dist.get("source", "drive"), dist.get("moving"), dist.get("speeds")
    if kind not in ("motor", "ripple") or (src == "drive" and not moving and not table):
        return amp, 0.0
    way = 1 if v > 0 else -1 if v < 0 else (last_way or 1)
    if moving and (moving == "+") != (way > 0):
        return 0.0, 0.0
    h = dist.get("harmonic", 1)
    ph = math.radians(dist.get("phase_deg", 0))
    if table:
        a = abs(v)
        if a <= table[0][0] or len(table) == 1:
            sz, p = table[0][1], math.radians(table[0][2])
        elif a >= table[-1][0]:
            sz, p = table[-1][1], math.radians(table[-1][2])
        else:
            for lo, hi in zip(table, table[1:]):
                if a <= hi[0]:
                    f = (a - lo[0]) / (hi[0] - lo[0])
                    dp = math.remainder(math.radians(hi[2] - lo[2]), 2 * math.pi)
                    sz, p = lo[1] + f * (hi[1] - lo[1]), math.radians(lo[2]) + f * dp
                    break
        return sz, p - ph
    motor = {"x": 0, "a": 0, "y": 1, "b": 1, "z": 2}.get(dist.get("motor", "x")[0], 3)
    mm = {}
    for name, val in (profile.get("motors") or {}).items():
        if {"x": 0, "a": 0, "y": 1, "b": 1, "z": 2}.get(name.lower()[:1], 3) == motor:
            mm = val
    per = dist.get("per", "electrical")
    period = elec_mm if per == "electrical" else dist.get("period_mm", 40.0 if per == "rev" else 2.0)
    vc = mm.get("corner_mms", 0)
    cur = 1 / math.sqrt(1 + (v / vc) ** 2) if vc > 0 else 1.0
    if src == "rotor":
        delta = way * math.asin(min(0.9, math.sin(math.radians(mm.get("friction_deg", 0) + mm.get("drag_deg", 0) * abs(v) / 100)) / cur))
        return amp / (cur * math.cos(delta)), -h * delta * elec_mm / period
    if src == "emf":
        return amp * abs(v) / 100, -h * 2 * math.pi * v / period * mm.get("lag_us", 0) * 1e-6 + (math.pi if way < 0 else 0)
    return amp, 0.0


def motor_speed_fn(x, motor):
    """the motor's mean speed over a span (mm/s, + its count going up) and its electrical period (mm), from its steps"""
    import bisect
    st = x.steps(motor)
    times = [s[0] for s in st]
    spm = (x.motor_info(motor) or {}).get("steps_per_mm", 1.0)
    per = None
    for c in x.chips.values():
        for r in c["recs"]["step"]:
            if r[1] == motor and r[7]:
                per = r[7]
                break
    elec = 1024.0 / ((per or 16) * spm)

    def f(t0, t1):
        i, j = bisect.bisect_right(times, t0) - 1, bisect.bisect_right(times, t1) - 1
        if i < 0 or j < 0 or t1 <= t0:
            return None
        return (st[j][7] - st[i][7]) / spm / ((t1 - t0) / 1e9)
    return f, elec


def term_angle_fn(x, dist, corexy):
    """the term's angle at a time, as the emulator has it (fieldshaper_model.c.inc fs_angle()): a function of t_ns"""
    import bisect
    kind = dist.get("kind", "motor")
    k = dist.get("harmonic", 1)
    ph = math.radians(dist.get("phase_deg", 0))
    if kind == "fan":
        hz = dist.get("hz", 80.0)
        return lambda t: k * 2 * math.pi * hz * t / 1e9 + ph
    motor = 3 if kind == "extruder" else {"x": 0, "a": 0, "y": 1, "b": 1, "z": 2}.get(dist.get("motor", "x")[0], 3)
    st = x.steps(motor)
    times = [s[0] for s in st]
    per = "mm" if kind == "belt" else dist.get("per", "electrical")
    info_m = x.motor_info(motor) or {}
    spm = info_m.get("steps_per_mm", 1.0)
    period = dist.get("period_mm", 40.0 if per == "rev" else 2.0)

    def f(t):
        i = bisect.bisect_right(times, t) - 1
        if i < 0:
            return None
        if per == "electrical":
            return k * 2 * math.pi * st[i][4] / 1024.0 + ph
        return k * 2 * math.pi * (st[i][7] / spm) / period + ph
    return f


def kat(x, profile, window_s=0.25, min_cycles=4):
    """each planted term: lock-ins in windows of steady rate, each divided by what the model must give there;
    -> per term the recovered amplitude and phase (median over the windows, weighted by their size) and the errors"""
    corexy = bool(x.index.get("corexy")) or any(c["header"].get("corexy") for c in x.chips.values())
    head = x.head()
    out = []
    for n, dist in enumerate(profile.get("disturbances", [])):
        kind = dist.get("kind", "motor")
        planted = dist.get("um") if kind in ("motor", "belt") else dist.get("mms2")
        ang = term_angle_fn(x, dist, corexy)
        res = {"term": n, "kind": kind, "planted": planted, "planted_phase_deg": dist.get("phase_deg", 0)}
        speedy = kind in ("motor", "ripple") and (dist.get("source", "drive") != "drive" or dist.get("moving") or dist.get("speeds"))
        if speedy:
            speed, elec = motor_speed_fn(x, {"x": 0, "a": 0, "y": 1, "b": 1, "z": 2}.get(dist.get("motor", "x")[0], 3))
            res["changes_with_speed"] = True
        for src in ("head", "sensor"):
            if src == "head":
                pts = [(h[0], h[3], h[4]) for h in head]
            else:
                ss = x.sensors()
                if not ss:
                    continue
                s = x.samples(ss[0])
                pts = [(r[0], r[4], r[5]) for r in s]             # noise-free (the noisy one: raw * lsb)
                pts_noisy = [(r[0], r[1] * r[7], r[2] * r[7]) for r in s]
            if len(pts) < 50:
                continue
            for label, data in ((src, pts),) + (((src + "_noisy", pts_noisy),) if src == "sensor" else ()):
                found = []
                i = 0
                while i < len(data):
                    j = i
                    while j < len(data) and data[j][0] - data[i][0] < window_s * 1e9:
                        j += 1
                    w = data[i:j]
                    i = j
                    a = [ang(p[0]) for p in w]
                    if len(w) < 20 or any(v is None for v in a):
                        continue
                    span = (w[-1][0] - w[0][0]) / 1e9
                    # unwrap the angle: its rate (MSCNT wraps at 1024)
                    ua = [a[0]]
                    for v in a[1:]:
                        dv = v - ua[-1]
                        dv -= 2 * math.pi * round(dv / (2 * math.pi)) if kind != "fan" else 0
                        ua.append(ua[-1] + dv)
                    rate = (ua[-1] - ua[0]) / span if span > 0 else 0
                    if abs(ua[-1] - ua[0]) < min_cycles * 2 * math.pi:
                        continue
                    # steady: the angle within 0.5 rad of a straight line over the window, and the rate of each half
                    # within 2 % of the other's (a window that takes in a move's start or end, where the head rings
                    # far more than any planted term, would otherwise outweigh the rest)
                    t0 = w[0][0]
                    if max(abs(ua[q] - (ua[0] + rate * (w[q][0] - t0) / 1e9)) for q in range(len(w))) > 0.5 * max(1, abs(rate) * span / 50):
                        continue
                    h = len(w) // 2
                    halves = [(ua[h] - ua[0]) / max(w[h][0] - w[0][0], 1), (ua[-1] - ua[h]) / max(w[-1][0] - w[h][0], 1)]
                    if abs(halves[0] - halves[1]) > 0.02 * max(abs(halves[0]), abs(halves[1])):
                        continue
                    # settled: the same rate for the 0.15 s before the window too (several decay times of a mode with
                    # damping 0.05 or more: the ringing of the move's start is gone), and for 30 ms after it (a window
                    # that ends as the move slows down: that jolt alone outweighs the term)
                    def rate_over(a_ns, b_ns):
                        vs = [ang(a_ns + (b_ns - a_ns) * k // 100) for k in range(101)]
                        if any(v is None for v in vs):
                            return None
                        u = vs[0]
                        for k in range(1, 101):
                            dv = vs[k] - vs[k - 1]
                            dv -= 2 * math.pi * round(dv / (2 * math.pi)) if kind != "fan" else 0
                            u += dv
                        return (u - vs[0]) / ((b_ns - a_ns) / 1e9)
                    around = [rate_over(t0 - 150_000_000, t0), rate_over(w[-1][0], w[-1][0] + 30_000_000)]
                    if any(r is None or abs(r - rate) > 0.02 * abs(rate) for r in around):
                        continue
                    e = expected(profile, dist, corexy, rate, "head" if src == "head" else "accel")
                    # project on the motor's (CoreXY: A = x + y, B = x - y) or the force's direction
                    if kind in ("motor", "belt", "ripple") and corexy:
                        sgn = -1 if dist.get("motor", "x")[0] in "yb" else 1
                        proj = lambda p: p[1] + sgn * p[2]
                        ex = e[0] + sgn * e[1]
                    else:
                        axis = 0 if abs(e[0]) >= abs(e[1]) else 1
                        proj = lambda p, axis=axis: p[1 + axis]
                        ex = e[axis]
                    ex *= planted if planted else 1.0
                    if speedy:
                        # the term's size and phase at this window's speed and direction, against its planted ones
                        v = speed(w[0][0], w[-1][0])
                        if v is None:
                            continue
                        sz, dp = term_size(profile, dist, v, elec)
                        ex *= (sz / planted if planted else 0.0) * cmath.exp(1j * dp)
                    if abs(ex) < 1e-12:
                        continue
                    sc = sum(proj(p) * math.cos(v) for p, v in zip(w, a))
                    ssn = sum(proj(p) * math.sin(v) for p, v in zip(w, a))
                    c = 2.0 / len(w) * complex(ssn, sc)             # A e^{i psi}
                    rms = math.sqrt(sum(proj(p) ** 2 for p in w) / len(w))
                    found.append((c, ex, len(w), rate, rms))
                # windows that disagree with the rest: each window's finding over the model's, against their median;
                # one far off is left out (e.g. the sensor's jolt when its emulator gave up waiting for the motors'
                # steps on a busy host and applied them at once - the emulator's log counts these)
                dropped = 0
                # ... and a window that moves far more than the others at its speed (the jolt's ringing, after it)
                calm = []
                for f in found:
                    peers = [g[4] for g in found if abs(abs(g[3]) - abs(f[3])) <= 0.1 * abs(f[3])]
                    if len(peers) < 3 or f[4] <= 4 * statistics.median(peers):
                        calm.append(f)
                dropped += len(found) - len(calm)
                found = calm
                if len(found) >= 5:
                    rs = [f[0] / f[1] for f in found]
                    med = complex(statistics.median(r.real for r in rs), statistics.median(r.imag for r in rs))
                    mad = statistics.median(abs(r - med) for r in rs)
                    keep = [f for f, r in zip(found, rs) if abs(r - med) <= max(5 * mad, 0.5)]
                    dropped += len(found) - len(keep)
                    found = keep
                if not found:
                    res[label] = None
                    continue
                # least squares over the windows: found = r * expected, each window by its size - so a window where the
                # model's response is small (far above a mode: the head barely moves) counts as little as it tells
                num = sum(f[0] * f[1].conjugate() * f[2] for f in found)
                den = sum(abs(f[1]) ** 2 * f[2] for f in found)
                mean = num / den
                amp, phd = abs(mean), math.degrees(cmath.phase(mean))
                res[label] = {"windows": len(found), "left_out": dropped, "amplitude": round(amp, 4), "phase_deg": round(phd + dist.get("phase_deg", 0), 2),
                              "amplitude_error_pct": round(100 * (amp - 1), 2), "phase_error_deg": round(phd, 2),
                              "rates_hz": [round(min(abs(f[3]) for f in found) / 2 / math.pi, 1), round(max(abs(f[3]) for f in found) / 2 / math.pi, 1)]}
                if planted is not None:
                    res[label]["amplitude"] = round(amp * planted, 4)
        out.append(res)
    return out


def kat_verdict(results, amp_tol_pct=5.0, phase_tol_deg=5.0, noisy_amp_tol_pct=15.0, noisy_phase_tol_deg=15.0):
    ok = True
    for r in results:
        for label in ("head", "sensor", "sensor_noisy"):
            v = r.get(label)
            if not v:
                continue
            at, pt = (noisy_amp_tol_pct, noisy_phase_tol_deg) if label == "sensor_noisy" else (amp_tol_pct, phase_tol_deg)
            v["pass"] = abs(v["amplitude_error_pct"]) <= at and abs(v["phase_error_deg"]) <= pt
            ok &= v["pass"]
    return ok


# ---- self-test: a made-up export written as the emulator writes it, read back

def selftest():
    import tempfile
    d = tempfile.mkdtemp(prefix="fsx-selftest-")
    hdr = json.dumps({"chip": 0, "motors": [{"motor": 0, "axis": "x", "steps_per_mm": 80, "step_pin": 34}]}).encode()
    while (32 + len(hdr)) % 32:
        hdr += b" "
    body = MAGIC + b"\0\0\0" + struct.pack("<IIII", 1, 32, len(hdr), 0) + hdr

    def rec(t, kind, fmt, *v):
        r = struct.pack("<qB", t, kind) + struct.pack(fmt, *v)
        return r + b"\0" * (32 - len(r))
    # 2 s at 50 mm/s along X: steps, MSCNT down 16 a step; the head: a planted 4 um at the electrical period through
    # one 52 Hz mode (its response), sampled every 100 us; CLOCK every 100 ms at 120 MHz
    spm, v, hz, z, amp, phd = 80.0, 50.0, 52.0, 0.07, 4.0, 30.0
    W = -2 * math.pi * v * spm * 16 / 1024
    h = mode_h(hz, z, W)
    recs = []
    n = int(2 * v * spm)
    for k in range(1, n + 1):
        t = int(k / (v * spm) * 1e9)
        recs.append(rec(t, 1, "<BHHhqhHf", 0, 3, (-16 * k) % 1024, 0, k, 0, 16, 0.0))
    for k in range(20000):
        t = k * 100000
        cnt = int(t / 1e9 * v * spm)
        a = 2 * math.pi * ((-16 * cnt) % 1024) / 1024 + math.radians(phd)
        dev = (amp * h * cmath.exp(1j * a)).imag          # the held reference: the hold cancels
        recs.append(rec(t, 4, "<BHfffff", 0, 100, cnt / spm, 0.0, dev, 0.0, 0.0))
    for k in range(21):
        recs.append(rec(k * 100000000, 5, "<BHIQq", 0, 0, 120000000, 5000 + k * 12000000, k * 100000000))
    recs.sort()
    with open(os.path.join(d, "t-export-chip0.fsx"), "wb") as f:
        f.write(body + b"".join(recs) + b"\x01\x02")
    # Klipper's step queue of the same steps, its clock 3 * 2^32 ahead of the emulator's counter
    with open(os.path.join(d, "t-export-klipper.jsonl"), "w") as f:
        q = {"q": "stepper stepper_x", "params": {"data": [[30000, n, 0]], "first_clock": 35000 + 3 * 2 ** 32, "first_step_time": 1.0,
                                                    "last_clock": 35000 + 3 * 2 ** 32 + 30000 * (n - 1), "last_step_time": 2.0,
                                                    "start_position": 0.0, "step_distance": 1 / 80}}
        f.write(json.dumps(q) + "\n")
    with open(os.path.join(d, "t-export.json"), "w") as f:
        json.dump({"chips": [{"chip": 0, "name": "mcu", "file": "t-export-chip0.fsx"}], "corexy": False, "t0_ns": 0,
                   "klipper": "t-export-klipper.jsonl"}, f)
    x = load(os.path.join(d, "t-export.json"))
    checks = []
    checks.append(("records read back", len(x.steps(0)) == n and len(x.head()) == 20000))
    checks.append(("the clock: cycles to the shared clock", abs(x.true_ns(0, 5000 + 120000000) - 1e9) < 1))
    checks.append(("Klipper's clock found 3 * 2^32 ahead by its queued steps", x.klipper_offset(0) == 3 * 2 ** 32))
    kc = klipper_check(x)
    checks.append(("Klipper's queued steps meet the pulses: %s" % json.dumps(kc), kc and kc[0]["matched"] == n and abs(kc[0]["late_us_median"]) < 0.01
                   and not kc[0].get("shifts")))
    # the same, but from step n/2 + 1 on every pulse 12.257 ms late (a move that came after its time, started then, as
    # Creality's MCU firmware does) and a lone pulse 40 us late before it: one shift found, where it is, of that size
    late = [rec(int(k / (v * spm) * 1e9) + (12257000 if k > n // 2 else 40000 if k == n // 4 else 0), 1, "<BHHhqhHf", 0, 3,
                (-16 * k) % 1024, 0, k, 0, 16, 0.0) for k in range(1, n + 1)]
    late += [r for r in recs if r[8] != 1]
    with open(os.path.join(d, "late-export-chip0.fsx"), "wb") as f:
        f.write(body + b"".join(sorted(late)))
    with open(os.path.join(d, "late-export.json"), "w") as f:
        json.dump({"chips": [{"chip": 0, "name": "mcu", "file": "late-export-chip0.fsx"}], "corexy": False, "t0_ns": 0,
                   "klipper": "t-export-klipper.jsonl"}, f)
    kl = klipper_check(load(os.path.join(d, "late-export.json")))
    sh = kl[0].get("shifts", []) if kl else []
    checks.append(("a motor that fell 12.257 ms behind its queue at step %d: %s" % (n // 2 + 1, json.dumps(sh)),
                   kl and kl[0]["matched"] == n and len(sh) == 1 and abs(sh[0]["by_us"] - 12257) < 0.01
                   and abs(sh[0]["at_s"] - (n // 2 + 1) / (v * spm)) < 1e-6))
    prof = {"modes": [{"hz": hz, "damping": z, "drive": [1, 0, 0], "sense": [1, 0, 0]}],
            "disturbances": [{"kind": "motor", "motor": "x", "harmonic": 1, "um": amp, "phase_deg": phd}]}
    # (the head's deviation is H times the term for a single mode: expected() says (H - 1) + 1)
    r = kat(x, prof)
    ok = kat_verdict(r, 1.0, 1.0)
    checks.append(("known answer: %s" % json.dumps(r[0].get("head")), ok))
    out = write_csv(x, os.path.join(d, "csv"))
    checks.append(("CSV written: %d files" % len(out), len(out) >= 3))
    for what, good in checks:
        print("%s %s" % ("ok    " if good else "FAILED", what))
    failed = sum(1 for _, g in checks if not g)
    print("%d checks, %d failed" % (len(checks), failed))
    return 1 if failed else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("info")
    p.add_argument("index")
    p = sub.add_parser("csv")
    p.add_argument("index")
    p.add_argument("-o", "--out")
    p = sub.add_parser("capture-check")
    p.add_argument("index")
    p.add_argument("capture")
    p = sub.add_parser("klipper-check")
    p.add_argument("index")
    p = sub.add_parser("kat")
    p.add_argument("index")
    p.add_argument("--profile", required=True)
    p.add_argument("--window", type=float, default=0.25)
    sub.add_parser("selftest")
    a = ap.parse_args()
    if a.cmd == "selftest":
        return selftest()
    x = load(a.index)
    if a.cmd == "info":
        print(json.dumps(info(x), indent=1))
    elif a.cmd == "csv":
        d = a.out or os.path.splitext(a.index)[0] + "-csv"
        for p, n in write_csv(x, d):
            print("%s: %d lines" % (p, n))
    elif a.cmd == "capture-check":
        r = capture_check(x, a.capture)
        print(json.dumps(r, indent=1))
        return 0 if r and all(v["verdict"] == "agree" for v in r if v.get("steps")) else 1
    elif a.cmd == "klipper-check":
        r = klipper_check(x)
        print(json.dumps(r, indent=1))
        return 0 if r and all(v.get("matched") and not v.get("shifts") for v in r) else 1
    elif a.cmd == "kat":
        with open(a.profile) as f:
            prof = json.load(f)
        prof = prof.get("resonance", prof)
        r = kat(x, prof, a.window)
        ok = kat_verdict(r)
        print(json.dumps({"terms": r, "pass": ok}, indent=1))
        return 0 if ok else 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
