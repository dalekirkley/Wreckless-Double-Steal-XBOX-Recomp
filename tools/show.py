"""List whole functions with their callers: show.py address..."""
import sys, os, bisect; sys.path.insert(0, 'tools')
from xbe import Xbe; from analyze import Analysis
x = Xbe('private/xbe/DSTEAL_US.xbe'); a = Analysis(x); a.run(); fs = sorted(a.funcs); I = sorted(a.insns); at = lambda v: bisect.bisect_right(fs, v) - 1
for q in sys.argv[1:]:
    k = at(int(q, 16)); f = fs[k]; print('==', hex(f), 'callers', ' '.join('%x(%x)' % (v, fs[at(v)]) for v in I if a.insns[v].mnemonic in ('call', 'jmp') and a.insns[v].op_str == hex(f)))
    for v in I:
        if f <= v < fs[k + 1]: print('%x %s %s' % (v, a.insns[v].mnemonic, a.insns[v].op_str))
