#!/usr/bin/env python3
"""The boards' number options given through -machine, read back over QMP: each set to a value
that is not its default, the default, and a value the option refuses.

usage: python3 -I tools/machine-options-check.py QEMU_SYSTEM_MIPSEL

The machine is made and left paused (-S): nothing runs, no disk or kernel is needed. QMP is on
the emulator's standard input and output, so it runs alike on Linux, macOS and Windows.

Why: these options were once registered as class properties holding an offset into the machine
(object_class_property_add_uint32_ptr takes one value's address for the whole class), so setting
one wrote to a small number taken as an address and the emulator crashed at start - a K1 with
touch_addr=0x14 could not be started at all.
"""
import json
import subprocess
import sys

# machine, options, property, value expected (None: the emulator refuses, with this text)
CASES = [
    ('k1', 'touch-addr=0x14', 'touch-addr', 0x14),
    ('k1', '', 'touch-addr', 0x5d),
    ('k1', 'touch-addr=0x5d', 'touch-addr', 0x5d),
    ('k1', 'touch-addr=0x13', None, 'touch-addr: 0x5d or 0x14'),
    ('k1', 'usb-hub-ports=4', 'usb-hub-ports', 4),
    ('k1', '', 'usb-hub-ports', 0),
    ('k1', 'usb-hub-ports=16', None, 'usb-hub-ports: 1 to 15'),
    ('k1', 'touch-addr=0x14,usb-hub-ports=4', 'touch-addr', 0x14),
    ('creator5', 'socid=0x18000', 'socid', 0x18000),
    ('creator5', 'socid=0x100000', None, 'socid: 20 bits'),
]


def run(qemu, machine, opts, prop):
    m = machine + (',' + opts if opts else '')
    msgs = [{'execute': 'qmp_capabilities'}]
    if prop:
        msgs.append({'execute': 'qom-get', 'arguments': {'path': '/machine', 'property': prop}})
    msgs.append({'execute': 'quit'})
    p = subprocess.run([qemu, '-M', m, '-S', '-display', 'none', '-nodefaults', '-qmp', 'stdio'],
                       input=''.join(json.dumps(x) + '\n' for x in msgs), capture_output=True,
                       text=True, timeout=60)
    values = []
    for line in p.stdout.splitlines():
        try:
            r = json.loads(line)
        except ValueError:
            continue
        if 'return' in r and r['return'] != {}:
            values.append(r['return'])
    return p.returncode, values, p.stderr


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    fails = 0
    for machine, opts, prop, want in CASES:
        name = '%s,%s' % (machine, opts) if opts else machine
        rc, values, err = run(sys.argv[1], machine, opts, prop)
        if prop is None:
            ok = rc != 0 and want in err
            what = 'refused' if ok else 'rc %d, %s' % (rc, err.strip()[-200:] or 'no message')
        else:
            ok = rc == 0 and values == [want]
            what = '%s = %s' % (prop, values) if rc == 0 else 'rc %d, %s' % (rc, err.strip()[-200:])
        print('%s  %-36s %s' % ('ok  ' if ok else 'FAIL', name, what))
        fails += not ok
    print('%d passed, %d failed' % (len(CASES) - fails, fails))
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
