#!/usr/bin/env python3
"""Fit a "resonance" profile for scribbler's emulated accelerometers from Klipper's raw recordings.

  resonance-fit.py fit --run FILE AXIS X Y [--run ...] [options] [-o profile.json]
  resonance-fit.py synth PROFILE.json --axis x [--at X Y] [options] -o FILE.csv
  resonance-fit.py selftest

fit: each --run is one of Klipper's raw accelerometer files (TEST_RESONANCES AXIS=X OUTPUT=raw_data,
or ACCELEROMETER_MEASURE during such a test: "#time,accel_x,accel_y,accel_z", mm/s^2, the printer's
axes after axes_map), the axis that test shook (x or y) and where the head stood (mm). The test's
figures are Klipper's [resonance_tester] defaults unless given (--freq-start 5 --freq-end 133
--accel-per-hz 75 --hz-per-sec 1). What the head was told to do is made again here, move by move as
Klipper's VibrationPulseTest makes it (classic Klipper and Creality's forks; mainline's slow sweep
on top of it lies below 2 Hz and is left out), and the response is the ratio of the two power
spectra (Welch): |H(f)|^2 = PSD(measured) / PSD(commanded), for each of the sensor's axes - no
clock needs to line up. That magnitude is fitted (least squares on its logarithm, Levenberg-
Marquardt) with the emulator's own model (qemu/hw/arm/printer_boards.c, ResProfile):

  --form steps   every mode on the belts: H_ij = sum_k sense_kj * w_k^2 / (w_k^2 - W^2 + 2i z_k w_k W)
  --form head    the first mode on the belts with sense 1 on the tested axis, the others ringing on
                 the head: H_ij = A_j + sum_k sense_kj * W^2 / (w_k^2 - W^2 + 2i z_k w_k W) * A_i

(the measured mean over each sample interval included). With runs at several places the modes are
matched by frequency and a grid of multipliers (frequency, damping, gain) is made over the places.
Out: {"resonance": {profile}, "fit": {per run: modes, residual}} - give it to `scribbler set ID
resonance=FILE`. Signs of cross-axis gains are not in a magnitude: the fit takes the better of
both. Phase is not used.

synth: the model run in time over such a test (an exact discretisation, as the emulator's), with an
accelerometer's noise (--noise adxl345|lis2dw|lsm6dso|none, --seed), written as Klipper writes it:
the recordings the self-test fits.

Run with `python3 -I` on recordings from elsewhere. numpy is used when it is there, else plain
Python (slower). Nothing here reaches the network or runs anything else.
"""
import argparse
import cmath
import itertools
import json
import math
import os
import random
import sys

try:
    import numpy as np
except ImportError:          # plain Python
    np = None
if os.environ.get("RESONANCE_FIT_PLAIN"):      # (to test the plain Python path where numpy is there)
    np = None

G = 9806.65

# ---- the commanded motion of Klipper's resonance test ----


def klipper_test_moves(f_start, f_end, accel_per_hz, hz_per_sec):
    """Klipper's VibrationPulseTest.run_test as its planner makes it: for each half period a move out
    (the side swapped each time) and one back to the middle, at accel_per_hz * freq, max_v = accel *
    t_seg. The head stops where it turns; through the middle it goes on into the next move out
    (the same direction), at the lower of the two moves' max_v. -> [(duration, acceleration)] of
    constant acceleration."""
    moves = []                          # (signed distance, max_v, accel)
    freq, sign = f_start, 1.0
    while freq <= f_end + 1e-6:
        t_seg = 0.25 / freq
        a = accel_per_hz * freq
        L = 0.5 * a * t_seg ** 2
        moves += [(sign * L, a * t_seg, a), (-sign * L, a * t_seg, a)]
        sign = -sign
        freq += 2 * t_seg * hz_per_sec
    # the speed at each junction: 0 where the direction turns, else the lower max_v (each move can stop within itself)
    n = len(moves)
    junction = [0.0] * (n + 1)
    for i in range(1, n):
        if (moves[i - 1][0] > 0) == (moves[i][0] > 0):
            junction[i] = min(moves[i - 1][1], moves[i][1], math.sqrt(2 * moves[i][2] * abs(moves[i][0])))
    for i in range(1, n):               # (reachable from the start of the move before)
        d, vmax, acc = moves[i - 1]
        junction[i] = min(junction[i], math.sqrt(junction[i - 1] ** 2 + 2 * acc * abs(d)))
    out = []
    for i, (d, vmax, acc) in enumerate(moves):
        v0, v1, dist = junction[i], junction[i + 1], abs(d)
        sgn = 1.0 if d > 0 else -1.0
        vp = min(vmax, math.sqrt((2 * acc * dist + v0 * v0 + v1 * v1) / 2))
        ta, td = (vp - v0) / acc, (vp - v1) / acc
        cruise = dist - (vp * vp - v0 * v0) / (2 * acc) - (vp * vp - v1 * v1) / (2 * acc)
        if ta > 1e-12:
            out.append((ta, sgn * acc))
        if cruise > 1e-12:
            out.append((cruise / vp, 0.0))
        if td > 1e-12:
            out.append((td, -sgn * acc))
    return out


