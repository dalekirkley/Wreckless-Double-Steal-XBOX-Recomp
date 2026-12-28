"""Find functions, basic blocks and jump tables in an XBE by recursive descent."""
import bisect, collections, json, os, struct, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import capstone
from capstone import x86 as cx
from xbe import Xbe

CODE = ('.text', 'D3D', 'D3DX', 'XGRPH', 'DSOUND', 'WMVDEC', 'XPP')

class Analysis:
    def __init__(self, xbe):
        self.x = xbe
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.md.detail = True
        self.secs = [s for s in xbe.sections if s['name'] in CODE]
        self.data = {s['name']: xbe.read(s['va'], s['vsize']) for s in self.secs}
        self.insns = {}            # va -> capstone insn
        self.funcs = {}            # entry -> origin
        self.leaders = set()
        self.tables = {}           # jump table va -> targets
        self.table_at = {}         # jmp insn va -> table va
        self.bad = {}
        self.unresolved = []
        self.alias = set()         # entries that lie inside another function's flow
        self.gap_starts = set()    # addresses where unexplored bytes follow known code

    def sec(self, va):
        return next((s for s in self.secs if s['va'] <= va < s['va'] + s['rsize']), None)

    def decode(self, va):
        i = self.insns.get(va)
        if i is None:
            s = self.sec(va)
            if not s: return None
            o = va - s['va']
            i = next(self.md.disasm(self.data[s['name']][o:o + 16], va, 1), None)
            if i is not None: self.insns[va] = i
        return i

    def jump_table(self, ins):
        op = ins.operands[0]
        if op.type != cx.X86_OP_MEM or op.mem.scale != 4 or not op.mem.index:
            return None
        t, out = op.mem.disp & 0xFFFFFFFF, []
        while len(out) < 1024:
            v = self.x.u32(t + 4 * len(out))
            if not self.sec(v) or self.sec(v) is not self.sec(ins.address) or abs(v - ins.address) > 0x8000: break
            if out and (t + 4 * len(out)) in self.leaders: break
            out.append(v)
        return (t, out) if out else None

    def explore(self, entry, origin):
        if entry in self.funcs or not self.sec(entry): return
        self.funcs[entry] = origin
        work, calls = [entry], []
        while work:
            va = work.pop()
            if va in self.leaders: continue
            self.leaders.add(va)
            while True:
                i = self.decode(va)
                if i is None:
                    self.bad[va] = entry; break
                nxt = va + i.size
                m = i.mnemonic
                if i.group(cx.X86_GRP_RET) or m in ('int3', 'hlt', 'ud2'): break
                if i.group(cx.X86_GRP_CALL):
                    if i.operands[0].type == cx.X86_OP_IMM: calls.append(i.operands[0].imm & 0xFFFFFFFF)
                elif i.group(cx.X86_GRP_JUMP):
                    o = i.operands[0]
                    if o.type == cx.X86_OP_IMM:
                        work.append(o.imm & 0xFFFFFFFF)
                    else:
                        jt = self.jump_table(i)
                        if jt:
                            self.table_at[va] = jt[0]; self.tables[jt[0]] = jt[1]; work += jt[1]
                        elif o.type != cx.X86_OP_MEM or o.mem.base or o.mem.index:
                            self.unresolved.append(va)
                    if m == 'jmp': break
                    work.append(nxt); break
                va = nxt
                if va in self.leaders: break
        for c in calls: self.explore_later.append((c, 'call'))

    def run(self):
        self.explore_later = [(self.x.entry, 'entry')]
        self.drain()
        words = []                 # aligned data words that could point at code
        for s in self.x.sections:
            if s['name'] in ('.rdata', '.data'):
                b = self.x.d[s['raw']:s['raw'] + s['rsize']]
                words += [v for v, in struct.iter_unpack('<I', b[:len(b) & ~3]) if self.sec(v)]
        while True:
            n = len(self.funcs)
            self.gaps(); self.drain()
            self.explore_later += [(v, 'data') for v in words if self.plausible(v)]
            self.drain()
            for i in list(self.insns.values()):
                for o in i.operands:
                    if o.type == cx.X86_OP_IMM and not i.group(cx.X86_GRP_JUMP) and not i.group(cx.X86_GRP_CALL):
                        v = o.imm & 0xFFFFFFFF
                        if self.plausible(v): self.explore_later.append((v, 'imm'))
            self.drain()
            self.gaps(); self.drain()
            if len(self.funcs) == n: break
        # Code after a call that never returns (longjmp, exit) looks like part of the caller.
        # Any decoded instruction whose address is taken must still be callable.
        self.mark(); taken = set(words)
        for v in self.reached:
            i = self.insns[v]
            if i.mnemonic in ('push', 'mov') and i.operands[-1].type == cx.X86_OP_IMM and i.operands[-1].size == 4:
                taken.add(i.operands[-1].imm & 0xFFFFFFFF)
        targets = {t for ts in self.tables.values() for t in ts}
        for v in sorted(taken & self.reached):
            if v not in self.funcs and v not in targets:
                self.alias.add(v); self.explore(v, 'alias')
        self.drain()

    def drain(self):
        while self.explore_later: self.explore(*self.explore_later.pop())

    def plausible(self, v):
        s = self.sec(v)
        if not s or v in self.funcs: return False
        o = v - s['va']; d = self.data[s['name']]
        if v & 15 and v not in self.gap_starts and (o == 0 or d[o - 1] not in (0xCC, 0x90, 0xC3)): return False
        return self.valid_run(v)

    def valid_run(self, v, limit=400):
        """Straight-line decode must reach a terminator through sane instructions."""
        for _ in range(limit):
            i = self.decode(v)
            if i is None or i.mnemonic in ('in', 'out', 'insb', 'insd', 'outsb', 'outsd', 'arpl', 'bound', 'les', 'lds',
                                           'hlt', 'into', 'aaa', 'aas', 'daa', 'das', 'aam', 'aad', 'salc', 'retf', 'ljmp', 'lcall'):
                return False
            if i.bytes[:2] == b'\0\0': return False
            if i.group(cx.X86_GRP_RET) or i.mnemonic == 'jmp': return True
            v += i.size
        return False

    def coverage(self):
        spans = sorted((va, va + i.size) for va, i in self.insns.items() if va in self.reached)
        return spans

    def mark(self):
        self.reached = set()
        for l in self.leaders:
            va = l
            while va not in self.reached:
                i = self.insns.get(va)
                if i is None: break
                self.reached.add(va)
                if i.group(cx.X86_GRP_RET) or i.mnemonic in ('jmp', 'int3', 'hlt', 'ud2'): break
                va += i.size

    def gaps(self):
        self.mark()
        spans = self.coverage()
        tabs = [(t, t + 4 * len(v)) for t, v in self.tables.items()]
        spans = sorted(spans + tabs)
        self.gap_list = []
        for s in self.secs:
            pos = s['va']; end = s['va'] + s['rsize']
            for a, b in spans[bisect.bisect_left(spans, (s['va'], 0)):]:
                if a >= end: break
                if a > pos: self.gap_list.append((pos, a))
                pos = max(pos, b)
            if pos < end: self.gap_list.append((pos, end))
        self.gap_starts = {a for a, _ in self.gap_list}
        for a, b in self.gap_list:
            d = self.x.read(a, b - a); o = 0
            while o < len(d) and d[o] in (0xCC, 0x90): o += 1
            v = (a + o)
            if v < b and self.valid_run(v):
                self.explore_later.append((v, 'gap'))

