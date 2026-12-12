#!/usr/bin/env python3
"""The height check's matrix (README: "Printing at the wrong height"): each row a print with `scribbler run-test`
on a printer of yours, and whether the check caught it. Use a throwaway printer: the rows change the bed's
shape (`control bed_corner_fl=...`, then `bed=flat`) and the printer's G-code offset while they run, and the
mesh rows make a bed mesh. The prints are made first (make-gcode.py, beside this file) in FOLDER.

usage: python3 matrix.py PRINTER FOLDER [ROW ...]      (scribbler from PATH, or $SCRIBBLER)
exit status 0: every row as expected (the ok-* prints pass, the bad-* prints fail with "wrong-height")"""
import json
import os
import subprocess
import sys

ROWS = ['ok-square', 'ok-zhop', 'ok-babystep', 'ok-bridge', 'bad-offset-up', 'bad-desync', 'bad-offset-down',
        'ok-mesh', 'bad-mesh', 'bad-resume']
HERE = os.path.dirname(os.path.abspath(__file__))


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    printer, folder, rows = sys.argv[1], sys.argv[2], sys.argv[3:] or ROWS
    cli = os.environ.get('SCRIBBLER', 'scribbler')
    os.makedirs(folder, exist_ok=True)
    subprocess.run([sys.executable, os.path.join(HERE, 'make-gcode.py'), folder], check=True)

    def sc(*args):
        return subprocess.run([cli, *args], capture_output=True, text=True)

    good = True
    for row in rows:
        extra = []
        if row == 'ok-mesh':
            # a warped bed, and a mesh made on it: the mesh follows the bed
            sc('control', printer, 'bed_corner_fl=1.5', 'bed_bow=0.4')
            extra = ['--gcode', 'G28', '--gcode', 'BED_MESH_CALIBRATE']
        if row == 'bad-mesh':
            # the same mesh on a bed made flat again: where it lifts the nozzle, the print floats
            sc('control', printer, 'bed=flat')
        if row == 'bad-resume':
            sc('gcode', printer, 'BED_MESH_CLEAR')
        r = sc('run-test', printer, os.path.join(folder, row + '.gcode'), '--timeout', '1500', '--gcode', 'SET_GCODE_OFFSET Z=0', *extra)
        try:
            res = json.loads(r.stdout)
        except ValueError:
            print(f'{row}: run-test said nothing usable: {r.stderr.strip()[-300:]}')
            good = False
            continue
        laid = res.get('plastic_laid') or {}
        want = 'complete' if row.startswith('ok-') else 'wrong-height'
        ok = res.get('state') == want
        good &= ok
        print(f"{row}: {'as expected' if ok else 'NOT AS EXPECTED'} - run-test {res.get('state')}, check {laid.get('verdict')}"
              f"{', ' + laid['warning'] if laid.get('warning') else ''}")
    sys.exit(0 if good else 1)


if __name__ == '__main__':
    main()
