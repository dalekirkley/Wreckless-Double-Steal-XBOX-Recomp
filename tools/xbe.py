"""XBE parser: header, sections, kernel imports and linked library versions."""
import struct, sys

ENTRY_KEYS = {'retail': 0xA8FC57AB, 'debug': 0x94859D4B}
THUNK_KEYS = {'retail': 0x5B6D40B6, 'debug': 0xEFB1F152}

class Xbe:
    def __init__(self, path):
        d = self.d = open(path, 'rb').read()
        if d[:4] != b'XBEH':
            raise ValueError('not an XBE')
        u = lambda o: struct.unpack_from('<I', d, o)[0]
        self.base, self.hdr_size, self.image_size = u(0x104), u(0x108), u(0x10C)
        self.cert, nsec, secs = u(0x118), u(0x11C), u(0x120)
        self.init_flags, entry, self.tls = u(0x124), u(0x128), u(0x12C)
        self.stack_commit, thunk = u(0x130), u(0x158)
        nlib, libs = u(0x160), u(0x164)
        self.sections = []
        for i in range(nsec):
            o = secs - self.base + i * 0x38
            fl, va, vs, ra, rs, nm = struct.unpack_from('<6I', d, o)
            n = d[nm - self.base:]; n = n[:n.index(0)].decode('latin1')
            self.sections.append(dict(name=n, flags=fl, va=va, vsize=vs, raw=ra, rsize=rs))
        for self.kind in ('retail', 'debug'):
            self.entry = entry ^ ENTRY_KEYS[self.kind]
            self.thunk = thunk ^ THUNK_KEYS[self.kind]
            if self.section_at(self.entry) and self.section_at(self.thunk):
                break
        else:
            raise ValueError('cannot decode entry point')
        self.imports, va = [], self.thunk
        while (v := self.u32(va)):
            self.imports.append((va, v & 0x7FFFFFFF)); va += 4
        self.libs = []
        for i in range(nlib):
            o = libs - self.base + i * 16
            a, b, c, fl = struct.unpack_from('<4H', d, o + 8)
            self.libs.append((d[o:o + 8].rstrip(b'\0').decode('latin1'), a, b, c, fl))
        c = self.cert - self.base
        self.title_id = u(c + 8)
        self.title = d[c + 12:c + 12 + 80].decode('utf-16le').rstrip('\0')
        self.region = u(c + 0xA0)

    def section_at(self, va):
        return next((s for s in self.sections if s['va'] <= va < s['va'] + s['vsize']), None)

    def read(self, va, n):
        s = self.section_at(va)
        if not s:
            if self.base <= va < self.base + self.hdr_size:
                return self.d[va - self.base:va - self.base + n]
            return None
        o = va - s['va']
        raw = self.d[s['raw'] + o:s['raw'] + min(o + n, s['rsize'])] if o < s['rsize'] else b''
        return raw + b'\0' * (min(n, s['vsize'] - o) - len(raw))

    def u32(self, va):
        b = self.read(va, 4)
        return struct.unpack('<I', b)[0] if b and len(b) == 4 else 0

if __name__ == '__main__':
    x = Xbe(sys.argv[1])
    print('title %r id %08X region %#x kind %s' % (x.title, x.title_id, x.region, x.kind))
    print('base %#x image %#x entry %#x thunk %#x tls %#x stack %#x' %
          (x.base, x.image_size, x.entry, x.thunk, x.tls, x.stack_commit))
    for s in x.sections:
        print('  %-10s va %08x vs %7x raw %7x rs %7x %s%s%s' % (s['name'], s['va'], s['vsize'], s['raw'],
              s['rsize'], 'W' if s['flags'] & 1 else '-', 'P' if s['flags'] & 2 else '-', 'X' if s['flags'] & 4 else '-'))
    print('libs', ', '.join('%s %d.%d.%d' % l[:4] for l in x.libs))
    print(len(x.imports), 'kernel imports:', ' '.join(str(o) for _, o in x.imports))
