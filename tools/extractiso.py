"""extractiso.py in.iso folder: the game's files as ordinary files, then every file compared with the disc.
For your own use with your own disc: the result holds the game's data."""
import sys, os, struct
here = os.path.dirname(os.path.abspath(__file__)); exec(open(os.path.join(here, 'compactiso.py')).read().split('src, dst =')[0])
src, dst = sys.argv[1:3]
if os.path.exists(dst): sys.exit(dst + ' already exists')
f = open(src, 'rb'); b, vd = base_of(f); n = t = 0
for p, s, z, d in walk(f, b, *struct.unpack_from('<II', vd, 20)):
    if any(x in ('', '.', '..') or ':' in x or '/' in x for x in p.split('\\')): sys.exit('strange name: ' + p)
    q = os.path.join(dst, *p.split('\\'))
    if d: os.makedirs(q, exist_ok=True); continue
    os.makedirs(os.path.dirname(q), exist_ok=True)
    with open(q, 'xb') as g:
        for c in chunks(f, b, s, z): g.write(c)
    if os.path.getsize(q) != z or any(x != y for x, y in zip(chunks(f, b, s, z), iter(lambda g=open(q, 'rb'): g.read(1 << 22), b''))): sys.exit('DIFFERS: ' + p)
    n += 1; t += z
print(n, 'files, all identical, %.2f GB' % (t / 1e9))
