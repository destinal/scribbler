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
import argparse, gzip, json, os, re, shutil, socket, struct, subprocess, sys, threading, time, zlib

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


def crc(data, c=0xffffffff):
    for b in data:
        c ^= b
        for _ in range(32):
            c = ((c << 1) ^ 0x04c11db7) & 0xffffffff if c & 0x80000000 else (c << 1) & 0xffffffff
    return c


def crc16(b):
    c = 0xffff
    for x in b:
        c ^= x
        for _ in range(8):
            c = (c >> 1) ^ 0xa001 if c & 1 else c >> 1
    return c


def crc16_any(b, init, poly, refl, xorout):
    if refl:
        r = int('{:016b}'.format(poly)[::-1], 2)
        c = init
        for x in b:
            c ^= x
            for _ in range(8):
                c = (c >> 1) ^ r if c & 1 else c >> 1
    else:
        c = init
        for x in b:
            c ^= x << 8
            for _ in range(8):
                c = ((c << 1) ^ poly) & 0xffff if c & 0x8000 else (c << 1) & 0xffff
    return c ^ xorout


SUMS = {1: (0xffff, 0x8005, True, 0), 2: (0, 0x1021, True, 0), 3: (0xffff, 0x1021, False, 0),
        4: (0xffff, 0x1021, True, 0xffff), 5: (0, 0x1021, False, 0), 6: (0, 0x8005, True, 0)}


def twfile_steps(name, data, chunk=2012, kind=1):
    """`twfile` and its packets, as xindi sends them (CRC-16/MODBUS packets of 2012 bytes)."""
    steps = ['h:' + ('twfile "%s",%d' % (name, len(data))).encode().hex() + 'ffffff', 'w:0.3']
    for k, i in enumerate(range(0, len(data), chunk)):
        d = data[i:i + chunk]
        if kind == 1:
            c = crc16(d)
            d += bytes([c & 0xff, c >> 8])
        # the next packet only after this one has crossed the line (115200 baud) and been answered, as xindi waits
        steps += ['h:' + (bytes.fromhex('3aa1bb447ffffe') + bytes([kind]) + struct.pack('<HH', k, len(d)) + d).hex(),
                  'w:%.2f' % (0.15 + (len(d) + 12) * 10 / 115200)]
    return steps


def thumbnail_tests(folder, page):
    """Thumbnails from a folder of JPEG files: uploaded to ram/file0.jpg .. (as the printer does), shown on `page`."""
    names = sorted(f for f in os.listdir(folder) if f.lower().endswith('.jpg'))[:6]
    tests = []
    for k, n in enumerate(names):
        tests.append(('twfile %s' % n, ['t:page 3', 'w:1'] + twfile_steps('ram/file%d.jpg' % k,
                     open(os.path.join(folder, n), 'rb').read(), kind=k % 2) + ['w:0.5']))
    tests.append(('thumbnails shown', ['t:page %d' % page, 'w:2', 's:jpeg', 't:delfile "ram/file0.jpg"', 'w:1', 's:jpeg',
                                       't:tsw 255,1', 't:page 3', 'w:1.5']))
    tests.append(('twfile errors', ['t:twfile "x.jpg",10', 't:twfile "ram/big.jpg",900000', 'w:0.5'] +
                  twfile_steps('ram/abort.jpg', b'', kind=0)[:2] +
                  ['h:3aa1bb447ffffe00ffff0000', 'w:0.5', 't:get dp', 'w:0.3']))
    return tests


