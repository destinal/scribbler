##
## This file is part of scribbler: a decoder for libsigrokdecode (PulseView, sigrok-cli).
##
## This program is free software; you can redistribute it and/or modify
## it under the terms of the GNU General Public License as published by
## the Free Software Foundation; either version 2 of the License, or
## (at your option) any later version.
##

import json
import zlib
import sigrokdecode as srd

MESSAGE_MIN = 5
MESSAGE_MAX = 64
MESSAGE_DEST = 0x10
MESSAGE_SYNC = 0x7E

# the two messages every Klipper firmware has, before its dictionary is known
BASE_FORMATS = {
    0: 'identify_response offset=%u data=%.*s',
    1: 'identify offset=%u count=%c',
}

def crc16(data):
    crc = 0xFFFF
    for b in data:
        b ^= crc & 0xFF
        b ^= (b & 0x0F) << 4
        crc = ((b << 8) | (crc >> 8)) ^ (b >> 4) ^ (b << 3)
        crc &= 0xFFFF
    return crc

def parse_int(data, pos):
    '''Klipper's variable-length integer at data[pos]: (value, next position), or None.'''
    if pos >= len(data):
        return None
    c = data[pos]
    pos += 1
    v = c & 0x7F
    if (c & 0x60) == 0x60:
        v |= -0x20
    while c & 0x80:
        if pos >= len(data):
            return None
        c = data[pos]
        pos += 1
        v = (v << 7) | (c & 0x7F)
    return v, pos

class Format:
    def __init__(self, text):
        self.text = text
        parts = text.split()
        self.name = parts[0] if parts else ''
        self.output = '=' not in text and '%' in text
        if self.output:
            self.args = [('', 'printf')] * text.count('%')
        else:
            self.args = [tuple(p.split('=', 1)) for p in parts[1:] if '=' in p]

class Dictionary:
    def __init__(self, d=None):
        d = d or {}
        self.formats = {i: Format(t) for i, t in BASE_FORMATS.items()}
        for group in ('commands', 'responses', 'output'):
            for text, mid in (d.get(group) or {}).items():
                self.formats[mid] = Format(text)
        self.enums = {}
        for name, values in (d.get('enumerations') or {}).items():
            table = {}
            for key, v in values.items():
                if isinstance(v, list) and len(v) == 2:
                    digits = len(key) - len(key.rstrip('0123456789'))
                    stem, first = key[:len(key) - digits], key[len(key) - digits:]
                    if not first:
                        continue
                    for k in range(v[1]):
                        table[v[0] + k] = '%s%d' % (stem, int(first) + k)
                elif isinstance(v, int):
                    table[v] = key
            self.enums[name] = table
        self.known = bool(d)

    def decode(self, payload):
        '''The messages of a block: [(name, fields, text)]; an undecodable rest as ('?', ...).'''
        out = []
        pos = 0
        while pos < len(payload):
            r = parse_int(payload, pos)
            if r is None:
                out.append(('?', {}, '? cut short'))
                break
            mid, pos = r
            f = self.formats.get(mid)
            if f is None:
                out.append(('?', {'id': mid}, '?id=%d %s' % (mid, bytes(payload[pos:]).hex())))
                break
            fields = {}
            texts = []
            bad = False
            for i, (arg, typ) in enumerate(f.args):
                if typ in ('%*s', '%.*s'):
                    if pos >= len(payload):
                        bad = True
                        break
                    n = payload[pos]
                    s = bytes(payload[pos + 1:pos + 1 + n])
                    pos += 1 + n
                    fields[arg] = s
                    texts.append('%s=%s' % (arg, s.hex()))
                    continue
                r = parse_int(payload, pos)
                if r is None:
                    bad = True
                    break
                v, pos = r
                if typ == '%u':
                    v &= 0xFFFFFFFF
                elif typ in ('%hu', '%c'):
                    v &= 0xFFFF if typ == '%hu' else 0xFF
                fields[arg or str(i)] = v
                name = self.enums.get(arg, {}).get(v) if arg else None
                texts.append('%s=%s' % (arg, name if name is not None else v) if arg else str(v))
            if bad:
                out.append((f.name, fields, '%s ? cut short' % f.name))
                break
            if f.output:
                out.append(('output', fields, 'output: %s <- %s' % (f.text, ' '.join(texts))))
            else:
                out.append((f.name, fields, ' '.join([f.name] + texts)))
        return out