def motion_at(moves, times, lead):
    """The commanded position (mm) and speed (mm/s) at the given times (ascending), exact: at rest until `lead`,
    then the moves one after the other, at rest after them."""
    pos, vel = [], []
    k, n = 0, len(moves)
    t0, x, v = lead, 0.0, 0.0           # where segment k starts, and the state there
    for t in times:
        while k < n and t >= t0 + moves[k][0]:
            d, a = moves[k]
            x += v * d + 0.5 * a * d * d
            v += a * d
            t0 += d
            k += 1
        if t < lead:
            pos.append(0.0)
            vel.append(0.0)
            continue
        tau = t - t0
        a = moves[k][1] if k < n else 0.0
        if k >= n:
            tau = 0.0
        pos.append(x + v * tau + 0.5 * a * tau * tau)
        vel.append(v + a * tau)
    return pos, vel


def test_timeline(moves, fs, lead=0.5, tail=0.5):
    """How many measurements a test takes at fs a second, with quiet before and after."""
    return int((lead + sum(d for d, _ in moves) + tail) * fs)


def commanded_accel(moves, fs, lead=0.5, tail=0.5):
    """The mean commanded acceleration over each measurement's interval (as the sensor's mean), mm/s^2."""
    n = test_timeline(moves, fs, lead, tail)
    _, v = motion_at(moves, [k / fs for k in range(n + 1)], lead)
    return [(v[k + 1] - v[k]) * fs for k in range(n)]


def commanded_positions(moves, fs, sub, lead=0.5, tail=0.5):
    """The commanded position at fs*sub points a second (the model's input, linear between them)."""
    n = test_timeline(moves, fs, lead, tail) * sub
    return motion_at(moves, [j / (fs * sub) for j in range(n + 1)], lead)[0]

# ---- the model (printer_boards.c's ResProfile, the same maths) ----


def osc(w, z, h, in0, in1, x, v):
    g = (in1 - in0) / h
    e = x - (in0 - 2 * z * g / w)
    ed = v - g
    a = z * w
    wd = w * math.sqrt(1 - z * z)
    k = math.exp(-a * h)
    c = math.cos(wd * h)
    s = math.sin(wd * h) / wd
    return (in1 - 2 * z * g / w + k * ((c + a * s) * e + s * ed),
            g + k * (-w * w * s * e + (c - a * s) * ed))


def coef(m, at):
    hz, z, gain = m["hz"], m.get("damping", 0.07), 1.0
    g = m.get("grid")
    if g:
        def place(pts, p):
            if not pts or len(pts) == 1 or p <= pts[0]:
                return 0, 0.0
            if p >= pts[-1]:
                return len(pts) - 1, 0.0
            i = 0
            while i < len(pts) - 2 and p >= pts[i + 1]:
                i += 1
            return i, (p - pts[i]) / (pts[i + 1] - pts[i])
        xs, ys = g.get("x", []), g.get("y", [])
        ix, fx = place(xs, at[0])
        iy, fy = place(ys, at[1])
        nx, ny = max(len(xs), 1), max(len(ys), 1)

        def val(key):
            t = g.get(key)
            if t is None:
                return 1.0
            if xs and ys:
                tab = t
            elif xs:
                tab = [t]
            else:
                tab = [[v] for v in t]
            ix1, iy1 = min(ix + 1, nx - 1), min(iy + 1, ny - 1)
            return ((1 - fy) * ((1 - fx) * tab[iy][ix] + fx * tab[iy][ix1]) +
                    fy * ((1 - fx) * tab[iy1][ix] + fx * tab[iy1][ix1]))
        hz *= val("hz")
        z *= val("damping")
        gain = val("gain")
    return 2 * math.pi * max(hz, 0.1), max(0.0, min(0.95, z)), gain


