"""Print whole functions using the analyser's instruction boundaries: fdis.py xbe addr [addr...]"""
import sys, os; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from xbe import Xbe; from analyze import Analysis; import bisect
x = Xbe(sys.argv[1]); a = Analysis(x); a.run(); fs = sorted(a.funcs); ins = sorted(a.insns)
for t in sys.argv[2:]:
    t = int(t, 16); k = bisect.bisect_right(fs, t) - 1; e = fs[k + 1] if k + 1 < len(fs) else fs[k] + 4096
    callers = [hex(v) for v, i in a.insns.items() if i.mnemonic in ('call', 'jmp') and i.op_str == hex(fs[k])]
    print('== %x..%x callers %s' % (fs[k], e, callers[:12]))
    for v in ins[bisect.bisect_left(ins, fs[k]):bisect.bisect_left(ins, e)]: print('  %x %s %s' % (v, a.insns[v].mnemonic, a.insns[v].op_str))
