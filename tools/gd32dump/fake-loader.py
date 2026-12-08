# Test gd32dump without hardware: a fake Creality GD32 loader on a pseudo-terminal.
# It answers like the real loader, merges uploads into the page as the real one does, and
# once the dumper is started streams its flash image fast. A 0x75 while streaming counts
# as a reset back to the loader. Linux and macOS (needs a pty).
# usage: fake-loader.py FLASH.bin   (prints the pty's path on its first line)
import os, pty, sys, time, select, termios, tty
img = bytearray(open(sys.argv[1],'rb').read())
m, s = pty.openpty(); tty.setraw(s); name = os.ttyname(s)
print(name, flush=True)
def rd(n, t=2.0):
    b=b''; end=time.time()+t
    while len(b)<n and time.time()<end:
        r,_,_=select.select([m],[],[],0.05)
        if r: b+=os.read(m,n-len(b))
    return b
def send(b): os.write(m,b)
ck=lambda b:(~sum(b))&0xff
ver=bytes(img[0x2f80:0x2f8c])+b'-'+bytes(img[0x3200:0x320c])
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
        if c==0: send(ver+bytes([ck(ver)]))
        elif c==3: send(b'\x02\xfd')
        elif c==1:
            send(b'\x75\x8a'); l=rd(5); n=int.from_bytes(l[:4],'little'); send(b'\x75\x8a')
            d=rd(n+1); assert ck(d[:n])==d[n], "bad check"
            img[0x3000:0x3000+n-(n&1)]=d[:n-(n&1)]; send(b'\x20\xdf')
        elif c==2:
            if img[0x3204]!=0x5f or img[0x3208]!=0x5f: send(b'\x1f\xe0'); continue
            send(b'\x75\x8a'); time.sleep(0.3)
            if img[0x3004:0x300a]==b'\x09\x30\x00\x08\x72\xb6':   # gd32dump's dumper
                state='stream'
            else: state='app'
    elif state=='stream':
        i=0
        while True:
            r,_,_=select.select([m],[m],[],1)
            if m in r:
                b=os.read(m,64)
                if b'\x75' in b: send(b'\x75'); state='cmd'; break
            chunk=bytes(img[i:i+256]); os.write(m,chunk); i=(i+256)%len(img)
    elif state=='app':
        print("app started; image now", "STOCK" if bytes(img)==open(sys.argv[1],'rb').read() else "MODIFIED", flush=True); break
