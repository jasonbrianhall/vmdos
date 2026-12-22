#!/usr/bin/env python3
"""A second exFAT reader, from the specification only: checks an image against
"md5 size path" lines. Past a file's valid length its bytes are zeros, which
The Sleuth Kit doesn't know: it is asked about the files where that's nothing."""
import hashlib, struct, subprocess, sys
d = open(sys.argv[1], 'rb').read()
u32 = lambda o: struct.unpack_from('<I', d, o)[0]
bs = 1 << d[108]; cs = bs << d[109]; fat = u32(80) * bs; heap = u32(88) * bs
assert not d[106] & 2, "left dirty"
at = lambda c: heap + (c - 2) * cs
def data(c, n, nofat):
    o = b''
    while len(o) < n:
        o += d[at(c):at(c) + cs]; c = c + 1 if nofat else u32(fat + 4 * c)
    return o[:n]
def root():
    c = u32(96); o = b''
    while c != 0xFFFFFFFF: o += d[at(c):at(c) + cs]; c = u32(fat + 4 * c)
    return o
files = {}
def walk(b, path):
    i = 0
    while i < len(b) and b[i]:
        if b[i] != 0x85: i += 32; continue
        n = b[i + 1]; s = b[i + 32:i + 64]; name = b''.join(b[i + 32 * k + 2:i + 32 * k + 32] for k in range(2, n + 1))[:s[3] * 2].decode('utf-16le')
        valid, first, size = struct.unpack_from('<Q', s, 8)[0], struct.unpack_from('<I', s, 20)[0], struct.unpack_from('<Q', s, 24)[0]
        x = data(first, size, s[1] & 2)
        if b[i + 4] & 0x10: walk(x, path + name + '/')
        else: files[path + name] = (x[:valid] + bytes(size - valid), valid == size)
        i += 32 * (n + 1)
walk(root(), '')
ino = {}
for l in subprocess.run(['fls', '-f', 'exfat', '-r', '-p', sys.argv[1]], capture_output=True).stdout.decode('utf8', 'replace').splitlines():
    a, p = l.split('\t'); a = a.split()
    if '*' not in a: ino[p] = a[1].rstrip(':')
n = t = 0
for l in open(sys.argv[2]):
    h, z, p = l.rstrip('\n').split(' ', 2)
    x, whole = files[p]
    if len(x) != int(z) or hashlib.md5(x).hexdigest() != h: sys.exit('FAIL: ' + p)
    n += 1
    if whole:
        if subprocess.run(['icat', '-f', 'exfat', sys.argv[1], ino[p]], capture_output=True).stdout != x: sys.exit('FAIL (Sleuth Kit): ' + p)
        t += 1
print('fsck clean, %d files right, %d of them read by The Sleuth Kit too' % (n, t))