if __name__ == '__main__':
    sys.setrecursionlimit(10000)
    t = time.time()
    x = Xbe(sys.argv[1]); a = Analysis(x); a.run(); a.gaps(); a.explore_later.clear()
    print('%.1fs  %d functions  %d blocks  %d instructions  %d jump tables' %
          (time.time() - t, len(a.funcs), len(a.leaders), len(a.reached), len(a.tables)))
    print('origins', dict(collections.Counter(a.funcs.values())))
    for s in a.secs:
        r = sum(a.insns[v].size for v in a.reached if s['va'] <= v < s['va'] + s['rsize'])
        g = sum(q - p for p, q in a.gap_list if s['va'] <= p < s['va'] + s['rsize'])
        f = sum(s['va'] <= v < s['va'] + s['rsize'] for v in a.funcs)
        print('  %-8s funcs %5d code %7d / %7d (%.1f%%) gaps %d' % (s['name'], f, r, s['rsize'], 100 * r / s['rsize'], g))
    print('undecodable', len(a.bad), 'unresolved indirect jumps', len(set(a.unresolved)))
    c = collections.Counter(a.insns[v].mnemonic for v in a.reached)
    print(len(c), 'mnemonics'); print(' '.join('%s:%d' % k for k in c.most_common()))
    seg = [(hex(v), a.insns[v].mnemonic, a.insns[v].op_str) for v in a.reached if 'fs:' in a.insns[v].op_str]
    print('fs users', len(seg), collections.Counter(s[2][s[2].index('fs:'):] for s in seg).most_common(12))
    big = sorted(((q - p, hex(p)) for p, q in a.gap_list), reverse=True)[:15]
    print('largest gaps', big)
