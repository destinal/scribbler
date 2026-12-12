"""The height check's test prints (README: "Printing at the wrong height"): G-code files of small squares (three walls,
layers of 0.3 mm), each a row of the matrix. usage: python3 make-gcode.py [FOLDER] (default: the current folder)"""
import sys
OUT = sys.argv[1] if len(sys.argv) > 1 else '.'
def head(pre):
    return ["; scribbler height-check test", "G28", "M104 S210", "M109 S210", "G90", "M83", "G92 E0"] + pre
def square(z, x0, y0, s, hop=False, loops=3):
    out = ["G1 Z%.2f F600" % z]
    for k in range(loops):
        a = x0 + k * 0.45; b = y0 + k * 0.45; e = s - 2 * k * 0.45
        pts = [(a, b), (a + e, b), (a + e, b + e), (a, b + e), (a, b)]
        if hop:
            out += ["G1 E-0.8 F1800", "G1 Z%.2f F600" % (z + 0.6)]
        out.append("G1 X%.2f Y%.2f F6000" % pts[0])
        if hop:
            out += ["G1 Z%.2f F600" % z, "G1 E0.8 F1800"]
        for (x, y), (px, py) in zip(pts[1:], pts[:-1]):
            out.append("G1 X%.2f Y%.2f E%.4f F1800" % (x, y, 0.05 * abs(x - px + y - py)))
    return out
def tail():
    return ["G1 E-1 F1800", "G91", "G1 Z10 F600", "G90", "M104 S0"]
def squares(name, pre=(), at=None, hop=False, layers=4, x0=100, y0=100, s=20, start_z=0.3, resume=None):
    L = list(resume) if resume is not None else head(list(pre))
    for i in range(layers):
        z = start_z + 0.3 * i
        L += (at or {}).get(i + 1, [])
        L += square(z, x0, y0, s, hop)
    open('%s/%s.gcode' % (OUT, name), 'w').write("\n".join(L + tail()) + "\n")
def bridge(name):
    # two 8 mm pillars 20 mm apart, 12 layers; then a bridge across the gap (lines over air) and two layers on it
    L = head([])
    for i in range(12):
        z = 0.3 + 0.3 * i
        L += square(z, 90, 100, 8) + square(z, 118, 100, 8)
    z = 0.3 + 0.3 * 12
    L.append("G1 Z%.2f F600" % z)
    for k in range(17):
        y = 100.2 + k * 0.45
        L += ["G1 X90.2 Y%.2f F6000" % y, "G1 X125.8 Y%.2f E%.4f F900" % (y, 0.05 * 35.6)]
    for j in range(2):
        L += square(z + 0.3 * (j + 1), 90, 100, 36, loops=2)
    open('%s/%s.gcode' % (OUT, name), 'w').write("\n".join(L + tail()) + "\n")
squares('ok-square')
squares('ok-zhop', hop=True)
squares('ok-babystep', at={2: ["SET_GCODE_OFFSET Z=0.2"], 3: ["SET_GCODE_OFFSET Z=-0.2"], 4: ["SET_GCODE_OFFSET Z=0"]})
squares('ok-mesh', x0=10, y0=10, s=40, layers=3)
bridge('ok-bridge')
squares('bad-offset-up', pre=["SET_GCODE_OFFSET Z=25"], at={4: ["SET_GCODE_OFFSET Z=0"]}, layers=3)
squares('bad-desync', at={2: ["SET_KINEMATIC_POSITION Z=-24.7"]}, layers=4)
squares('bad-mesh', x0=10, y0=10, s=40, layers=3)
squares('bad-offset-down', pre=["SET_GCODE_OFFSET Z=-0.5"], at={4: ["SET_GCODE_OFFSET Z=0"]}, layers=3)
# a resume after a power cut that declares the wrong height (5 mm lower than the nozzle is): no homing of Z, as a power-loss resume
squares('bad-resume', resume=["; scribbler height-check test: a resume that declares the wrong height", "M104 S210", "M109 S210", "SET_KINEMATIC_POSITION X=100 Y=100 Z=1.2", "G90", "M83",
                              "G91", "G1 Z5 F600", "G90", "G28 X Y", "SET_KINEMATIC_POSITION Z=1.2"], start_z=1.2, layers=2)
