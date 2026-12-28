"""Report which library functions the game calls: the surface the runtime must replace."""
import collections, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from capstone import x86 as cx
from xbe import Xbe
from analyze import Analysis

x = Xbe(sys.argv[1]); a = Analysis(x); a.run(); a.gaps()
name = lambda v: (a.sec(v) or {'name': '?'})['name']
calls, ptrs, thunks, jumps = (collections.defaultdict(collections.Counter) for _ in range(4))
imp = dict(x.imports)
for v in a.reached:
    i = a.insns[v]; src = name(v)
    for o in i.operands:
        if o.type == cx.X86_OP_IMM:
            t = o.imm & 0xFFFFFFFF
            if t in a.funcs and name(t) != src:
                (calls if i.group(cx.X86_GRP_CALL) else jumps if i.group(cx.X86_GRP_JUMP) else ptrs)[name(t)][(src, t)] += 1
        elif o.type == cx.X86_OP_MEM and (o.mem.disp & 0xFFFFFFFF) in imp:
            thunks[src][imp[o.mem.disp & 0xFFFFFFFF]] += 1
def ret_bytes(f):
    seen, work = set(), [f]
    while work:
        v = work.pop()
        while v in a.insns and v not in seen:
            seen.add(v); i = a.insns[v]
            if i.group(cx.X86_GRP_RET): return i.operands[0].imm if i.operands else 0
            if i.group(cx.X86_GRP_JUMP):
                if i.operands[0].type == cx.X86_OP_IMM: work.append(i.operands[0].imm & 0xFFFFFFFF)
                if i.mnemonic == 'jmp': break
            v += i.size
    return -1
for dst in calls:
    for src in sorted({k[0] for k in calls[dst]}):
        l = [(t, n) for (s, t), n in calls[dst].items() if s == src]
        print('\n%s -> %s: %d functions, %d call sites' % (src, dst, len(l), sum(n for _, n in l)))
        if src == '.text' and dst != '.text':
            print(' '.join('%x/%d:%d' % (t, ret_bytes(t), n) for t, n in sorted(l)))
print('\nkernel imports by section')
for s, c in thunks.items(): print(' ', s, len(c), dict(c))
print('code pointers across sections', {d: len(c) for d, c in ptrs.items()}, 'tail jumps', {d: len(c) for d, c in jumps.items()})
print('unresolved jumps', [(hex(v), name(v), a.insns[v].op_str) for v in sorted(set(a.unresolved))])