def osc_coefs(w, z, h):
    """res_osc()'s arithmetic for a fixed step h: x1 = in1 - q (in1 - in0) + K1 e + K2 ed, v1 = g + K3 e + K4 ed."""
    a = z * w
    wd = w * math.sqrt(1 - z * z)
    k = math.exp(-a * h)
    c = math.cos(wd * h)
    s = math.sin(wd * h) / wd
    return k * (c + a * s), k * s, -k * w * w * s, k * (c - a * s), 2 * z / w / h


def simulate(profile, axis, pos, fs, sub, at):
    """The model over the commanded positions along `axis` (0 or 1): the mean acceleration at the sensor over each
    sample interval, [(ax, ay, az)]. The input linear between the fine points, as the emulator's between readings."""
    modes = profile["modes"]
    h = 1.0 / (fs * sub)
    M = []
    for m in modes:
        w, z, gain = coef(m, at)
        drive = (list(m["drive"]) + [0, 0, 0])[:3]
        sense = (list(m["sense"]) + [0, 0, 0])[:3]
        M.append((m.get("base", "steps") == "head", w, gain, drive, [x * gain for x in sense], osc_coefs(w, z, h), z))
    steps = [i for i, m in enumerate(M) if not m[0]]
    heads = [i for i, m in enumerate(M) if m[0]]
    n = len(M)
    x = [0.0] * n
    v = [0.0] * n
    for k in steps:
        x[k] = M[k][3][axis] * pos[0]
    v0 = v[:]
    A_prev = [0.0, 0.0, 0.0]
    out = []
    p0 = pos[0]
    for idx in range(1, len(pos)):
        p1 = pos[idx]
        A = [0.0, 0.0, 0.0]
        for k in steps:
            _, w, gain, drive, sg, (K1, K2, K3, K4, q), z = M[k]
            in0, in1 = drive[axis] * p0, drive[axis] * p1
            g = (in1 - in0) / h
            e = x[k] - (in0 - q * (in1 - in0))
            ed = v[k] - g
            x[k] = in1 - q * (in1 - in0) + K1 * e + K2 * ed
            v[k] = g + K3 * e + K4 * ed
            acc = w * w * (in1 - x[k]) - 2 * z * w * v[k]
            A[0] += sg[0] * acc
            A[1] += sg[1] * acc
            A[2] += sg[2] * acc
        for k in heads:
            _, w, gain, drive, sg, (K1, K2, K3, K4, q), z = M[k]
            w2 = w * w
            in0 = -(drive[0] * A_prev[0] + drive[1] * A_prev[1] + drive[2] * A_prev[2]) / w2
            in1 = -(drive[0] * A[0] + drive[1] * A[1] + drive[2] * A[2]) / w2
            g = (in1 - in0) / h
            e = x[k] - (in0 - q * (in1 - in0))
            ed = v[k] - g
            x[k] = in1 - q * (in1 - in0) + K1 * e + K2 * ed
            v[k] = g + K3 * e + K4 * ed
        A_prev = A
        p0 = p1
        if idx % sub == 0:
            mm = [0.0, 0.0, 0.0]
            for k in range(n):
                a = (v[k] - v0[k]) * fs
                sg = M[k][4]
                mm[0] += sg[0] * a
                mm[1] += sg[1] * a
                mm[2] += sg[2] * a
            out.append(mm)
            v0 = v[:]
    return out


