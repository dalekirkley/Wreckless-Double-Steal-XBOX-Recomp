"""Wrap an XBE's memory image in a PE32 container so PE-only analysis tools can open it. Analysis only: not runnable."""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from xbe import Xbe
x = Xbe(sys.argv[1]); end = max(s['va'] + s['vsize'] for s in x.sections)
al = lambda v, a: (v + a - 1) & ~(a - 1)
start = x.base + 0x1000; size = al(end - start, 0x1000); img = bytearray(size)
for s in x.sections: img[s['va'] - start:s['va'] - start + s['rsize']] = x.d[s['raw']:s['raw'] + s['rsize']]
dos = bytearray(0x80); dos[:2] = b'MZ'; struct.pack_into('<I', dos, 0x3C, 0x80)
coff = struct.pack('<HHIIIHH', 0x14C, 1, 0, 0, 0, 0xE0, 0x0103)
opt = struct.pack('<HBBIIIIIIIIIHHHHHHIIIIHHIIIIII', 0x10B, 14, 0, size, 0, 0, x.entry - x.base, 0x1000, 0x1000, x.base, 0x1000, 0x200,
                  4, 0, 0, 0, 4, 0, 0, 0x1000 + size, 0x400, 0, 3, 0, 0x100000, 0x1000, 0x100000, 0x1000, 0, 16) + bytes(128)
sec = struct.pack('<8sIIIIIIHHI', b'.text', size, 0x1000, size, 0x400, 0, 0, 0, 0, 0xE0000020)
hdr = bytes(dos) + b'PE\0\0' + coff + opt + sec
assert len(opt) == 0xE0
open(sys.argv[2], 'wb').write(hdr.ljust(0x400, b'\0') + img); print('wrote', sys.argv[2], hex(size))
