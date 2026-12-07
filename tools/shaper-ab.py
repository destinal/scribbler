#!/usr/bin/env python3
"""A/B test of input shapers on emulated printers: now `scribbler shaper-ab` (host/core/src/shaper_ab.rs).

  shaper-ab.py GOLDEN [--variants none,klipper,custom] [--repeats 3] [--custom-gcode FILE]
               [--custom-cmd "CMD {id}"] [--gcode FILE.gcode] [--set KEY=VALUE]... [--out DIR]
               [--scribbler PATH]

This script only passes its arguments on to `scribbler shaper-ab`: the scribbler given with
--scribbler PATH, else the one on the PATH. `scribbler help` and docs/accelerometers.md say what
the comparison does and what it measures.
"""
import os
import shutil
import subprocess
import sys


def main():
    args = sys.argv[1:]
    if args and args[0] in ("-h", "--help"):
        print(__doc__)
        return 0
    exe = None
    rest = []
    i = 0
    while i < len(args):
        a = args[i]
        if a == "--scribbler" and i + 1 < len(args):
            exe = args[i + 1]
            i += 2
            continue
        if a.startswith("--scribbler="):
            exe = a.split("=", 1)[1]
            i += 1
            continue
        rest.append(a)
        i += 1
    exe = exe or shutil.which("scribbler") or shutil.which("scribbler-cli")
    if not exe:
        print("shaper-ab.py: no scribbler found on the PATH; give it with --scribbler PATH", file=sys.stderr)
        return 3
    try:
        return subprocess.call([exe, "shaper-ab"] + rest)
    except KeyboardInterrupt:
        return 130
    except OSError as e:
        print("shaper-ab.py: %s: %s" % (exe, e), file=sys.stderr)
        return 3


if __name__ == "__main__":
    sys.exit(main())
