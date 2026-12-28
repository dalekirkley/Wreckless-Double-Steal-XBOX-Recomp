"""png.py in.bmp out.png [x y w h]: convert a 32-bit screenshot, optionally cropped."""
import sys, struct, zlib
b = open(sys.argv[1], 'rb').read(); o = struct.unpack_from('<I', b, 10)[0]; W, H = struct.unpack_from('<ii', b, 18); H = abs(H)
x, y, w, h = map(int, sys.argv[3:7]) if len(sys.argv) > 6 else (0, 0, W, H); rows = []
for j in range(y, y + h):
    r = b[o + (j * W + x) * 4:o + (j * W + x + w) * 4]; q = bytearray(w * 3); q[0::3] = r[2::4]; q[1::3] = r[1::4]; q[2::3] = r[0::4]; rows.append(b'\0' + bytes(q))
c = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
open(sys.argv[2], 'wb').write(b'\x89PNG\r\n\x1a\n' + c(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + c(b'IDAT', zlib.compress(b''.join(rows))) + c(b'IEND', b''))