def colpic_text(w=64, h=48):
    """A test picture (stripes of 5 colours, 40 of them, so that banks are used too) in ColPic's text encoding."""
    pal = [(i * 1597) & 0xffff for i in range(40)]
    runs = []
    for y in range(h):
        for x in range(w):
            k = ((x // 7) + (y // 5) * 3) % 40
            if runs and runs[-1][0] == k and runs[-1][1] < 255:
                runs[-1][1] += 1
            else:
                runs.append([k, 1])
    codes, bank = bytearray(), 0
    for k, n in runs:
        if k // 32 != bank:
            bank = k // 32
            codes.append(0xe0 | bank)
        codes += bytes([(n << 5) | (k & 31)]) if n <= 6 else bytes([k & 31, n])
    palb = b''.join(struct.pack('<H', c) for c in pal)
    data = bytes([3, 0, 0, 0]) + struct.pack('<IIIII', w, h, 0x05ddc33c, len(palb), len(codes)) + bytes(8) + palb + codes
    data += bytes(-len(data) % 3)
    out = ''
    for i in range(0, len(data), 3):
        v = data[i] << 16 | data[i + 1] << 8 | data[i + 2]
        for sh in (18, 12, 6, 0):
            c = (v >> sh) & 63
            out += '~' if c == 44 else chr(0x30 + c)
    return out


def colpic_test():
    text = colpic_text()
    steps = ['t:page 3', 'w:1.5', 't:cp0.close()', 'w:0.3', 's', 't:cp0.write("0123")', 'w:0.3', 's', 't:cp0.close()']
    steps += ['t:cp0.write("%s")' % text[i:i + 200] for i in range(0, len(text), 200)]
    return ('colpic', steps + ['w:0.5', 's', 't:cp0.close()', 'w:0.3', 's', 't:cp0.write(5)', 't:cp0.write()',
                               't:cp0.close(1)', 't:preview.cp0.close()', 'w:0.5'])


def framed(text, ok=True, kind=1):
    """An instruction with a check sum of the given type, ended with FE FE FE, as hex."""
    b = text.encode()
    c = crc16_any(b, *SUMS[kind]) if kind in SUMS else crc(b) & 0xffff if kind == 10 else 0
    c ^= 0 if ok else 1
    return 'h:' + (b + bytes([c & 0xff, c >> 8, kind]) + b'\xfe\xfe\xfe').hex()


# One test per instruction (and per reply rule): steps for both panels, then their replies and screens compared.
#   t:TEXT an instruction   h:HEX raw bytes   w:SECONDS a wait   s a screendump   down:X,Y / up:X,Y / tap:X,Y a touch
#   move:X,Y a finger moved while down   drag:X0,Y0,X1,Y1,MS[,STEPS[,HOLD]] a drag from one point to another
SUITE = [
    ('bkcmd replies', ['t:bkcmd=3', 't:page 3', 'w:1.5', 't:n0.val=24', 't:n0.val=24', 't:bkcmd=2', 'w:0.5', 's']),
    ('bkcmd range', ['t:bkcmd=4', 't:get bkcmd', 't:bkcmd=1', 't:dim=50', 't:bkcmd=0', 't:dim=60', 't:xyz', 't:bkcmd=2', 'w:0.5']),
    ('assignment errors', ['t:b0.picc=500', 't:t0.txt=5', 't:n0.val="5"', 't:n0.val=1+"a"', 't:n0.zz=1',
                           't:nosuch.txt="a"', 't:t0.txt="a\\qb"', 't:t0.txt="open', 'w:0.5', 's']),
    ('get', ['t:get dp', 't:get n0.val', 't:get b0.picc', 't:get b0.txt', 't:get 5', 't:get "ab"', 't:get dim',
             't:get bauds', 't:get bkcmd', 't:get 1+1', 't:get nosuch', 'w:0.5']),
    ('sendme', ['t:sendme', 'w:0.3']),
    ('page errors', ['t:page 200', 't:page nosuch', 't:page', 'w:0.5']),
    ('vis', ['t:vis nosuch,0', 't:vis 99,0', 't:vis b0', 't:vis b1,0', 'w:0.3', 's', 't:vis b1,1', 'w:0.3', 's',
             't:vis 255,0', 'w:0.3', 's', 't:vis 255,1', 'w:0.5', 's', 't:vis 0,0', 'w:0.3']),
    ('tsw', ['t:tsw 99,1', 't:tsw b1,0', 'tap:100,77', 'w:0.5', 't:tsw b1,1', 'tap:100,77', 'w:0.5', 't:tsw 255,1',
             'w:0.3']),
    ('ref', ['t:fill 10,10,300,200,63488', 'w:0.3', 's', 't:ref b1', 'w:0.3', 's', 't:ref 0', 'w:0.5', 's',
             't:ref 99', 'w:0.3']),
    ('click', ['t:click b1,1', 'w:0.3', 's', 't:click b1,0', 'w:0.5', 's', 't:click nosuch,1', 't:click b1,2',
               'w:0.3']),
    ('print prints printh', ['t:prints "abc",2', 't:prints 258,2', 't:prints "abc",0', 't:printh 41 42',
                             't:print 1', 't:print "xy"', 'w:0.5']),
    ('expressions', ['t:sys0=2147483647+1', 't:get sys0', 't:sys0=7-2*3', 't:get sys0', 't:sys0=7/0', 't:get sys0',
                     't:sys0=-7%3', 't:get sys0', 't:sys0=0x0102|0x10', 't:get sys0', 't:sys0=1<<4', 't:get sys0',
                     't:sys0+=5', 't:get sys0', 't:sys0++', 't:get sys0', 't:sys0-=100', 't:get sys0', 'w:0.5']),
    ('strings', ['t:t0.txt="12345678901234567890123456789"', 't:get t0.txt', 't:t0.txt+="ab"', 't:get t0.txt',
                 't:t0.txt-=3', 't:get t0.txt', 't:t0.txt=t0.txt+"x"', 't:get t0.txt', 'w:0.5', 's']),
    ('btlen covx', ['t:btlen "abc",sys0', 't:get sys0', 't:btlen 5,sys0', 't:covx "12abc",sys1,0,0', 't:get sys1',
                    't:covx 1234567,t0.txt,0,1', 't:get t0.txt', 't:covx 255,t0.txt,0,2', 't:get t0.txt',
                    't:covx 5,sys1,0,0', 'w:0.5']),
    ('wepo repo', ['t:wepo 1234,100', 't:repo sys0,100', 't:get sys0', 't:wepo 1,1023', 't:repo sys0,5000',
                   't:wepo 2,100', 'w:0.5']),
    ('other page', ['t:preview.cp0.close()', 't:preview.cp0_text.txt=""', 't:logo.version.val=101',
                    't:get logo.version.val', 't:cp0.close()', 'w:0.5', 's']),
    ('drawing', ['t:cls 2016', 't:fill 0,0,100,100,63488', 't:pic 10,10,500', 't:xstr 0,0,100,30,9,0,0,0,0,1,"a"',
                 't:pic 100,100,30', 't:xstr 300,200,300,60,1,0,65535,1,1,1,"draw"', 'w:0.5', 's', 't:page 3',
                 'w:1.5', 's']),
    ('delfile', ['t:bkcmd=3', 't:delfile "ram/x.jpg"', 't:bkcmd=2', 't:page 4', 'w:2', 't:delfile "ram/file0.jpg"',
                 'w:2', 't:tsw 255,1', 't:page 3', 'w:1.5']),
    ('dim baud', ['t:dim=150', 't:get dim', 't:dim=256', 't:get dim', 't:dims=80', 't:get dims', 't:bkcmd=3',
                  't:baud=12345', 't:get dp', 't:bauds=115200', 't:bkcmd=2', 't:dim=100', 'w:0.5']),
    ('delay', ['t:delay=500', 't:get dp', 'w:0.2', 't:sendme', 'w:0.6']),
    ('check sum', [framed('get dp'), framed('get dp', False), 't:bkcmd=3', framed('dim=90'), framed('dim=91', False),
                   't:bkcmd=2', 'w:0.5']),
    ('check sum types', ['t:bkcmd=3'] + [framed('sys0=10%d' % k, kind=k) for k in range(1, 8)] +
     ['t:get sys0', framed('sys0=108881', kind=10), 't:get sys0', framed('sys0=108882', kind=10), 't:get sys0',
      't:bkcmd=0', framed('dim=99', False), 't:sys0=5' + '\x05', 't:bkcmd=2', 'w:0.5']),
    ('dp', ['t:bkcmd=3', 't:dp=500', 't:dp=3', 'w:1.5', 't:get dp', 't:bkcmd=2', 'w:0.3']),
    ('timers asleep', ['t:page 0', 'w:2.2', 't:get va0.val', 't:sleep=1', 'w:3', 't:get va0.val', 't:sleep=0',
                       'w:0.1', 't:get va0.val', 'w:2', 't:get va0.val', 't:page 3', 'w:1.5']),
    ('address', ['t:bkcmd=3', 't:addr=256', 'h:0001676574206470ffffff', 'h:0100676574206470ffffff', 't:get dp',
                 'h:ffff676574206470ffffff', 'h:0001616464723d30ffffff', 't:addr=100', 't:get addr', 't:bkcmd=2',
                 'w:0.5']),
    ('sendxy', ['t:page 3', 'w:1.5', 't:sendxy=1', 'tap:100,77', 'w:0.6', 'tap:240,90', 'w:0.6', 't:sendxy=0',
                'w:0.3']),
    ('sleep', ['t:bkcmd=3', 't:sleep=1', 'w:0.3', 't:get dp', 't:page 5', 't:dim=50', 'w:0.3', 't:sleep=0', 'w:0.3',
               't:get dp', 't:sleep=2', 't:get sleep', 'w:0.3', 't:thup=1', 't:wup=5', 't:sleep=1', 'w:0.3',
               'tap:300,200', 'w:1.5', 't:get dp', 't:thup=0', 't:wup=255', 't:sleep=1', 'tap:300,200', 'w:0.5',
               't:sleep=0', 'w:0.3', 't:usup=1', 't:sleep=1', 'w:0.3', 't:page 3', 'w:1.5', 't:get dp', 't:usup=0',
               't:thsp=1', 't:get thsp', 't:thsp=0', 't:bkcmd=2', 'w:0.5', 's']),
    ('auto sleep', ['t:thup=1', 't:thsp=3', 'w:4.5', 'tap:300,200', 'w:1', 't:thsp=0', 't:thup=0', 't:sleep=0',
                    't:get sleep', 't:page 3', 'w:1.5', 's']),
    ('overflow', ['h:' + '61' * 5000 + 'ffffff', 't:get dp', 'w:0.5']),
    ('unknown and if', ['t:i 1,1,1,0', 't:nosuchinsn 1', 't:Get dp', 'w:0.5']),
    ('connect runmod', ['t:connect', 't:runmod=1', 't:runmod=9', 'w:0.5']),
    ('ref_stop com_stop', ['t:ref_stop', 't:t0.txt="stopped"', 'w:0.3', 's', 't:ref_star', 'w:0.3', 's',
                           't:com_stop', 't:get dp', 'w:0.3', 't:com_star', 'w:0.5']),
    ('rest', ['t:rest', 'w:4', 't:get dp', 'w:0.5', 's']),
    # QIDI's sliders (page 58) lie under buttons: those hidden first. Each drag rests before the finger lifts: the
    # emulated panel's touch controller reports moves a little late, and a release does not move a slider
    ('slider touch', ['t:page 58', 'w:1.5'] + ['t:vis %d,0' % i for i in range(47, 62)] + ['w:0.3', 's'] +
     sum((['tap:%d' % x + ',%d' % y, 'w:0.3', 't:get b[21].val', 'w:0.1'] for x, y in
          ((290, 276), (290, 70), (290, 374), (290, 375), (290, 69), (257, 200), (256, 200), (290, 221))), []) +
     ['s', 'down:290,300', 'w:0.3', 't:get b[21].val', 'move:290,250', 'w:0.3', 't:get b[21].val', 'move:290,200',
      'w:0.3', 't:get b[21].val', 's', 'up:290,200', 'w:0.3', 's', 'drag:470,360,470,120,400,10,300', 'w:0.3',
      't:get b[22].val', 'down:650,100', 'w:0.3', 'move:650,500', 'w:0.3', 'up:650,500', 'w:0.3', 't:get b[23].val',
      'w:0.3', 's']),
    # line breaks after a text's last character start no line (page 88's b[26] is centred vertically; QIDI's Spanish
    # text there ends with one)
    ('text final line break', ['t:page 88', 'w:1.5', 't:b[26].txt="N\xc3\xbamero de la m\xc3\xa1quina:\\r"', 'w:0.3', 's',
                               't:b[26].txt="One\\r\\r"', 'w:0.3', 's', 't:b[26].txt="One\\rTwo\\r"', 'w:0.3', 's',
                               't:b[26].txt="One\\rTwo"', 'w:0.3', 's', 't:b[26].txt="One\\r\\rTwo\\r\\r"', 'w:0.3',
                               's']),
    # sliding text (SPEC 7.6): page 65's b[30] (visible, empty) lies over b[25] and would take the touch. A slow drag
    # follows 1:1 and gives no inertia; pulled past the top it stops 32 pixels out and springs back; then a flick
    ('sliding text drag', ['t:page 65', 'w:1.5', 't:vis 30,0', 't:vis 25,1', 't:b[25].txt="%s"' % ''.join(
        'Line %d of a long text\\r' % i for i in range(1, 31)), 'w:0.5', 't:get b[25].maxval_y', 'down:540,280',
        'w:0.3', 'move:540,250', 'w:0.3', 'move:540,220', 'w:0.3', 'move:540,180', 'w:0.3', 'move:540,150', 'w:0.3',
        't:get b[25].val_y', 'up:540,150', 'w:2.5', 't:get b[25].val_y', 's', 't:b[25].val_y=0', 'w:0.2',
        'down:540,150', 'w:0.3', 'move:540,250', 'w:0.3', 'move:540,350', 'w:0.3', 't:get b[25].val_y', 's',
        'up:540,350', 'w:2.5', 't:get b[25].val_y', 's', 't:b[25].val_y=400', 'w:0.2', 'down:540,150', 'w:0.3',
        'move:540,50', 'w:0.3', 'move:540,10', 'w:0.3', 't:get b[25].val_y', 'up:540,10', 'w:2.5',
        't:get b[25].val_y', 's']),
    # a flick's coast depends on where the touch controller's 32 ms polls fall among the moves, which two separate
    # emulators can't share: reported, not counted
    ('sliding text flick (timing)', ['t:page 65', 'w:1.5', 't:vis 30,0', 't:vis 25,1', 't:b[25].txt="%s"' % ''.join(
        'Line %d of a long text\\r' % i for i in range(1, 31)), 'w:0.5', 'drag:540,290,540,130,130,4', 'w:3.5',
        't:get b[25].val_y', 'w:0.5', 's']),
    # animations (SPEC 7.7): page 11's b[19] (two 500 ms frames) and the 750 ms icons, screendumps away from frame changes
    ('animation frames', ['t:page 11', 'w:0.3', 's', 'w:0.6', 's', 'w:0.3', 's', 'w:0.6', 's', 'w:0.8', 's']),
    ('animation writes', ['t:page 11', 'w:0.7', 't:b[19].en=2', 'w:0.3', 't:get b[19].en', 's', 'w:0.5', 's',
                          't:b[19].en=1', 'w:0.2', 's', 't:b[19].tim=700', 'w:0.1', 's', 't:b[19].en=0', 'w:0.1',
                          't:get b[19].tim', 's', 't:b[19].dis=200', 't:b[19].en=1', 'w:0.1', 's', 'w:0.25', 's',
                          't:bkcmd=3', 't:b[19].vid=22', 't:get b[19].vid', 't:bkcmd=2', 't:b[19].en=0',
                          't:b[19].loop=0', 't:b[19].dis=100', 't:b[19].en=1', 'w:1.3', 't:get b[19].en',
                          't:get b[19].tim', 's']),
]

# ---- the program's tables (enough for the masks): headers, pages, components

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

    def targets(self, n):
        """Where to tap on page n: the centre of each component with press or release code (touch captures, timers
        and variables aside: they can't be hit), then a point near the top left corner (the page, or what covers it)."""
        o = self.pages_at + 16 * n
        first, count = struct.unpack_from('<HB', self.f, o)
        out = []
        for i in range(1, count):
            r = self.objs_at + 206 * (first + i)
            ev = struct.unpack_from('<6I', self.f, r + 4)
            x, y, w, h = struct.unpack_from('<hhhh', self.f, r + 40)
            if self.f[r] not in (5, 51, 52) and (ev[2] != 0xffffffff or ev[3] != 0xffffffff):
                out.append((i, min(max(x + w // 2, 1), 798), min(max(y + h // 2, 1), 478)))
        return out + [(None, 5, 5)]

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


def compare(emu, sim, masks, diff_png, tolerant=()):
    """Differing pixels (RGB565) outside the masks: count, bounding box; a diff picture if any differ.
    In the `tolerant` rectangles (JPEG pictures, whose decoders round their own way) a pixel counts as equal when each
    RGB565 channel is within 2 levels, and the rectangle as a whole when the mean difference is under 2 (of 255)."""
    w, h, a = read_ppm(emu)
    w2, h2, b = read_ppm(sim)
    if (w, h) != (w2, h2):
        return {'error': 'sizes differ: %dx%d against %dx%d' % (w, h, w2, h2)}
    if a == b:
        return {'pixels': 0, 'box': None}
    tol = bytearray(w * h)
    rb = lambda q, p: (q[p] >> 3, q[p + 1] >> 2, q[p + 2] >> 3) in ((31, 0, 0), (0, 0, 31))
    for x, y, mw, mh in tolerant:
        total, n = 0, 0
        for yy in range(max(y, 0), min(y + mh, h)):
            for xx in range(max(x, 0), min(x + mw, w)):
                p = 3 * (yy * w + xx)
                if rb(a, p) and rb(b, p):
                    # the panel's "Show Picture Error!" cells (red ink on blue) are drawn with a font of our own:
                    # any red or blue pixel matches any other there, so the cells' places are checked, not the glyphs
                    tol[yy * w + xx] = 1
                    continue
                total += sum(abs(a[p + k] - b[p + k]) for k in range(3))
                n += 3
                lv = (abs((a[p] >> 3) - (b[p] >> 3)), abs((a[p + 1] >> 2) - (b[p + 1] >> 2)),
                      abs((a[p + 2] >> 3) - (b[p + 2] >> 3)))
                tol[yy * w + xx] = 1 if max(lv) <= 2 else 0
        if n and total / n >= 2:
            for yy in range(max(y, 0), min(y + mh, h)):
                tol[yy * w + max(x, 0):yy * w + min(x + mw, w)] = bytes(max(0, min(x + mw, w) - max(x, 0)))
    masked = bytearray(w * h)
    for x, y, mw, mh in masks:
        for yy in range(max(y, 0), min(y + mh, h)):
            masked[yy * w + max(x, 0):yy * w + min(x + mw, w)] = b'\x01' * max(0, min(x + mw, w) - max(x, 0))
    n, box, out = 0, None, None
    for i in range(w * h):
        p = 3 * i
        if a[p] >> 3 != b[p] >> 3 or a[p + 1] >> 2 != b[p + 1] >> 2 or a[p + 2] >> 3 != b[p + 2] >> 3:
            if masked[i] or tol[i]:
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
        self.line_port, self.mon_port, self.qmp_port = free_port(), free_port(), free_port()
        cmd = [qemu, '-M', machine, '-display', 'none',
               '-chardev', 'socket,id=line,host=127.0.0.1,port=%d,server=on,wait=off' % self.line_port,
               '-serial', 'chardev:line', '-serial', 'null',
               '-monitor', 'tcp:127.0.0.1:%d,server=on,wait=off' % self.mon_port,
               '-qmp', 'tcp:127.0.0.1:%d,server=on,wait=off' % self.qmp_port]
        self.log = open(os.path.join(out, 'qemu-%s.log' % name), 'wb')
        self.proc = subprocess.Popen(cmd, stdout=self.log, stderr=subprocess.STDOUT)
        self.line = self._connect(self.line_port)
        self.mon = self._connect(self.mon_port)
        self.mon.settimeout(10)
        self._mon_read()
        self.qmpf = self._connect(self.qmp_port).makefile('rwb')
        self.qmpf.readline()
        self.qmp('qmp_capabilities')
        threading.Thread(target=self._reader, daemon=True).start()

    def qmp(self, cmd, args=None):
        self.qmpf.write(json.dumps({'execute': cmd, **({'arguments': args} if args else {})}).encode() + b'\n')
        self.qmpf.flush()
        while True:
            r = json.loads(self.qmpf.readline())
            if 'return' in r or 'error' in r:
                return r

    def touch(self, x, y, down):
        """A finger at screen pixel (x, y), down or up (QEMU's absolute pointer, as a VNC client sends it); with
        down None it only moves (a drag while it is down)."""
        ev = [{'type': 'abs', 'data': {'axis': 'x', 'value': x * 0x7fff // 800}},
              {'type': 'abs', 'data': {'axis': 'y', 'value': y * 0x7fff // 480}}]
        if down is not None:
            ev.append({'type': 'btn', 'data': {'down': down, 'button': 'left'}})
        self.qmp('input-send-event', {'events': ev})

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


def run_steps(panels, steps, out, tag):
    """The steps on every panel together; the bytes each sent back and the screendumps taken."""
    shots = []
    for st in steps:
        k, _, v = st.partition(':')
        for p in panels:
            if k == 't':
                p.send(v.encode('latin-1'))
            elif k == 'h':
                p.line.sendall(bytes.fromhex(v))
            elif k in ('down', 'up', 'tap'):
                x, y = (int(c) for c in v.split(','))
                if k != 'up':
                    p.touch(x, y, True)
        if k == 'tap':
            time.sleep(0.15)
            for p in panels:
                p.touch(x, y, False)
        elif k == 'move':
            x, y = (int(c) for c in v.split(','))
            for p in panels:
                p.touch(x, y, None)
        elif k == 'drag':
            # drag:X0,Y0,X1,Y1,MS[,STEPS[,HOLD]]: down at the start, moves in equal steps over MS milliseconds, up at
            # the end after HOLD milliseconds at rest
            d = [int(c) for c in v.split(',')]
            n = d[5] if len(d) > 5 else max(2, d[4] // 20)
            for p in panels:
                p.touch(d[0], d[1], True)
            for i in range(1, n + 1):
                time.sleep(d[4] / 1000 / n)
                for p in panels:
                    p.touch(d[0] + (d[2] - d[0]) * i // n, d[1] + (d[3] - d[1]) * i // n, None)
            time.sleep(d[6] / 1000 if len(d) > 6 else 0)
            for p in panels:
                p.touch(d[2], d[3], False)
        elif k == 'up':
            for p in panels:
                p.touch(x, y, False)
        elif k == 'w':
            time.sleep(float(v))
        elif k == 's':
            name = '%s-%d%s' % (tag, len(shots), '-jpeg' if v == 'jpeg' else '')
            for p in panels:
                p.shot(os.path.join(out, '%s-%s.ppm' % (p.name, name)))
            shots.append(name)
        if k in ('t', 'h'):
            time.sleep(0.02)
    return {p.name: p.take().hex() for p in panels}, shots


def replay(panels, prog, a, report):
    """A captured session played into the panels; screens every --every seconds; replies compared at the end."""
    opener = gzip.open if a.replay.endswith('.gz') else open
    chunks = []
    for line in opener(a.replay, 'rt'):
        f = line.split()
        if len(f) == 3 and f[1] == '>':
            chunks.append((float(f[0]), bytes.fromhex(f[2])))
    t0, w0, shots, sent, page, prev, masks = chunks[0][0], time.time(), [], b'', None, None, {}
    c0 = cpu_seconds(panels[0].proc.pid)
    for at, data in chunks:
        if at - t0 > a.until:
            break
        while at - t0 >= a.every * (len(shots) + 1):
            name = 'replay%03d' % (len(shots) + 1)
            time.sleep(max(0, a.every * (len(shots) + 1) - (time.time() - w0)) + a.settle)
            w0 += a.settle                       # the line rests while the panels catch up; the log's times shift
            for p in panels:
                p.shot(os.path.join(a.out, '%s-%s.ppm' % (p.name, name)))
            masks[name] = prog.masks(page, prev) if page is not None else []
            shots.append(name)
        d = (at - t0) - (time.time() - w0)
        if d > 0:
            time.sleep(d)
        for p in panels:
            p.line.sendall(data)
        sent += data
        for m in re.finditer(rb'(?:^|\xff)page (\d+)\xff', sent):
            n = int(m.group(1))
            if n < prog.npages and n != page:
                prev = prog.masks(page, prev) if page is not None else None
                page = n
        sent = sent[-64:]
    for p in panels:
        p.line.sendall(b'\xff\xff\xff')
    time.sleep(3)
    out = {'seconds': round(time.time() - w0, 1), 'shots': len(shots)}
    c1 = cpu_seconds(panels[0].proc.pid)
    if c0 is not None and c1 is not None:
        out['sim_cpu_pct'] = round(100 * (c1 - c0) / (time.time() - w0), 2)
    replies = {p.name: p.take() for p in panels}
    for p, b in replies.items():
        open(os.path.join(a.out, 'replay-replies-%s.bin' % p), 'wb').write(b)
    out['replies_len'] = {p: len(b) for p, b in replies.items()}
    if len(panels) > 1:
        e, s_ = replies['emu'], replies['sim']
        out['replies_equal'] = e == s_
        # the external pictures' 06 replies come at redraws, whose number depends on how fast the emulated panel draws
        # (a busy host merges them): compared apart
        strip = lambda b: b.replace(b'\x06\xff\xff\xff', b'')
        out['replies_equal_06_aside'] = strip(e) == strip(s_)
        out['replies_06'] = {p: b.count(b'\x06\xff\xff\xff') for p, b in replies.items()}
        out['first_difference'] = next((i for i in range(min(len(e), len(s_))) if e[i] != s_[i]), None
                                       if len(e) == len(s_) else min(len(e), len(s_)))
        out['screens'] = {n: compare(os.path.join(a.out, 'emu-%s.ppm' % n), os.path.join(a.out, 'sim-%s.ppm' % n),
                                     masks[n], os.path.join(a.out, 'diff-%s.png' % n)) for n in shots}
        out['screens_differing'] = [n for n, c in out['screens'].items() if c.get('pixels')]
    print('replay:', {k: v for k, v in out.items() if k != 'screens'}, flush=True)
    return out


def tap_tour(panels, prog, a):
    """Taps on every page reached from the start pages (pages reached by a tap are added): for each target, `page N`,
    a press held while the panel is screendumped (the pressed look), the release, a screendump, `sendme`."""
    todo, seen, out = list(page_list(a.taps, prog.npages)), set(), []
    seen.update(todo)
    shown = lambda b: [b[i + 1] for i in range(len(b) - 4) if b[i] == 0x66 and b[i + 2:i + 5] == b'\xff\xff\xff']
    while todo and len(out) < a.max_taps:
        n = todo.pop(0)
        for cid, x, y in prog.targets(n):
            if len(out) >= a.max_taps:
                break
            tag = 'tap%d' % len(out)
            steps = ['t:page %d' % n, 'w:1.2', 'down:%d,%d' % (x, y), 'w:0.4', 't:sendme', 'w:0.15', 's',
                     'up:%d,%d' % (x, y), 'w:1.2', 't:sendme', 'w:0.15', 's']
            replies, shots = run_steps(panels, steps, a.out, tag)
            entry = {'page': n, 'id': cid, 'at': [x, y], 'replies': replies}
            pages = shown(bytes.fromhex(replies['sim']))
            for q in pages:
                if q not in seen and q < prog.npages:
                    seen.add(q)
                    todo.append(q)
            if len(panels) > 1:
                entry['replies_equal'] = replies['emu'] == replies['sim']
                mask0 = prog.masks(n, None)
                entry['screens'] = {}
                for k, name in enumerate(shots):
                    q = pages[k] if k < len(pages) else n
                    entry['screens'][name] = compare(os.path.join(a.out, 'emu-%s.ppm' % name),
                                                     os.path.join(a.out, 'sim-%s.ppm' % name),
                                                     prog.masks(q, mask0) if q != n else mask0,
                                                     os.path.join(a.out, 'diff-%s.png' % name))
                bad = [nm for nm, c in entry['screens'].items() if c.get('pixels')]
                print('%-7s page %3d id %-4s at %3d,%3d: replies %s%s' % (
                    tag, n, cid, x, y, 'equal' if entry['replies_equal'] else
                    'DIFFER emu %s sim %s' % (replies['emu'], replies['sim']), ', screens differ: %s' % bad if bad else ''),
                    flush=True)
                for nm in shots:                 # keep the pictures of differences only
                    if nm not in bad:
                        for p in panels:
                            os.unlink(os.path.join(a.out, '%s-%s.ppm' % (p.name, nm)))
            out.append(entry)
    return {'taps': out, 'pages': sorted(seen)}


def download(panels, a):
    """A program download into each panel as QIDI's uploader does it: `whmi-wri SIZE,921600,0`, the panel's 05, then
    4096-byte blocks, each sent once the 05 for the one before has come. Each panel at its own pace (in threads);
    then the start-up bytes of the new program and the screen of page 3."""
    data = open(a.download, 'rb').read()
    out = {}

    def wait_ack(p, n, timeout):
        end = time.time() + timeout
        while time.time() < end:
            if len(p.peek()) >= n:
                return p.take()
            time.sleep(0.0005)
        return p.take()

    def one(p):
        r = {'blocks': 0, 'bad': []}
        p.take()
        t0 = time.time()
        p.send('whmi-wri %d,921600,0' % len(data))
        got = wait_ack(p, 1, 10)
        r['first'] = got.hex()
        r['first_s'] = round(time.time() - t0, 3)
        if got != b'\x05':
            out[p.name] = r
            return
        for k in range(0, len(data), 4096):
            p.line.sendall(data[k:k + 4096])
            got = wait_ack(p, 1, 10)
            r['blocks'] += 1
            if got != b'\x05':
                r['bad'].append((k // 4096, got.hex()))
                break
        r['seconds'] = round(time.time() - t0, 1)
        out[p.name] = r

    th = [threading.Thread(target=one, args=(p,)) for p in panels]
    for t in th:
        t.start()
    for t in th:
        t.join()
    res = {'size': len(data), 'blocks_expected': (len(data) + 4095) // 4096, 'panels': out}
    try:
        res['start'] = wait_start(panels, 40)
    except RuntimeError as e:
        res['start'] = str(e)
    for p in panels:
        p.send('page 3')
    time.sleep(2.0)
    for p in panels:
        p.shot(os.path.join(a.out, '%s-dl-p3.ppm' % p.name))
    res['after'] = {p.name: p.take().hex() for p in panels}
    if len(panels) > 1:
        res['screen'] = compare(os.path.join(a.out, 'emu-dl-p3.ppm'), os.path.join(a.out, 'sim-dl-p3.ppm'), [],
                                os.path.join(a.out, 'diff-dl-p3.png'))
    for k, v in sorted(res.items()):
        print('download %s: %s' % (k, v), flush=True)
    return res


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
    ap.add_argument('--suite', action='store_true', help='one reply test per instruction (instead of the tour)')
    ap.add_argument('--jpegs', metavar='DIR', help='--suite: JPEG files to send as thumbnails (twfile), shown on page 4 '
                    'and compared with a tolerance')
    ap.add_argument('--replay', metavar='LOG', help='a captured line log ("T > HEX" lines, board to panel; .gz too) '
                    'played into both panels at its own pace, instead of the tour')
    ap.add_argument('--taps', metavar='PAGES', help='a tap tour instead of the page tour: every component with touch '
                    'code on these pages and on the pages the taps lead to, pressed look and result compared')
    ap.add_argument('--max-taps', type=int, default=100000)
    ap.add_argument('--download', metavar='TFT', help='a program download (whmi-wri) of this file into the panels '
                    'instead of the tour; then their flash files are compared with it')
    ap.add_argument('--only', metavar='WORDS', help='--suite: only the tests whose names contain one of these '
                    '(comma-separated)')
    ap.add_argument('--every', type=float, default=10.0, help='--replay: seconds between screendumps')
    ap.add_argument('--until', type=float, default=1e9, help='--replay: seconds of the log to play')
    ap.add_argument('--settle', type=float, default=0.6, help='--replay: the line rests this long before each '
                    'screendump, so that a slower panel has drawn what it was sent')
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
        if a.suite:
            pages = []
            tests = list(SUITE) + [colpic_test()]
            if a.jpegs:
                tests += thumbnail_tests(a.jpegs, 4)
            if a.only:
                tests = [t for t in tests if any(w in t[0] for w in a.only.split(','))]
            jpeg_rects = [(x, y, w, h) for ty, x, y, w, h in prog.page(4)[0] if ty == 60]
            for k, (name, steps) in enumerate(tests):
                replies, shots = run_steps(panels, steps, a.out, 'suite%d' % k)
                entry = {'test': name, 'replies': replies}
                if not a.sim_only:
                    entry['replies_equal'] = replies['emu'] == replies['sim']
                    entry['screens'] = {n: compare(os.path.join(a.out, 'emu-%s.ppm' % n),
                                                   os.path.join(a.out, 'sim-%s.ppm' % n), [],
                                                   os.path.join(a.out, 'diff-%s.png' % n),
                                                   jpeg_rects if n.endswith('-jpeg') else ()) for n in shots}
                    bad = [n for n, c in entry['screens'].items() if c.get('pixels')]
                    print('%-20s replies %s%s' % (name, 'equal' if entry['replies_equal'] else
                                                  'DIFFER emu %s sim %s' % (replies['emu'], replies['sim']),
                                                  ', screens differ: %s' % bad if bad else ''), flush=True)
                report.setdefault('suite', []).append(entry)
        if a.taps:
            pages = []
            report['tap_tour'] = tap_tour(panels, prog, a)
        if a.replay:
            pages = []
            report['replay'] = replay(panels, prog, a, report)
        if a.download:
            pages = []
            report['download'] = download(panels, a)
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
    if a.download:
        data = open(a.download, 'rb').read()
        for p in panels:
            with open(os.path.join(a.out, 'flash-%s.bin' % p.name), 'rb') as f:
                f.seek(0x160000)
                same = f.read(len(data)) == data
            report['download']['flash_%s' % p.name] = same
            print('download: %s flash holds the program: %s' % (p.name, same), flush=True)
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
    r = report.get('replay')
    if r and 'replies_equal' in r:
        lines.append('replay: %s s, %d screens, differing %s; replies %s (%s bytes); with the 06 replies aside: %s '
                     '(06: %s)' % (r['seconds'], r['shots'], r['screens_differing'], 'equal' if r['replies_equal'] else
                                   'DIFFER from byte %s' % r['first_difference'], r['replies_len'],
                                   'equal' if r['replies_equal_06_aside'] else 'DIFFER', r['replies_06']))
        if r['screens_differing'] or not r['replies_equal_06_aside']:
            ok = False
    for e in report.get('suite', []):
        if 'replies_equal' in e:
            bad = [n for n, c in e['screens'].items() if c.get('pixels')]
            lines.append('test %-20s replies %s, screens %s' % (e['test'], 'equal' if e['replies_equal'] else 'DIFFER',
                                                              'differ %s' % bad if bad else 'equal'))
            if (bad or not e['replies_equal']) and not e['test'].endswith('(timing)'):
                ok = False
    tt = report.get('tap_tour')
    if tt and len(panels) > 1:
        bad_r = [e for e in tt['taps'] if not e['replies_equal']]
        bad_s = [e for e in tt['taps'] if any(c.get('pixels') for c in e['screens'].values())]
        lines.append('tap tour: %d taps on %d pages %s; replies differ: %d, screens differ: %d' % (
            len(tt['taps']), len(tt['pages']), tt['pages'], len(bad_r), len(bad_s)))
        for e in bad_r + [e for e in bad_s if e not in bad_r]:
            lines.append('  page %d id %s at %s: replies %s, screens %s' % (
                e['page'], e['id'], e['at'], 'equal' if e['replies_equal'] else 'emu %s sim %s' % (
                    e['replies']['emu'], e['replies']['sim']), {k: c for k, c in e['screens'].items() if c.get('pixels')}))
        if bad_r or bad_s:
            ok = False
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
