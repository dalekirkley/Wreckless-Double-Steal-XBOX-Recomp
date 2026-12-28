"""Turn private/run/sound.raw (RT_WAV=1) into sound.wav, and draw level and spectrogram as sound.png."""
import wave, array, math, struct, zlib, cmath
a = array.array('h'); a.frombytes(open('private/run/sound.raw', 'rb').read()); a = a[:len(a) // 2 * 2]
w = wave.open('private/run/sound.wav', 'wb'); w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000); w.writeframes(a.tobytes()); w.close()
m = [(a[i] + a[i + 1]) / 65536 for i in range(0, len(a), 2)]; N = 1024; win = [.5 - .5 * math.cos(2 * math.pi * i / N) for i in range(N)]
tw = [cmath.exp(-2j * math.pi * k / N) for k in range(N // 2)]; rev = [int(format(i, '010b')[::-1], 2) for i in range(N)]
def fft(x):
    x = [x[i] for i in rev]; s = 2
    while s <= N:
        h = s // 2; st = N // s
        for i in range(0, N, s):
            for k in range(h): t = tw[k * st] * x[i + h + k]; x[i + h + k] = x[i + k] - t; x[i + k] += t
        s *= 2
    return x
W = 900; H = 256; px = [bytearray(W * 3) for _ in range(H + 60)]
for c in range(W):
    o = int(c * (len(m) - N) / W); s = m[o:o + N]; f = fft([s[i] * win[i] for i in range(N)]); r = int(min(1, max(map(abs, s))) * 58)
    for y in range(H):
        d = 20 * math.log10(abs(f[1 + y]) + 1e-6); v = int(max(0, min(255, (d + 60) * 2.8))); px[H - 1 - y][c * 3:c * 3 + 3] = bytes((v, max(0, v * 2 - 255), 255 - v if v > 40 else v))
    for y in range(r): px[H + 59 - y][c * 3:c * 3 + 3] = b'\x60\xe0\x60'
raw = b''.join(b'\0' + bytes(p) for p in px); ch = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
open('private/run/sound.png', 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', W, H + 60, 8, 2, 0, 0, 0)) + ch(b'IDAT', zlib.compress(raw)) + ch(b'IEND', b''))
n = len(a); print('%.1f s, clipped %.3f%%, sample jumps over half scale %d' % (n / 96000, 100 * sum(abs(v) > 32760 for v in a) / n, sum(abs(a[i + 2] - a[i]) > 16384 for i in range(n - 2))))