def response(profile_modes, axis, f, fs, form_steps_only=False):
    """|H_axis->j(f)| for j = x, y, z: the model's steady response of the mean acceleration to the commanded one."""
    W = 2 * math.pi * f
    s = 1j * W
    A = [0j, 0j, 0j]
    for m in profile_modes:
        if m.get("base", "steps") == "head":
            continue
        w, z = 2 * math.pi * m["hz"], m.get("damping", 0.07)
        G_ = w * w / (s * s + 2 * z * w * s + w * w)
        d = m["drive"][axis]
        for j in range(3):
            A[j] += m["sense"][j] * d * G_
    H = A[:]
    for m in profile_modes:
        if m.get("base", "steps") != "head":
            continue
        w, z = 2 * math.pi * m["hz"], m.get("damping", 0.07)
        R = -(s * s) / (s * s + 2 * z * w * s + w * w)
        drive = sum(m["drive"][i] * A[i] for i in range(3))
        for j in range(3):
            H[j] += m["sense"][j] * R * drive
    box = abs(math.sin(math.pi * f / fs) / (math.pi * f / fs)) if f > 0 else 1.0   # the mean over a sample
    return [abs(h) * box for h in H]

# ---- spectra ----


def fft(a):
    """Plain radix-2 FFT (numpy's when there is numpy)."""
    if np is not None:
        return list(np.fft.rfft(np.asarray(a, dtype=float)))
    n = len(a)
    a = [complex(x) for x in a]
    j = 0
    for i in range(1, n):
        bit = n >> 1
        while j & bit:
            j ^= bit
            bit >>= 1
        j |= bit
        if i < j:
            a[i], a[j] = a[j], a[i]
    size = 2
    while size <= n:
        wn = cmath.exp(-2j * math.pi / size)
        for st in range(0, n, size):
            w = 1
            for k in range(size // 2):
                u, t = a[st + k], a[st + k + size // 2] * w
                a[st + k], a[st + k + size // 2] = u + t, u - t
                w *= wn
        size *= 2
    return a[:n // 2 + 1]


def welch(sig, fs, nseg):
    """One-sided power spectrum, Hann windows half overlapping, the mean taken out. -> (freqs, psd)"""
    win = [0.5 - 0.5 * math.cos(2 * math.pi * i / nseg) for i in range(nseg)]
    scale = 1.0 / (fs * sum(w * w for w in win))
    acc = [0.0] * (nseg // 2 + 1)
    count = 0
    for st in range(0, len(sig) - nseg + 1, nseg // 2):
        seg = sig[st:st + nseg]
        mean = sum(seg) / nseg
        spec = fft([(x - mean) * w for x, w in zip(seg, win)])
        for i, c in enumerate(spec):
            acc[i] += (c.real * c.real + c.imag * c.imag)
        count += 1
    psd = [p * scale * (2 if 0 < i < nseg // 2 else 1) / max(count, 1) for i, p in enumerate(acc)]
    return [i * fs / nseg for i in range(nseg // 2 + 1)], psd


def read_klipper_csv(path):
    t, a = [], [[], [], []]
    with open(path) as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith('#') or line[0].isalpha():
                continue
            parts = line.split(',')
            if len(parts) < 4:
                continue
            try:
                vals = [float(p) for p in parts[:4]]
            except ValueError:
                continue
            t.append(vals[0])
            for j in range(3):
                a[j].append(vals[j + 1])
    if len(t) < 1000:
        raise SystemExit("%s: too few measurements (%d)" % (path, len(t)))
    dur = t[-1] - t[0]
    fs = (len(t) - 1) / dur
    return fs, a


def measured_response(path, axis, args):
    """|H(f)| on each sensor axis: sqrt of PSD(measured) / PSD(commanded), over the band the test shook."""
    fs, a = read_klipper_csv(path)
    nseg = 1
    while nseg * 2 <= fs * args.seg_seconds:
        nseg *= 2
    moves = klipper_test_moves(args.freq_start, args.freq_end, args.accel_per_hz, args.hz_per_sec)
    cmd = commanded_accel(moves, fs)
    f, pc = welch(cmd, fs, nseg)
    out = {"fs": fs, "f": [], "H": [[], [], []]}
    ps = [welch(a[j], fs, nseg)[1] for j in range(3)]
    # (the commanded run and the recording last about as long; the power per second is what compares)
    tc, tm = len(cmd) / fs, len(a[0]) / fs
    # the sensor's own noise, as a response it would seem to give: its power where the test did not shake
    # (above the test's band; the noise is white), against the commanded power at each frequency
    quiet = [i for i, fi in enumerate(f) if args.freq_end * 1.3 <= fi <= 0.45 * fs]
    noise = [sorted(ps[j][i] for i in quiet)[len(quiet) // 2] if quiet else 0.0 for j in range(3)]
    out["floor"] = [[], [], []]
    for i, fi in enumerate(f):
        if fi < args.freq_start * 1.2 or fi > args.freq_end * 0.97 or pc[i] <= 0:
            continue
        out["f"].append(fi)
        for j in range(3):
            out["H"][j].append(math.sqrt(max(ps[j][i], 1e-30) * tm / (pc[i] * tc)))
            out["floor"][j].append(math.sqrt(noise[j] * tm / (pc[i] * tc)))
    return out

# ---- fitting ----


def solve(Amat, b):
    n = len(b)
    M = [row[:] + [b[i]] for i, row in enumerate(Amat)]
    for c in range(n):
        p = max(range(c, n), key=lambda r: abs(M[r][c]))
        if abs(M[p][c]) < 1e-300:
            return None
        M[c], M[p] = M[p], M[c]
        for r in range(n):
            if r != c:
                fct = M[r][c] / M[c][c]
                for k in range(c, n + 1):
                    M[r][k] -= fct * M[c][k]
    return [M[i][n] / M[i][i] for i in range(n)]


def lm(resid, p, iters=150):
    r = resid(p)
    cost = sum(x * x for x in r)
    lam = 1e-3
    for _ in range(iters):
        J = []
        for k in range(len(p)):
            d = 1e-6 * max(1.0, abs(p[k]))
            q = p[:]
            q[k] += d
            rp = resid(q)
            q[k] -= 2 * d
            rm = resid(q)
            J.append([(a - b) / (2 * d) for a, b in zip(rp, rm)])
        JTJ = [[sum(a * b for a, b in zip(J[i], J[j])) for j in range(len(p))] for i in range(len(p))]
        JTr = [sum(a * b for a, b in zip(J[i], r)) for i in range(len(p))]
        improved = False
        for _ in range(10):
            Amat = [[JTJ[i][j] + (lam * JTJ[i][i] if i == j else 0) for j in range(len(p))] for i in range(len(p))]
            step = solve(Amat, [-x for x in JTr])
            if step is None:
                lam *= 10
                continue
            q = [a + b for a, b in zip(p, step)]
            rq = resid(q)
            c = sum(x * x for x in rq)
            if c < cost:
                rel = (cost - c) / max(cost, 1e-30)
                p, r, cost = q, rq, c
                lam = max(lam / 3, 1e-9)
                improved = True
                break
            lam *= 4
        if not improved or rel < 1e-10:
            break
    return p, cost


def find_peaks(f, H, count):
    """The strongest local peaks, at least 12 % apart."""
    sm = H[:]
    cand = [i for i in range(2, len(sm) - 2) if sm[i] >= max(sm[i - 2:i + 3])]
    cand.sort(key=lambda i: -sm[i])
    out = []
    for i in cand:
        if all(abs(f[i] - f[j]) > 0.12 * f[j] for j in out):
            out.append(i)
        if len(out) >= count:
            break
    return sorted(out, key=lambda i: f[i])


def half_power_damping(f, H, i):
    top = H[i] / math.sqrt(2)
    lo = i
    while lo > 0 and H[lo] > top:
        lo -= 1
    hi = i
    while hi < len(H) - 1 and H[hi] > top:
        hi += 1
    return max(0.01, min(0.4, (f[hi] - f[lo]) / (2 * f[i])))


def unpack(p, nm, form, axis, sensed):
    modes = []
    k = 0
    for m in range(nm):
        hz, z = math.exp(max(-5.0, min(9.0, p[k]))), math.exp(max(-9.0, min(0.0, p[k + 1])))
        k += 2
        sense = [0.0, 0.0, 0.0]
        if form == "head" and m == 0:
            sense[axis] = 1.0
            for j in sensed:
                if j != axis:
                    sense[j] = p[k]
                    k += 1
        else:
            for j in sensed:
                sense[j] = p[k]
                k += 1
        drive = [0.0, 0.0, 0.0]
        drive[axis] = 1.0
        modes.append({"hz": hz, "damping": min(z, 0.95), "drive": drive, "sense": sense,
                      "base": "head" if form == "head" and m > 0 else "steps"})
    return modes


def fit_run(meas, axis, nm, form, sensed, cross_floor):
    f, H, floor = meas["f"], meas["H"], meas["floor"]
    fs = meas["fs"]
    peaks = find_peaks(f, H[axis], nm)
    if len(peaks) < nm:
        raise SystemExit("found %d peaks on the tested axis, asked for %d modes" % (len(peaks), nm))
    # the axes that have something to fit: the tested one, and others well above the noise
    use = [j for j in sensed if j == axis or max(H[j]) > cross_floor * max(H[axis])]

    def resid(p):
        modes = unpack(p, nm, form, axis, use)
        r = []
        for i, fi in enumerate(f):
            Hm = response(modes, axis, fi, fs)
            for j in use:
                # (the model's response with the sensor's noise on it: where an axis hardly moves, the noise is what is measured)
                r.append(0.5 * math.log(max(Hm[j] ** 2 + floor[j][i] ** 2, 1e-18)) - math.log(max(H[j][i], 1e-9)))
        return r

    starts = []
    base = []
    for m, i in enumerate(peaks):
        # the damping from the half-power width where the mode stands out most (a later mode can sit on the
        # first one's slope on the tested axis, and be clearer on another)
        j_best = max(use, key=lambda j: H[j][i] / (sum(H[j]) / len(H[j])))
        z = min(0.2, half_power_damping(f, H[j_best], i))
        base.append((math.log(f[i]), math.log(z), [H[j][i] * 2 * z for j in use]))
    if form == "head":
        # a mode on the head shows by the belt mode's acceleration there: |A| = 1 / |1 - r^2 + 2i z r|
        f0, z0 = math.exp(base[0][0]), math.exp(base[0][1])
        for m in range(1, nm):
            r = math.exp(base[m][0]) / f0
            A = 1 / abs(complex(1 - r * r, 2 * z0 * r))
            base[m] = (base[m][0], base[m][1], [g / A for g in base[m][2]])
    # gains: the tested axis's split between the modes (form steps); the signs, which a magnitude does not
    # show, each way for each mode after the first
    for signs in itertools.product((1, -1), repeat=nm - 1):
        signs = (1,) + signs
        p = []
        for m, (lf, lz, g) in enumerate(base):
            p += [lf, lz]
            for jj, j in enumerate(use):
                if form == "head" and m == 0 and j == axis:
                    continue
                if j == axis and form == "steps":
                    p.append(g[jj] / max(sum(b[2][use.index(axis)] for b in base), 1e-9))
                else:
                    p.append(signs[m] * g[jj])
        starts.append(p)
    best = None
    for p in starts:
        q, c = lm(resid, p)
        if best is None or c < best[1]:
            best = (q, c)
    modes = unpack(best[0], nm, form, axis, use)
    rms = math.sqrt(best[1] / max(1, len(f) * len(use)))
    return modes, rms


def fit(args):
    runs = []
    for path, ax, x, y in args.run:
        axis = {"x": 0, "y": 1}[ax.lower()]
        meas = measured_response(path, axis, args)
        nm = args.modes
        modes, rms = fit_run(meas, axis, nm, args.form, [0, 1, 2] if args.z else [0, 1], args.cross_floor)
        runs.append({"file": path, "axis": ax.lower(), "at": [float(x), float(y)], "modes": modes, "rms_log_error": rms})
    # one profile: the modes of the first run of each axis; with several places, a grid of multipliers
    profile_modes = []
    for axis in ("x", "y"):
        mine = [r for r in runs if r["axis"] == axis]
        if not mine:
            continue
        ref = mine[0]
        xs = sorted(set(r["at"][0] for r in mine))
        ys = sorted(set(r["at"][1] for r in mine))
        for k, m in enumerate(ref["modes"]):
            m = json.loads(json.dumps(m))
            if len(mine) > 1:
                if len(xs) * len(ys) != len(mine) and len(xs) > 1 and len(ys) > 1:
                    raise SystemExit("runs on %s: the places must be a full grid (every x with every y)" % axis)
                def at(xv, yv):
                    for r in mine:
                        if r["at"] == [xv, yv] or (len(ys) == 1 and r["at"][0] == xv) or (len(xs) == 1 and r["at"][1] == yv):
                            return r["modes"][k]
                    raise SystemExit("no run at %g, %g" % (xv, yv))
                ref_gain = sum(abs(v) for v in m["sense"]) or 1
                def tab(fn):
                    if len(xs) > 1 and len(ys) > 1:
                        return [[round(fn(at(xv, yv)), 4) for xv in xs] for yv in ys]
                    return [round(fn(at(xv, yv)), 4) for xv in xs for yv in ys]
                grid = {}
                if len(xs) > 1:
                    grid["x"] = xs
                if len(ys) > 1:
                    grid["y"] = ys
                grid["hz"] = tab(lambda mm: mm["hz"] / m["hz"])
                grid["damping"] = tab(lambda mm: mm["damping"] / m["damping"])
                grid["gain"] = tab(lambda mm: (sum(abs(v) for v in mm["sense"]) or 1) / ref_gain)
                m["grid"] = grid
            for key in ("hz", "damping"):
                m[key] = round(m[key], 4)
            m["sense"] = [round(v, 4) for v in m["sense"]]
            profile_modes.append(m)
    if len(profile_modes) > 8:
        raise SystemExit("more than 8 modes: fit fewer (--modes)")
    out = {"resonance": {"modes": profile_modes, "sources": args.source or ["resonance-fit.py from %s" % ", ".join(r["file"] for r in runs)]},
           "fit": {"form": args.form, "runs": runs}}
    text = json.dumps(out, indent=2)
    if args.output:
        with open(args.output, "w") as f:
            f.write(text + "\n")
    else:
        print(text)
    return out

# ---- synthetic recordings ----


NOISE = {   # mm/s^2 rms per sample at the rate below (printer_boards.c accel_noise_sigma())
    "adxl345": lambda fs: 0.75 * 0.0039 * G * math.sqrt(max(fs, 100) / 100),
    "lis2dw": lambda fs: 160e-6 * G * math.sqrt(fs / 2),
    "lsm6dso": lambda fs: 110e-6 * G * math.sqrt(fs / 2),
    "none": lambda fs: 0.0,
}


def synth(args, profile=None, axis=None, at=None):
    if profile is None:
        with open(args.profile) as f:
            profile = json.load(f)
        profile = profile.get("resonance", profile)
    axis = {"x": 0, "y": 1}[args.axis] if axis is None else axis
    at = at or (args.at if args.at else [0.0, 0.0])
    fs, sub = args.rate, 4
    moves = klipper_test_moves(args.freq_start, args.freq_end, args.accel_per_hz, args.hz_per_sec)
    pos = commanded_positions(moves, fs, sub)
    acc = simulate(profile, axis, pos, fs, sub, at)
    rng = random.Random(args.seed)
    sigma = NOISE[args.noise](fs)
    lines = ["#time,accel_x,accel_y,accel_z"]
    for k, a in enumerate(acc):
        a = [a[0], a[1], a[2] + G]
        lines.append("%.6f,%.3f,%.3f,%.3f" % (k / fs, *(x + rng.gauss(0, sigma) for x in a)))
    if args.output:
        with open(args.output, "w") as f:
            f.write("\n".join(lines) + "\n")
    return lines

# ---- the self-test: known profiles through the model, fitted back ----


def selftest(args):
    import tempfile
    tmp = tempfile.mkdtemp(prefix="resonance-fit-")
    ok = True
    base = dict(freq_start=5.0, freq_end=133.0, accel_per_hz=75.0, hz_per_sec=2.0, rate=3200.0, noise="adxl345",
                seed=1, seg_seconds=1.25, modes=2, z=False, cross_floor=0.03, source=None, output=None)

    def ns(**kw):
        d = dict(base)
        d.update(kw)
        return argparse.Namespace(**d)

    def check(name, got, want, tol):
        nonlocal ok
        good = abs(got - want) <= tol * max(abs(want), 1e-9)
        ok &= good
        print("%s %-44s %9.4f (made with %.4f, within %g %%)" % ("ok    " if good else "FAILED", name, got, want, tol * 100))

    cases = [
        ("two modes on the belts", "steps",
         {"modes": [{"hz": 48, "damping": 0.07, "drive": [1, 0, 0], "sense": [0.8, 0.1, 0]},
                    {"hz": 120, "damping": 0.05, "drive": [1, 0, 0], "sense": [0.2, 0.15, 0]}]}),
        ("a belt mode and one ringing on the head", "head",
         {"modes": [{"hz": 48, "damping": 0.07, "drive": [1, 0, 0], "sense": [1, 0, 0]},
                    {"hz": 120, "damping": 0.05, "drive": [1, 0, 0], "sense": [0.3, 0.25, 0], "base": "head"}]}),
    ]
    for name, form, prof in cases:
        print("--", name)
        path = os.path.join(tmp, "x.csv")
        synth(ns(output=path), profile=prof, axis=0, at=[0, 0])
        got = fit(ns(run=[[path, "x", "0", "0"]], form=form, output=os.path.join(tmp, "out.json")))["resonance"]["modes"]
        for k, (g, w) in enumerate(zip(got, prof["modes"])):
            check("mode %d frequency, Hz" % k, g["hz"], w["hz"], 0.005)
            check("mode %d damping" % k, g["damping"], w["damping"], 0.10)
            for j, ax in enumerate("xy"):
                if abs(w["sense"][j]) > 0.05 and not (form == "head" and k == 0 and j == 0):
                    check("mode %d sense on %s (magnitude)" % (k, ax), abs(g["sense"][j]), abs(w["sense"][j]), 0.05)
    # where the head is: the high mode lower at the far end of X
    print("-- a mode's frequency by where the head is")
    prof = {"modes": [{"hz": 48, "damping": 0.07, "drive": [1, 0, 0], "sense": [0.8, 0, 0]},
                      {"hz": 120, "damping": 0.05, "drive": [1, 0, 0], "sense": [0.2, 0, 0],
                       "grid": {"x": [0, 200], "hz": [1, 0.9]}}]}
    runs = []
    for x in (0, 200):
        path = os.path.join(tmp, "x%d.csv" % x)
        synth(ns(output=path), profile=prof, axis=0, at=[x, 100])
        runs.append([path, "x", str(x), "100"])
    got = fit(ns(run=runs, form="steps", output=os.path.join(tmp, "out.json")))["resonance"]["modes"]
    check("mode 1 grid: frequency multiplier at X 200", got[1]["grid"]["hz"][1], 0.9, 0.005)
    check("mode 0 grid: frequency multiplier at X 200", got[0]["grid"]["hz"][1], 1.0, 0.005)
    print("self-test %s" % ("passed" if ok else "FAILED"))
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sp = ap.add_subparsers(dest="cmd", required=True)

    def test_opts(p):
        p.add_argument("--freq-start", type=float, default=5.0)
        p.add_argument("--freq-end", type=float, default=133.0)
        p.add_argument("--accel-per-hz", type=float, default=75.0)
        p.add_argument("--hz-per-sec", type=float, default=1.0)
        p.add_argument("-o", "--output")
    p = sp.add_parser("fit", help="fit a profile to Klipper's raw recordings")
    p.add_argument("--run", nargs=4, action="append", required=True, metavar=("FILE", "AXIS", "X", "Y"))
    p.add_argument("--modes", type=int, default=2, help="modes to fit for each tested axis (default 2)")
    p.add_argument("--form", choices=("steps", "head"), default="steps")
    p.add_argument("--z", action="store_true", help="fit the sensor's Z too")
    p.add_argument("--cross-floor", type=float, default=0.03, help="fit another axis where its response is above this share of the tested one's")
    p.add_argument("--seg-seconds", type=float, default=1.25, help="the spectra's window, s (resolution 1/this)")
    p.add_argument("--source", action="append", help="what the recordings are (kept in the profile's sources)")
    test_opts(p)
    p = sp.add_parser("synth", help="a recording made by the model")
    p.add_argument("profile")
    p.add_argument("--axis", choices=("x", "y"), required=True)
    p.add_argument("--at", nargs=2, type=float)
    p.add_argument("--rate", type=float, default=3200.0)
    p.add_argument("--noise", choices=sorted(NOISE), default="adxl345")
    p.add_argument("--seed", type=int, default=1)
    test_opts(p)
    sp.add_parser("selftest", help="known profiles through the model, fitted back")
    args = ap.parse_args()
    if args.cmd == "fit":
        fit(args)
    elif args.cmd == "synth":
        if not args.output:
            raise SystemExit("synth: -o FILE")
        synth(args)
    else:
        sys.exit(selftest(args))


if __name__ == "__main__":
    main()