class Direction:
    '''One way of the line: bytes into blocks, as Klipper's serialqueue does it.'''
    def __init__(self, to_mcu):
        self.to_mcu = to_mcu
        self.buf = []           # (byte, ss, es)
        self.need_sync = False
        self.next_seq = None

    def push(self, b, ss, es):
        '''A byte: the blocks and errors it completes: [('block', ss, es, seq, payload) | ('error', ss, es, text)].'''
        out = []
        if self.need_sync:
            if b == MESSAGE_SYNC:
                self.need_sync = False
            out.append(('skip', ss, es, b))
            return out
        self.buf.append((b, ss, es))
        while self.buf:
            n = self.buf[0][0]
            if n < MESSAGE_MIN or n > MESSAGE_MAX:
                out.append(self.resync('bad length %d' % n))
                continue
            if len(self.buf) < n:
                break
            blk = [x[0] for x in self.buf[:n]]
            if (blk[1] & 0xF0) != MESSAGE_DEST:
                out.append(self.resync('bad sequence byte 0x%02x' % blk[1]))
                continue
            if blk[-1] != MESSAGE_SYNC:
                out.append(self.resync('no sync byte at the end'))
                continue
            crc = crc16(blk[:-3])
            if (blk[-3] << 8 | blk[-2]) != crc:
                out.append(self.resync('bad check sum'))
                continue
            ss0, es1 = self.buf[0][1], self.buf[n - 1][2]
            del self.buf[:n]
            out.append(('block', ss0, es1, blk[1] & 0x0F, blk[2:-3]))
        return out

    def resync(self, why):
        ss, es = self.buf[0][1], self.buf[-1][2]
        sync_at = None
        for i, (b, _, _) in enumerate(self.buf):
            if b == MESSAGE_SYNC:
                sync_at = i
                break
        if sync_at is None:
            self.buf = []
            self.need_sync = True
        else:
            es = self.buf[sync_at][2]
            del self.buf[:sync_at + 1]
        self.next_seq = None
        return ('error', ss, es, why + ': bytes skipped to the next sync')

class Decoder(srd.Decoder):
    api_version = 3
    id = 'klipper'
    name = 'Klipper'
    longname = "Klipper's MCU protocol"
    desc = "Klipper's host <-> microcontroller message blocks and messages."
    license = 'gplv2+'
    inputs = ['uart']
    outputs = ['klipper']
    tags = ['Embedded/industrial']
    options = (
        {'id': 'dictionary', 'desc': 'Dictionary file (JSON; empty: learnt from identify)', 'default': ''},
        {'id': 'host_side', 'desc': "Klipper's host sends on the UART's", 'default': 'RX', 'values': ('RX', 'TX')},
    )
    annotations = (
        ('block-host', 'Block from the host'),
        ('block-mcu', 'Block from the MCU'),
        ('msg-host', 'Message from the host'),
        ('msg-mcu', 'Message from the MCU'),
        ('error', 'Error'),
        ('dict', 'Dictionary'),
    )
    annotation_rows = (
        ('blocks-host', 'Blocks to MCU', (0,)),
        ('msgs-host', 'Messages to MCU', (2,)),
        ('blocks-mcu', 'Blocks from MCU', (1,)),
        ('msgs-mcu', 'Messages from MCU', (3,)),
        ('errors', 'Errors', (4, 5)),
    )

    def __init__(self):
        self.reset()

    def reset(self):
        self.dirs = {}
        self.dictionary = Dictionary()
        self.identify = {}
        self.out_ann = self.out_python = None

    def start(self):
        self.out_ann = self.register(srd.OUTPUT_ANN)
        self.out_python = self.register(srd.OUTPUT_PYTHON)
        path = self.options['dictionary']
        if path:
            try:
                with open(path) as f:
                    self.dictionary = Dictionary(json.load(f))
            except (OSError, ValueError) as e:
                self.dictionary = Dictionary()
                self.dict_error = 'dictionary %s: %s' % (path, e)
        host_rx = self.options['host_side'] == 'RX'
        # the UART decoder's direction: 0 RX, 1 TX
        self.dirs = {0: Direction(host_rx), 1: Direction(not host_rx)}

    def learn(self, ss, es, fields):
        data = fields.get('data', b'')
        if data:
            self.identify[fields.get('offset', 0)] = data
            return
        blob = b''
        for off in sorted(self.identify):
            if off == len(blob):
                blob += self.identify[off]
        try:
            d = json.loads(zlib.decompress(blob))
        except (zlib.error, ValueError):
            self.put(ss, es, self.out_ann, [5, ['dictionary from identify could not be read', 'no dictionary']])
            return
        if not self.dictionary.known:
            self.dictionary = Dictionary(d)
            self.put(ss, es, self.out_ann, [5, ['dictionary learnt from identify: %s' % d.get('version', '?'), 'dictionary']])

    def decode(self, ss, es, data):
        ptype, rxtx, pdata = data
        if ptype != 'DATA' or rxtx not in self.dirs:
            return
        d = self.dirs[rxtx]
        value = pdata[0] if isinstance(pdata, (tuple, list)) else pdata
        for ev in d.push(value, ss, es):
            if ev[0] == 'error':
                self.put(ev[1], ev[2], self.out_ann, [4, [ev[3], 'error']])
            elif ev[0] == 'block':
                self.block(d, *ev[1:])

    def block(self, d, ss, es, seq, payload):
        row_b, row_m = (0, 2) if d.to_mcu else (1, 3)
        if not payload:
            self.put(ss, es, self.out_ann, [row_b, ['ack seq=%d' % seq, 'ack', 'A']])
        else:
            self.put(ss, es, self.out_ann, [row_b, ['block seq=%d, %d bytes' % (seq, len(payload)), 'seq=%d' % seq, 'B']])
        if d.to_mcu and d.next_seq is not None and seq != d.next_seq:
            self.put(ss, es, self.out_ann, [4, ['sequence %d where %d was next (a retransmission?)' % (seq, d.next_seq), 'seq']])
        d.next_seq = (seq + 1) & 0x0F
        for name, fields, text in self.dictionary.decode(payload):
            self.put(ss, es, self.out_ann, [row_m, [text, name]])
            self.put(ss, es, self.out_python, ['MESSAGE', name, fields])
            if name == 'identify_response' and not d.to_mcu:
                self.learn(ss, es, fields)
