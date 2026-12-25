#!/usr/bin/env python3
"""A made-up USB keyboard with its volume keys on a second interface, for
QEMU's usb-redir (which QEMU's own usb-kbd can't be): tests usb.cpp's MEDIA.

  kbd.py SOCKET array|bitmap COMMANDS...

  -chardev socket,id=r,path=SOCKET,server=on,wait=off -device usb-redir,chardev=r

COMMANDS, in turn once the keyboard is set up: @N wait N seconds, up / down /
mute (press and release), hold:KEY:SECONDS, a (types an A on the boot
interface), unplug, plug.
"""
import socket, struct, sys, time, threading

BOOT = bytes.fromhex('05010906a101050719e029e71500250175019508810295017508810395067508150025650507190029658100c0')
# As Logitech's K120 and most: a report ID and an array of consumer usages,
# after a system control collection with an ID of its own.
ARRAY = bytes.fromhex('05010980a101850219012903150125037502950181007506950181 03c0'.replace(' ', '')
                      + '050c0901a10185031501268c0219012a8c02751095018100c0')
# As many mechanical ones: a bit a key, padding, and an NKRO bitmap beside it
BITMAP = bytes.fromhex('050c0901a101850115002501750109b509b609b709cd09e209e909ea0923950881020a83010a8a010a92010a94010a21021a23022a25029508810 2c0'.replace(' ', '')
                       + '05010906a1018506050719e029e71500250175019508810219002967956881 02c0'.replace(' ', ''))

kind = sys.argv[2]
RD = ARRAY if kind == 'array' else BITMAP
def rep(key):                       # key: None, 'mute', 'up', 'down'
    if kind == 'array': return struct.pack('<BH', 3, {None: 0, 'mute': 0xE2, 'up': 0xE9, 'down': 0xEA}[key])
    return bytes([1, {None: 0, 'mute': 16, 'up': 32, 'down': 64}[key], 0])

DEV = struct.pack('<BBHBBBBHHHBBBB', 18, 1, 0x110, 0, 0, 0, 8, 0x046d, 0xc31c, 0x6400, 1, 2, 0, 1)
def iface(n, sub, proto, rd, ep, mps):
    return (struct.pack('<9B', 9, 4, n, 0, 1, 3, sub, proto, 0) + struct.pack('<BBHBBBH', 9, 0x21, 0x110, 0, 1, 0x22, len(rd))
            + struct.pack('<BBBBHB', 7, 5, ep, 3, mps, 10))
body = iface(0, 1, 1, BOOT, 0x81, 8) + iface(1, 0, 0, RD, 0x82, 32)
CONF = struct.pack('<BBHBBBBB', 9, 2, 9 + len(body), 2, 1, 0, 0xA0, 45) + body

s = socket.socket(socket.AF_UNIX)
for _ in range(100):
    try: s.connect(sys.argv[1]); break
    except OSError: time.sleep(0.1)
lock = threading.Lock()
def send(t, data=b'', i=0):
    with lock: s.sendall(struct.pack('<IIQ' if t else '<III', t, len(data), i) + data)   # 64-bit IDs after the hello
def need(n):
    b = b''
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c: sys.exit(0)
        b += c
    return b

running = set()
def plug():
    n = 32
    send(4, struct.pack('<I', 2) + bytes([0, 1] + [0] * 30) + bytes([3, 3] + [0] * 30) + bytes([1, 0] + [0] * 30) + bytes([1, 0] + [0] * 30))
    ty, iv, fc, mp = [255] * n, [0] * n, [0] * n, [0] * n
    ty[0] = ty[16] = 0; mp[0] = mp[16] = 8
    ty[17], iv[17], fc[17], mp[17] = 3, 10, 0, 8
    ty[18], iv[18], fc[18], mp[18] = 3, 10, 1, 32
    send(5, bytes(ty) + bytes(iv) + bytes(fc) + struct.pack('<32H', *mp))
    send(1, struct.pack('<BBBBHHH', 1, 0, 0, 0, 0x046d, 0xc31c, 0x6400))
def key(ep, data):
    if ep in running: send(103, struct.pack('<BBH', ep, 0, len(data)) + data)
    else: print('kbd: endpoint %02x is not being read' % ep, flush=True)

def serve():
    hello = True
    while True:
        t, ln, i = struct.unpack('<III' if hello else '<IIQ', need(12 if hello else 16))
        hello = False
        d = need(ln)
        if t == 0: plug()
        elif t == 6: send(8, bytes([0, d[0]]), i)
        elif t == 7: send(8, bytes([0, 1]), i)
        elif t == 15: running.add(d[0]); send(17, bytes([0, d[0]]), i)
        elif t == 16: running.discard(d[0]); send(17, bytes([0, d[0]]), i)
        elif t == 100:
            ep, req, rt, st, val, idx, l = struct.unpack('<BBBBHHH', d[:10])
            out = b''; st = 0
            if rt & 0x80:
                if req == 6: out = {0x100: DEV, 0x200: CONF, 0x2200: [BOOT, RD][idx & 1]}.get(val, b'')
                if not out: st = 4                       # stall
                out = out[:l]
            else: print('kbd: request %02x/%02x value %x interface %d' % (rt, req, val, idx), flush=True)
            send(100, struct.pack('<BBBBHHH', ep, req, rt, st, val, idx, len(out) if rt & 0x80 else l) + out, i)

send(0, b'vmdos test keyboard'.ljust(64, b'\0') + struct.pack('<I', 1 << 1 | 1 << 4 | 1 << 5 | 1 << 6))
threading.Thread(target=serve, daemon=True).start()
while 0x82 not in running:
    time.sleep(0.1)
print('kbd: volume keys being read', flush=True)
for c in sys.argv[3:]:
    if c[0] == '@': time.sleep(float(c[1:]))
    elif c in ('up', 'down', 'mute'): key(0x82, rep(c)); time.sleep(0.05); key(0x82, rep(None)); time.sleep(0.05)
    elif c.startswith('hold:'): _, k, t = c.split(':'); key(0x82, rep(k)); time.sleep(float(t)); key(0x82, rep(None))
    elif c == 'a': key(0x81, bytes([0, 0, 4, 0, 0, 0, 0, 0])); time.sleep(0.05); key(0x81, bytes(8)); time.sleep(0.05)
    elif c == 'unplug': running.clear(); send(2); time.sleep(1)
    elif c == 'plug':
        plug()
        while 0x82 not in running: time.sleep(0.1)
print('kbd: done', flush=True)
time.sleep(3600)
