#!/usr/bin/env python3
"""Tests of the Klipper decoder for PulseView (tools/sigrok/klipper) without sigrok installed: a
stand-in `sigrokdecode` module feeds it what sigrok's UART decoder would ('DATA', rxtx, (byte, bits))
and keeps what it puts out.

    python3 -I tools/sigrok/test_klipper.py
"""
import importlib.util, json, os, sys, tempfile, types, unittest, zlib

HERE = os.path.dirname(os.path.abspath(__file__))

fake = types.ModuleType('sigrokdecode')
fake.OUTPUT_ANN, fake.OUTPUT_PYTHON = 'ann', 'python'
class _Base:
    def register(self, kind):
        return kind
    def put(self, ss, es, out, data):
        self.got.append((ss, es, out, data))
fake.Decoder = _Base
sys.modules['sigrokdecode'] = fake

spec = importlib.util.spec_from_file_location('klipper_pd', os.path.join(HERE, 'klipper', 'pd.py'))
pd = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pd)

def vlq(v):
    out = []
    if v >= 0xc000000 or v < -0x4000000: out.append((v >> 28) & 0x7f | 0x80)
    if v >= 0x180000 or v < -0x80000: out.append((v >> 21) & 0x7f | 0x80)
    if v >= 0x3000 or v < -0x1000: out.append((v >> 14) & 0x7f | 0x80)
    if v >= 0x60 or v < -0x20: out.append((v >> 7) & 0x7f | 0x80)
    out.append(v & 0x7f)
    return out

def frame(seq, payload):
    b = [len(payload) + 5, 0x10 | (seq & 0x0f)] + list(payload)
    c = pd.crc16(b)
    return b + [c >> 8, c & 0xff, 0x7e]

DICT = {
    'version': 'v-test',
    'commands': {'get_clock': 5, 'endstop_home oid=%c clock=%u sample_ticks=%u sample_count=%c rest_ticks=%u pin_value=%c trsync_oid=%c trigger_reason=%c': 7,
                 'config_digital_out oid=%c pin=%u value=%c default_value=%c max_duration=%u': 8},
    'responses': {'clock clock=%u': 6, 'shutdown clock=%u static_string_id=%hu': 9},
    'output': {'hello %u': 10},
    'enumerations': {'pin': {'PA0': [0, 16], 'PB0': [16, 16]}, 'static_string_id': {'Timer too close': 3}},
    'config': {'CLOCK_FREQ': 72000000, 'SERIAL_BAUD': 230400},
}

def feed(dec, rxtx, data, t=0):
    for i, b in enumerate(data):
        dec.decode(t + i * 10, t + i * 10 + 10, ['DATA', rxtx, (b, [])])
    return t + len(data) * 10

def new(dictionary=''):
    dec = pd.Decoder()
    dec.got = []
    dec.options = {'dictionary': dictionary, 'host_side': 'RX'}
    dec.start()
    return dec

def texts(dec, row):
    return [d[1][0] for (_, _, out, d) in dec.got if out == 'ann' and d[0] == row]

class T(unittest.TestCase):
    def test_a_block_with_a_dictionary_file(self):
        path = os.path.join(tempfile.gettempdir(), 'klipper-dict-test-%d.json' % os.getpid())
        with open(path, 'w') as f:
            json.dump(DICT, f)
        try:
            dec = new(path)
        finally:
            os.unlink(path)
        feed(dec, 0, frame(1, [8] + vlq(3) + vlq(17) + vlq(0) + vlq(0) + vlq(0)))
        feed(dec, 1, frame(2, [6] + vlq(123456789)))
        self.assertEqual(texts(dec, 2), ['config_digital_out oid=3 pin=PB1 value=0 default_value=0 max_duration=0'])
        self.assertEqual(texts(dec, 3), ['clock clock=123456789'])
        py = [d for (_, _, out, d) in dec.got if out == 'python']
        self.assertEqual(py[1], ['MESSAGE', 'clock', {'clock': 123456789}])

    def test_a_bad_check_sum_is_an_error_and_the_next_block_is_found(self):
        dec = new()
        bad = frame(1, [5])
        bad[2] ^= 1
        t = feed(dec, 0, bad)
        feed(dec, 0, frame(2, [5]), t)
        self.assertTrue(any('bad check sum' in x for x in texts(dec, 4)))
        self.assertEqual(texts(dec, 0), ['block seq=2, 1 bytes'])

    def test_resync_after_noise(self):
        dec = new()
        t = feed(dec, 0, [0x02, 0x33, 0x7e])        # noise: a bad length, skipped to the sync
        feed(dec, 0, frame(3, []), t)
        self.assertEqual(texts(dec, 0), ['ack seq=3'])
        self.assertEqual(len(texts(dec, 4)), 1)

    def test_a_sequence_gap_is_said(self):
        dec = new()
        t = feed(dec, 0, frame(1, []))
        feed(dec, 0, frame(5, []), t)
        self.assertTrue(any('sequence 5 where 2 was next' in x for x in texts(dec, 4)))

    def test_the_dictionary_is_learnt_from_identify(self):
        dec = new()
        z = zlib.compress(json.dumps(DICT).encode())
        t = 0
        for off in list(range(0, len(z), 40)) + [len(z)]:
            piece = list(z[off:off + 40])          # (the last one empty: the end)
            t = feed(dec, 1, frame(off // 40, [0] + vlq(off) + [len(piece)] + piece), t)
        t = feed(dec, 1, frame(7, [9] + vlq(1000) + vlq(3)), t)
        t = feed(dec, 1, frame(8, [10] + vlq(42)), t)
        self.assertTrue(any('learnt from identify: v-test' in x for x in texts(dec, 5)))
        self.assertEqual(texts(dec, 3)[-2:], ['shutdown clock=1000 static_string_id=Timer too close', 'output: hello %u <- 42'])

if __name__ == '__main__':
    unittest.main()
