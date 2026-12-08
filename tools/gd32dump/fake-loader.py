# Test gd32dump without hardware: a fake Creality GD32 loader on a pseudo-terminal.
# It answers like the real loader and merges uploads into the flash as the real one does.
# Once gd32dump's dumper is started it "runs" it: it reads the dumper's patched USART base,
# register layout and flash-size source, and streams what that dumper would send on this
# chip. Wrong USART or layout: nothing. A size past the end of flash: one copy, then a
# fault (silence). A 0x75 while streaming counts as a reset: silence until the next 0x75.
# Linux and macOS (needs a pty).
# usage: fake-loader.py FLASH.bin [--style f1|e23] [--usart ADDR] [--size-reg KIB]
#   --style     the chip's USART layout (f1: GD32F30x, e23: GD32E23x); default f1
#   --usart     the USART the loader talks on; default 0x40004400
#   --size-reg  what the chip's 0x1FFFF7E0 holds; default the image's size
# Prints the pty's path on its first line; "STOCK" or "MODIFIED" when the app starts.
import os, pty, sys, time, select, tty, struct
args = sys.argv[1:]; path = args.pop(0); opt = dict(zip(args[::2], args[1::2]))
orig = open(path,'rb').read(); img = bytearray(orig)
style = opt.get('--style','f1'); usart = int(opt.get('--usart','0x40004400'),0)
size_reg = int(opt.get('--size-reg', str(len(img)//1024)),0)
m, s = pty.openpty(); tty.setraw(s); print(os.ttyname(s), flush=True)
def rd(n, t=2.0):
    b=b''; end=time.time()+t
    while len(b)<n and time.time()<end:
        r,_,_=select.select([m],[],[],0.05)
        if r:
            try: b+=os.read(m,n-len(b))
            except OSError: sys.exit(0)      # gd32dump closed the port
    return b
def send(b):
    try: os.write(m,b)
    except OSError: sys.exit(0)
ck = lambda b: (~sum(b))&0xff
def dumper_output():
    """bytes the uploaded dumper would stream, and whether it keeps repeating"""
    h = lambda o: struct.unpack_from('<H',img,0x3000+o)[0]
    w = lambda o: struct.unpack_from('<I',img,0x3000+o)[0]
    want = {'f1':(0x6803,0x6042),'e23':(0x69c3,0x6282)}[style]
    if w(0x30)!=usart or (h(0x24),h(0x2a))!=want: return b'', False
    kib = w(0x34) if h(0x0e)==0x46c0 else size_reg
    n = kib*1024
    if n > len(img): return bytes(img), False    # reads past the end of flash: faults
    return bytes(img[:n]), True
state='pre'
while True:
    if state=='pre':
        b=rd(1,60)
        if not b: break
        if b==b'\x75': send(b'\x75'); state='cmd'
    elif state=='cmd':
        b=rd(2,60)
        if len(b)<2: break
        c=b[0]
        if c==0:
            ver=bytes(img[0x2f80:0x2f8c])+b'-'+bytes(img[0x3200:0x320c]); send(ver+bytes([ck(ver)]))
        elif c==3: send(b'\x02\xfd' if len(img)>65536 else b'\x01\xfe')
        elif c==1:
            send(b'\x75\x8a'); l=rd(5); n=int.from_bytes(l[:4],'little'); send(b'\x75\x8a')
            d=rd(n+1); assert ck(d[:n])==d[n], "bad check"
            img[0x3000:0x3000+n-(n&1)]=d[:n-(n&1)]; send(b'\x20\xdf')
        elif c==2:
            if img[0x3204]!=0x5f or img[0x3208]!=0x5f: send(b'\x1f\xe0'); continue
            send(b'\x75\x8a'); time.sleep(0.3)
            state = 'stream' if img[0x3004:0x300a]==b'\x09\x30\x00\x08\x72\xb6' else 'app'
    elif state=='stream':
        out, repeat = dumper_output(); i=0
        while True:
            r,_,_=select.select([m],[],[],0 if out else 1)
            if m in r and b'\x75' in rd(64,0.01): state='pre'; break   # a "reset": silent until the next 0x75
            if not out: continue
            send(out[i:i+256]); i+=256
            if i>=len(out):
                if repeat: i=0
                else: out=b''                   # faulted: silent until reset
    elif state=='app':
        print("app started; image now", "STOCK" if bytes(img)==orig else "MODIFIED", flush=True); break
