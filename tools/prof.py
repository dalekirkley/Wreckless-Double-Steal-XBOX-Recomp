"""Summarise private/run/prof.txt using the linker map."""
import re, bisect, collections, glob
syms = []
for l in open(glob.glob('build/*.map')[0], errors='replace'):
    m = re.match(r'\s+\d{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})\s', l)
    if m: syms.append((int(m.group(2), 16) - 0x140000000, m.group(1)))
syms.sort(); addr = [a for a, _ in syms]; top = addr[-1] + 0x10000
T = collections.defaultdict(collections.Counter)
for l in open('private/run/prof.txt'):
    t, a = l.split(); a = int(a, 16); sysc = a >> 40; a &= (1 << 40) - 1
    if sysc and a < top: T[t]['sys<' + syms[bisect.bisect_right(addr, a) - 1][1][:60] + '+%x' % (a - addr[bisect.bisect_right(addr, a) - 1])] += 1; continue
    T[t][syms[bisect.bisect_right(addr, a) - 1][1][:60] if a < top else '(system)'] += 1
for t, c in sorted(T.items(), key=lambda q: -len(q[1]))[:4]:
    n = sum(c.values()); print('thread', t, n, 'samples', ', '.join('%s %.1f%%' % (k, 100 * v / n) for k, v in c.most_common(22)))
