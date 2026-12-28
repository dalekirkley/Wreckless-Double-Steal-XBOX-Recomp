"""compactiso.py in.iso out.iso: the same game files without the disc's padding and video part, then every file compared.
For your own use with your own disc: the result holds the game's data."""
import sys, struct, os
S = 2048
def base_of(f):
    for b in (0, 0x18300000, 0x0FD90000, 0x02080000):
        f.seek(b + 0x10000); s = f.read(S)
        if s[:20] == b'MICROSOFT*XBOX*MEDIA': return b, s
    sys.exit('not an original Xbox disc image')
def entries(d):  # (offset, sector, size, is directory, name)
    out, st, seen = [], [0], set()
    while st:
        o = st.pop()
        if o in seen or o + 14 > len(d): continue
        seen.add(o); l, r, sec, sz, at, n = struct.unpack_from('<HHIIBB', d, o)
        if l == 0xFFFF: continue
        out.append((o, sec, sz, bool(at & 16), d[o + 14:o + 14 + n].decode('latin1')))
        if l: st.append(l * 4)
        if r and r != 0xFFFF: st.append(r * 4)
    return out
def rd(f, b, sec, sz): f.seek(b + sec * S); return f.read(sz)
def walk(f, b, sec, sz, path=''):
    for o, s, z, d, n in entries(rd(f, b, sec, sz)):
        yield path + n, s, z, d
        if d and z: yield from walk(f, b, s, z, path + n + '\\')
def chunks(f, b, sec, sz):
    f.seek(b + sec * S)
    while sz:
        c = f.read(min(sz, 1 << 22))
        if not c: sys.exit('the image is cut short')
        sz -= len(c); yield c
src, dst = sys.argv[1:3]
if os.path.exists(dst): sys.exit(dst + ' already exists')
f = open(src, 'rb'); b, vd = base_of(f); root, rsz = struct.unpack_from('<II', vd, 20)
up = lambda n: (n + S - 1) // S
total = sum(up(z) for _, _, z, _ in walk(f, b, root, rsz)) * S; print('game files: %.2f GB' % (total / 1e9))
nxt = 33
def take(n):
    global nxt; s = nxt; nxt += up(n); return s
with open(dst, 'wb') as g:
    def put(sec, sz):
        d = bytearray(rd(f, b, sec, sz)); at = take(sz)
        for o, s, z, isdir, n in entries(d):
            if not z: continue
            if isdir: new = put(s, z)
            else:
                new = take(z); g.seek(new * S)
                for c in chunks(f, b, s, z): g.write(c)
            struct.pack_into('<I', d, o + 4, new)
        g.seek(at * S); g.write(d); return at
    v = bytearray(vd); struct.pack_into('<I', v, 20, put(root, rsz)); g.seek(0x10000); g.write(v); g.truncate(nxt * S)
g = open(dst, 'rb'); b2, v2 = base_of(g); A = {n: (s, z, d) for n, s, z, d in walk(f, b, root, rsz)}; B = {n: (s, z, d) for n, s, z, d in walk(g, b2, *struct.unpack_from('<II', v2, 20))}
if {n: x[1:] for n, x in A.items()} != {n: x[1:] for n, x in B.items()}: sys.exit('LISTS DIFFER')
for n, (s, z, d) in A.items():
    if not d and any(x != y for x, y in zip(chunks(f, b, s, z), chunks(g, b2, B[n][0], z))): sys.exit('DIFFERS: ' + n)
print(len(A), 'entries, all identical; image %.2f GB' % (os.path.getsize(dst) / 1e9))
