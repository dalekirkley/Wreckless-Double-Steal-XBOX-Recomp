"""Minimal XDVDFS reader: list or extract files from an original Xbox disc image."""
import argparse, os, struct, sys

MAGIC = b'MICROSOFT*XBOX*MEDIA'
BASES = (0, 0x18300000, 0x0FD90000, 0x02080000)
SECTOR = 0x800

class Xiso:
    def __init__(self, path):
        self.f = open(path, 'rb')
        for base in BASES:
            self.f.seek(base + 0x10000)
            s = self.f.read(SECTOR)
            if s[:20] == MAGIC and s[0x7EC:0x800] == MAGIC:
                self.base = base
                self.root = struct.unpack_from('<II', s, 20)
                break
        else:
            raise ValueError('no XDVDFS volume found')
        self.files = {}
        self._walk(*self.root, '')

    def _walk(self, sector, size, path):
        self.f.seek(self.base + sector * SECTOR)
        d = self.f.read(size)
        seen, stack = set(), [0]
        while stack:
            o = stack.pop()
            if o in seen or o + 14 > len(d):
                continue
            seen.add(o)
            l, r, sec, sz, attr, nl = struct.unpack_from('<HHIIBB', d, o)
            if l == 0xFFFF:
                continue
            name = d[o + 14:o + 14 + nl].decode('latin1')
            if name in ('', '.', '..') or any(c in name for c in '/\\:'):
                raise ValueError('unsafe name in image: %r' % name)
            if l: stack.append(l * 4)
            if r and r != 0xFFFF: stack.append(r * 4)
            p = path + '/' + name if path else name
            if attr & 0x10:
                if sz: self._walk(sec, sz, p)
            else:
                self.files[p] = (sec, sz)

    def extract(self, name, dest):
        sec, left = self.files[name]
        os.makedirs(os.path.dirname(dest) or '.', exist_ok=True)
        self.f.seek(self.base + sec * SECTOR)
        with open(dest, 'wb') as o:
            while left:
                b = self.f.read(min(left, 1 << 20))
                if not b:
                    raise EOFError(name)
                o.write(b); left -= len(b)

if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('iso'); ap.add_argument('out', nargs='?')
    ap.add_argument('--only', help='extract only names containing this text')
    a = ap.parse_args()
    x = Xiso(a.iso)
    n = 0
    for name in sorted(x.files):
        if a.only and a.only.lower() not in name.lower():
            continue
        if a.out: x.extract(name, os.path.join(a.out, *name.split('/')))
        else: print('%11d  %s' % (x.files[name][1], name))
        n += 1
    print(n, 'files', 'extracted' if a.out else 'listed', file=sys.stderr)
