"""One-line fingerprint per function: size, stack args, callees, globals and GPU methods."""
import collections, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import capstone
from capstone import x86 as cx
from xbe import Xbe
x = Xbe(sys.argv[1]); md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32); md.detail = True
imp = dict(x.imports)
def walk(f):
    seen, work, ret = {}, [f], None
    while work and len(seen) < 3000:
        v = work.pop()
        while v not in seen:
            b = x.read(v, 16); i = next(md.disasm(b, v, 1), None) if b else None
            if i is None: break
            seen[v] = i
            if i.group(cx.X86_GRP_RET): ret = i.operands[0].imm if i.operands else 0; break
            if i.group(cx.X86_GRP_JUMP):
                if i.operands[0].type == cx.X86_OP_IMM: work.append(i.operands[0].imm)
                if i.mnemonic == 'jmp': break
            if i.mnemonic == 'int3': break
            v += i.size
    return seen, ret
def describe(f, head):
    s, ret = walk(f); calls, globs, meth, kern, flt = [], [], [], [], []
    for v in sorted(s):
        i = s[v]
        for o in i.operands:
            if o.type == cx.X86_OP_IMM:
                k = o.imm & 0xFFFFFFFF
                if i.group(cx.X86_GRP_CALL): calls.append('%x' % k)
                elif 0x40000 <= k < 0x8000000 and k & 3 == 0 and 0x100 <= (k & 0x1FFC) and not x.section_at(k): meth.append('%x*%d' % (k & 0x1FFC, k >> 18 & 0x7FF))
            elif o.type == cx.X86_OP_MEM and not o.mem.base:
                d = o.mem.disp & 0xFFFFFFFF
                if d in imp: kern.append(str(imp[d]))
                elif x.section_at(d): globs.append('%x%s' % (d, '[]' if o.mem.index else ''))
    u = lambda l, n: ' '.join(list(dict.fromkeys(l))[:n])
    print('%x n=%d ret=%s | c: %s | g: %s | nv: %s%s' % (f, len(s), ret, u(calls, 6), u(globs, 6), u(meth, 8), ' | k: ' + u(kern, 6) if kern else ''))
    if head: print('    ' + '; '.join(re.sub(r'dword ptr |0x', '', s[v].mnemonic + ' ' + s[v].op_str) for v in sorted(s)[:head]))
head = int(sys.argv[2])
for a in sys.argv[3:]: describe(int(a, 16), head)
