"""Merge the shader caches of several runs: mergeshaders.py out.bin in.bin..."""
import struct, sys, os
H = struct.Struct('<IIQQ'); R = {}
for p in sys.argv[2:]:
    b = open(p, 'rb').read(); o = 0
    while o + H.size <= len(b):
        m, n, x, y = H.unpack_from(b, o)
        if m != 0x31435357 or o + H.size + n > len(b): break
        R[x, y] = b[o:o + H.size + n]; o += H.size + n
open(sys.argv[1] + '.tmp', 'wb').write(b''.join(R.values())); os.replace(sys.argv[1] + '.tmp', sys.argv[1]); print(len(R), 'shaders,', os.path.getsize(sys.argv[1]) >> 10, 'KB')
