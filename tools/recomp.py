"""Translate an XBE's x86 code to C. Output is derived from the disc: keep it in private/."""
import argparse, collections, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from capstone import x86 as cx
from xbe import Xbe
from analyze import Analysis

GPR = {}
for n in ('eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi'):
    GPR[n] = 'c->%s.d' % n; GPR[n[1:]] = 'c->%s.w' % n
for n in 'acdb':
    GPR[n + 'l'] = 'c->e%sx.b.l' % n; GPR[n + 'h'] = 'c->e%sx.b.h' % n
CC = {'e': ('z', 'zf'), 'ne': ('z', '!zf'), 'b': ('c', 'cf'), 'ae': ('c', '!cf'), 'be': ('cz', '(cf|zf)'),
      'a': ('cz', '!(cf|zf)'), 's': ('s', 'sf'), 'ns': ('s', '!sf'), 'p': ('p', 'pf'), 'np': ('p', '!pf'),
      'o': ('o', 'of'), 'no': ('o', '!of'), 'l': ('so', '(sf!=of)'), 'ge': ('so', '(sf==of)'),
      'le': ('zso', '(zf|(sf!=of))'), 'g': ('zso', '!(zf|(sf!=of))')}
ALL = frozenset('czsop')
WRITES = dict.fromkeys(('add', 'sub', 'cmpxchg', 'cmp', 'test', 'and', 'or', 'xor', 'neg', 'adc', 'sbb', 'imul', 'mul', 'comiss',
                        'ucomiss'), ALL)
WRITES.update(inc=frozenset('zsop'), dec=frozenset('zsop'), sahf=frozenset('czsp'), bsf=frozenset('z'), bsr=frozenset('z'))
FP = ('+', '*', None, None, '-', 'r-', '/', 'r/')
SSE2OP = dict(addps='add_ps', subps='sub_ps', mulps='mul_ps', divps='div_ps', minps='min_ps', maxps='max_ps', andps='and_ps',
              andnps='andnot_ps', orps='or_ps', xorps='xor_ps', unpcklps='unpacklo_ps', unpckhps='unpackhi_ps',
              addss='add_ss', subss='sub_ss', mulss='mul_ss', divss='div_ss', minss='min_ss', maxss='max_ss')
SSE1OP = dict(sqrtps='sqrt_ps', rsqrtps='rsqrt_ps', rcpps='rcp_ps')
SSES1 = dict(sqrtss='sqrt_ss', rsqrtss='rsqrt_ss', rcpss='rcp_ss')
MMX = dict(paddb='add_epi8', paddw='add_epi16', paddd='add_epi32', psubb='sub_epi8', psubw='sub_epi16', psubd='sub_epi32',
           paddsw='adds_epi16', psubsw='subs_epi16', paddusb='adds_epu8', paddusw='adds_epu16', psubusb='subs_epu8',
           pmullw='mullo_epi16', pmulhw='mulhi_epi16', pmulhuw='mulhi_epu16', pmaddwd='madd_epi16', pand='and_si128',
           por='or_si128', pxor='xor_si128', pandn='andnot_si128', pavgb='avg_epu8', pavgw='avg_epu16', pminsw='min_epi16',
           pmaxsw='max_epi16', pminub='min_epu8', pmaxub='max_epu8', pcmpeqb='cmpeq_epi8', pcmpeqw='cmpeq_epi16',
           pcmpeqd='cmpeq_epi32', pcmpgtb='cmpgt_epi8', pcmpgtw='cmpgt_epi16', pcmpgtd='cmpgt_epi32',
           punpcklbw='unpacklo_epi8', punpcklwd='unpacklo_epi16', punpckldq='unpacklo_epi32')
MMXHI = dict(punpckhbw='unpacklo_epi8', punpckhwd='unpacklo_epi16', punpckhdq='unpacklo_epi32')
MMXPK = dict(packssdw='packs_epi32', packsswb='packs_epi16', packuswb='packus_epi16')
MMXSH = dict(psllw='sll_epi16', pslld='sll_epi32', psllq='sll_epi64', psrlw='srl_epi16', psrld='srl_epi32', psrlq='srl_epi64',
             psraw='sra_epi16', psrad='sra_epi32')
CMPPS = dict(eq='cmpeq', lt='cmplt', le='cmple', unord='cmpunord', neq='cmpneq', nlt='cmpnlt', nle='cmpnle', ord='cmpord')
NOP = ('nop', 'wait', 'emms', 'prefetchnta', 'prefetcht0', 'prefetcht1', 'prefetcht2', 'sfence', 'wbinvd', 'femms')

class Gen:
    def __init__(self, a, names, overrides):
        self.a, self.names, self.over = a, names, overrides
        self.missing = collections.Counter(); self.where = {}; self.io = False

    def fn(self, v): return 'f_%08X' % v

    def ea(self, i, o):
        m, p = o.mem, []
        if m.segment == cx.X86_REG_FS: p.append('c->fs')
        if m.base: p.append(GPR[i.reg_name(m.base)])
        if m.index: p.append('%s*%d' % (GPR[i.reg_name(m.index)], m.scale))
        d = m.disp & 0xFFFFFFFF
        if d or not p: p.append('0x%Xu' % d)
        return '(u32)(%s)' % '+'.join(p)

    def rd(self, i, o, size=None):
        size = size or o.size
        if o.type == cx.X86_OP_REG: return GPR[i.reg_name(o.reg)]
        if o.type == cx.X86_OP_IMM: return self.patch.get(i.address) or '0x%Xu' % (o.imm & ((1 << 8 * size) - 1))
        return '%s%d(%s)' % ('R' if self.io and size == 4 else 'M', size * 8, self.ea(i, o))

    def rmw(self, i, o, body):
        """body uses a (old value) and sets r."""
        b = o.size * 8
        if o.type == cx.X86_OP_MEM and self.io and b == 32:
            return '{u32 A=%s; u32 a=R32(A),r; %s W32(A,r); FLAGS}' % (self.ea(i, o), body)
        if o.type == cx.X86_OP_MEM:
            return '{u32 A=%s; u%d a=M%d(A),r; %s M%d(A)=r; FLAGS}' % (self.ea(i, o), b, b, body, b)
        g = GPR[i.reg_name(o.reg)]
        return '{u%d a=%s,r; %s %s=r; FLAGS}' % (b, g, body, g)

    def flags(self, live, bits, **e):
        std = dict(z='zf=(r==0);', s='sf=(r>>%d)&1;' % (bits - 1), p='pf=PAR(r);')
        std.update({k: '%sf=%s;' % (k, v) for k, v in e.items()})
        return ''.join(std[k] for k in 'czsop' if k in live and k in std)

    def reads(self, i):
        m = i.mnemonic
        for p in ('j', 'set', 'cmov'):
            if m.startswith(p) and m[len(p):] in CC: return frozenset(CC[m[len(p):]][0])
        if m in ('adc', 'sbb', 'rcl', 'rcr', 'cmc'): return frozenset('c')
        if m in ('pushfd', 'lahf'): return ALL
        if m.startswith('rep') and m.split()[1][:4] in ('cmps', 'scas'): return frozenset('z')
        return frozenset()

    def kills(self, i):
        m = i.mnemonic
        if m in ('shl', 'sal', 'shr', 'sar') and i.operands[-1].type == cx.X86_OP_IMM and i.operands[-1].imm & 31: return ALL
        return WRITES.get(m, frozenset())

    def build(self, entry):
        """Blocks belonging to one function: {va: (instructions, successors)}."""
        a, blocks, work = self.a, {}, [entry]
        while work:
            b = work.pop()
            if b in blocks: continue
            va, ins, succ = b, [], []
            while True:
                i = a.insns.get(va)
                if i is None or not a.sec(va): break
                ins.append(i); nxt = va + i.size; m = i.mnemonic
                if i.group(cx.X86_GRP_RET) or m in ('int3', 'hlt', 'ud2'): break
                if i.group(cx.X86_GRP_JUMP):
                    if i.operands[0].type == cx.X86_OP_IMM: succ.append(i.operands[0].imm & 0xFFFFFFFF)
                    elif va in a.table_at: succ += a.tables[a.table_at[va]]
                    if m != 'jmp': succ.append(nxt)
                    break
                va = nxt
                if va in a.leaders: succ.append(va); break
            blocks[b] = (ins, succ)
            work += [s for s in succ if s not in a.funcs or s in a.alias or s == entry]
        return blocks

    def goto(self, t, blocks):
        return 'goto L_%X;' % t if t in blocks else '{%s(c); return;}' % self.fn(t)

    def func(self, entry):
        blocks = self.build(entry)
        self.io = (self.a.sec(entry) or {}).get('name') in ('D3D', 'DSOUND')
        live = {b: frozenset() for b in blocks}
        changed = True
        while changed:
            changed = False
            for b, (ins, succ) in blocks.items():
                l = frozenset().union(*[live[s] for s in succ if s in blocks]) if succ else frozenset()
                for i in reversed(ins): l = (l - self.kills(i)) | self.reads(i)
                if l != live[b]: live[b] = l; changed = True
        out = ['void %s(Ctx*c){ /* %s */' % (self.fn(entry), self.names.get(entry, self.a.funcs.get(entry, ''))),
               'u32 cf=0,zf=0,sf=0,of=0,pf=0;(void)cf;(void)zf;(void)sf;(void)of;(void)pf;']
        order = [entry] + sorted(b for b in blocks if b != entry)
        # A loop may be waiting for another thread or an interrupt to change memory. Without a barrier the C compiler may
        # read the value once, or drop the wait altogether.
        rank = {b: n for n, b in enumerate(order)}
        heads = {t for b in order for t in blocks[b][1] if t in blocks and rank[t] <= rank[b]}
        for n, b in enumerate(order):
            ins, succ = blocks[b]
            l = frozenset().union(*[live[s] for s in succ if s in blocks]) if succ else frozenset()
            after = []
            for i in reversed(ins):
                after.append(l); l = (l - self.kills(i)) | self.reads(i)
            after.reverse()
            out.append('L_%X:;%s' % (b, '_ReadWriteBarrier();' if b in heads else ''))
            for i, lv in zip(ins, after): out.append(self.ins(i, lv, blocks))
            last = ins[-1] if ins else None
            if last is None: out.append('TRAP(0x%X);return;' % b)
            elif not last.group(cx.X86_GRP_RET) and last.mnemonic not in ('jmp', 'int3', 'hlt', 'ud2'):
                out.append(self.goto(succ[-1], blocks) if succ else 'TRAP(0x%X);return;' % b)
        return '\n'.join(out) + '\n}\n'

    def ins(self, i, live, blocks):
        if i.address in self.before: return self.before.pop(i.address) + '\n' + self.ins(i, live, blocks)
        s = self.x87(i) if i.opcode[0] in range(0xD8, 0xE0) and i.mnemonic[0] == 'f' else self.tr(i, live, blocks)
        if s is None:
            self.missing[i.mnemonic] += 1; self.where.setdefault(i.mnemonic, i.address)
            s = 'TRAP(0x%X); /* %s */' % (i.address, i.mnemonic)
        return s

    def tr(self, i, live, blocks):
        m, o, n = i.mnemonic, i.operands, len(i.operands)
        nxt = i.address + i.size
        rd = lambda k, sz=None: self.rd(i, o[k], sz)
        if m in NOP: return ';'
        if m == 'mov':
            if any(q.type == cx.X86_OP_REG and i.reg_name(q.reg) not in GPR for q in o): return None
            if self.io and o[0].type == cx.X86_OP_MEM and o[0].size == 1: return 'W8(%s,%s);' % (self.ea(i, o[0]), rd(1))
            if self.io and o[0].type == cx.X86_OP_MEM and o[0].size == 4: return 'W32(%s,%s);' % (self.ea(i, o[0]), rd(1))
            return '%s=%s;' % (rd(0), rd(1))
        if m == 'in': return 'c->eax.b.l=rt_in(c->edx.w);'
        if m == 'out': return ';'
        if m == 'lea': return '%s=%s;' % (rd(0), self.ea(i, o[1]))
        if m == 'push':
            if o[0].type == cx.X86_OP_REG and i.reg_name(o[0].reg) not in GPR: return None
            return '{u32 t=%s; c->esp.d-=4; M32(c->esp.d)=t;}' % (rd(0, 4) if o[0].type == cx.X86_OP_IMM else rd(0))
        if m == 'pop':
            if o[0].type == cx.X86_OP_REG and i.reg_name(o[0].reg) not in GPR: return None
            return '{u32 t=M32(c->esp.d); c->esp.d+=4; %s=t;}' % rd(0).replace('R32', 'M32')
        if m == 'call':
            pre = '{%sc->esp.d-=4; M32(c->esp.d)=0x%Xu; '
            if o[0].type == cx.X86_OP_IMM:
                t = o[0].imm & 0xFFFFFFFF
                if self.special.get(t) == '@setjmp': return 'GUEST_SETJMP(c);'
                return (pre % ('', nxt)) + ('%s(c);}' % self.fn(t) if t in self.a.funcs else 'TRAP(0x%X);}' % t)
            return (pre % ('u32 t=%s; ' % rd(0), nxt)) + 'CALLI(c,t);}'
        if i.group(cx.X86_GRP_RET): return '{c->esp.d+=%d; return;}' % (4 + (o[0].imm if n else 0))
        if m == 'jmp':
            if o[0].type == cx.X86_OP_IMM: return self.goto(o[0].imm & 0xFFFFFFFF, blocks)
            if i.address in self.a.table_at:
                ts = sorted(set(self.a.tables[self.a.table_at[i.address]]))
                return 'switch(%s){%s default: TRAP(0x%X); return;}' % (
                    rd(0), ' '.join('case 0x%Xu: %s' % (t, self.goto(t, blocks)) for t in ts), i.address)
            return '{CALLI(c,%s); return;}' % rd(0)
        if m[0] == 'j' and m[1:] in CC: return 'if(%s) %s' % (CC[m[1:]][1], self.goto(o[0].imm & 0xFFFFFFFF, blocks))
        if m == 'jecxz': return 'if(!c->ecx.d) %s' % self.goto(o[0].imm & 0xFFFFFFFF, blocks)
        if m[:3] == 'set' and m[3:] in CC: return '%s=(u8)(%s);' % (rd(0), CC[m[3:]][1])
        if m[:4] == 'cmov' and m[4:] in CC: return 'if(%s) %s=%s;' % (CC[m[4:]][1], rd(0), rd(1))
        if m in ('add', 'sub', 'cmp', 'and', 'or', 'xor', 'test', 'adc', 'sbb'):
            b = o[0].size * 8; y = 'u%d b=%s;' % (b, rd(1, o[0].size)); cin = ''
            if m in ('add', 'adc'):
                cin = '+k' if m == 'adc' else ''
                body = 'r=(u%d)(a+b%s);' % (b, cin)
                f = self.flags(live, b, c='((u64)a+b%s)>>%d&1' % (cin, b), o='((a^r)&(b^r))>>%d&1' % (b - 1))
            elif m in ('sub', 'cmp', 'sbb'):
                cin = '-k' if m == 'sbb' else ''
                body = 'r=(u%d)(a-b%s);' % (b, cin)
                f = self.flags(live, b, c='((u64)a<(u64)b+k)' if cin else '(a<b)', o='((a^b)&(a^r))>>%d&1' % (b - 1))
            else:
                body = 'r=(u%d)(a%sb);' % (b, {'and': '&', 'test': '&', 'or': '|', 'xor': '^'}[m])
                f = self.flags(live, b, c='0', o='0')
            if cin: y += 'u32 k=cf;'
            if m in ('cmp', 'test'): return '{u%d a=%s,r; %s%s %s}' % (b, rd(0), y, body, f) if f else ';'
            return self.rmw(i, o[0], y + body).replace('FLAGS', f)
        if m in ('inc', 'dec'):
            b = o[0].size * 8; top = 1 << (b - 1)
            f = self.flags(live - {'c'}, b, o='(r==0x%Xu)' % (top if m == 'inc' else top - 1))
            return self.rmw(i, o[0], 'r=(u%d)(a%s1);' % (b, '+' if m == 'inc' else '-')).replace('FLAGS', f)
        if m == 'neg':
            b = o[0].size * 8
            return self.rmw(i, o[0], 'r=(u%d)(0-a);' % b).replace('FLAGS', self.flags(live, b, c='(a!=0)', o='(a&r)>>%d&1' % (b - 1)))
        if m == 'not': return self.rmw(i, o[0], 'r=(u%d)~a;' % (o[0].size * 8)).replace('FLAGS', '')
        if m in ('shl', 'sal', 'shr', 'sar'):
            b = o[0].size * 8; k = 'u32 n=(%s)&31;' % (rd(1) if n > 1 else '1')
            if m in ('shl', 'sal'): e, cf, of = '(u%d)((u64)a<<n)' % b, '(((u64)a<<n)>>%d)&1' % b, '((r>>%d)&1)^cf' % (b - 1)
            elif m == 'shr': e, cf, of = '(u%d)((u64)a>>n)' % b, '((u64)a>>(n-1))&1', 'a>>%d&1' % (b - 1)
            else: e, cf, of = '(u%d)((i64)(i%d)a>>n)' % (b, b), '((i64)(i%d)a>>(n-1))&1' % b, '0'
            f = self.flags(live | ({'c'} if 'o' in live else set()), b, c=cf, o=of)
            return self.rmw(i, o[0], k + 'r=%s;' % e).replace('FLAGS', 'if(n){%s}' % f if f else '')
        if m in ('rol', 'ror', 'rcl', 'rcr'):
            b = o[0].size * 8
            return self.rmw(i, o[0], 'r=(u%d)%s%d(a,%s,&cf);' % (b, m, b, rd(1) if n > 1 else '1')).replace('FLAGS', '')
        if m in ('shld', 'shrd'):
            return self.rmw(i, o[0], 'r=%s32(a,%s,%s,&cf);' % (m, rd(1), rd(2))).replace('FLAGS', self.flags(live - {'c', 'o'}, 32))
        if m in ('movzx', 'movsx'):
            b = o[1].size * 8
            return '%s=%s%s;' % (rd(0), '(u32)(i32)(i%d)' % b if m == 'movsx' else '', rd(1))
        if m == 'cdq': return 'c->edx.d=(u32)((i32)c->eax.d>>31);'
        if m == 'cwde': return 'c->eax.d=(u32)(i32)(i16)c->eax.w;'
        if m == 'cbw': return 'c->eax.w=(u16)(i16)(i8)c->eax.b.l;'
        if m == 'cwd': return 'c->edx.w=(u16)((i16)c->eax.w>>15);'
        if m == 'imul' and n > 1:
            b = o[0].size * 8
            x, y = (rd(0), rd(1)) if n == 2 else (rd(1), rd(2, o[0].size))
            f = ''.join('%sf=(t!=(i%d)t);' % (k, b) for k in 'co' if k in live)
            return '{i64 t=(i64)(i%d)%s*(i%d)%s; %s=(u%d)t; %s}' % (b, x, b, y, rd(0), b, f)
        if m in ('mul', 'imul', 'div', 'idiv'):
            return '%s%d(c,%s%s);' % (m, o[0].size * 8, rd(0), ',&cf,&of' if m in ('mul', 'imul') else '')
        if m == 'xchg': return '{u32 t=%s; %s=%s; %s=t;}' % (rd(0), rd(0), rd(1), rd(1)) if o[0].type != cx.X86_OP_MEM else \
            '{u32 A=%s; u32 t=M%d(A); M%d(A)=%s; %s=t;}' % (self.ea(i, o[0]), o[0].size * 8, o[0].size * 8, rd(1), rd(1))
        if m == 'cmpxchg' and o[0].type == cx.X86_OP_MEM and o[0].size == 4: # atomic on the host too: several host threads run guest code
            return '{u32 A=%s; u32 a=c->eax.d; u32 b=_InterlockedCompareExchange((volatile long*)P(A),%s,a); u32 r=a-b; zf=(r==0); cf=a<b; sf=r>>31; of=((a^b)&(a^r))>>31; pf=!(__popcnt(r&255)&1); if(!zf) c->eax.d=b;}' % (self.ea(i, o[0]), rd(1))
        if m == 'leave': return '{c->esp.d=c->ebp.d; c->ebp.d=M32(c->esp.d); c->esp.d+=4;}'
        if m == 'bsf': return '{u32 t=%s; zf=!t; if(t){unsigned long k; _BitScanForward(&k,t); %s=k;}}' % (rd(1), rd(0))
        if m == 'bsr': return '{u32 t=%s; zf=!t; if(t){unsigned long k; _BitScanReverse(&k,t); %s=k;}}' % (rd(1), rd(0))
        if m == 'bswap': return '%s=_byteswap_ulong(%s);' % (rd(0), rd(0))
        if m == 'cld': return 'c->df=0;'
        if m == 'std': return 'c->df=1;'
        if m == 'sahf': return '{u8 t=c->eax.b.h; cf=t&1; pf=t>>2&1; zf=t>>6&1; sf=t>>7&1;}'
        if m == 'xlatb': return 'c->eax.b.l=M8((u32)(c->ebx.d+c->eax.b.l));'
        if m == 'pushfd': return '{c->esp.d-=4; M32(c->esp.d)=0x202u|cf|pf<<2|zf<<6|sf<<7|c->df<<10|of<<11;}'
        if m == 'popfd': return '{u32 t=M32(c->esp.d); c->esp.d+=4; cf=t&1; pf=t>>2&1; zf=t>>6&1; sf=t>>7&1; c->df=t>>10&1; of=t>>11&1;}'
        if m == 'cpuid': return 'rt_cpuid(c);'
        if m == 'rdtsc': return '{u64 t=rt_tsc(); c->eax.d=(u32)t; c->edx.d=(u32)(t>>32);}'
        w = m.split()
        if w[-1][:-1] in ('movs', 'stos', 'lods', 'cmps', 'scas') and w[-1][-1] in 'bwd' and (len(w) > 1 or n == 0 or i.opcode[0] != 0x0F):
            sz = {'b': 8, 'w': 16, 'd': 32}[w[-1][-1]]; k = w[-1][:-1]
            if k in ('cmps', 'scas'): return '%s%d(c,%d,&cf,&zf,&sf,&of,&pf);' % (k, sz, 0 if len(w) == 1 else 1 if w[0] in ('repe', 'rep') else 2)
            return '%s%d(c,%d);' % (k, sz, len(w) > 1)
        return self.simd(i, m, o, n)

    def x(self, i, o, scalar=False):
        if o.type == cx.X86_OP_REG: return 'c->x[%s]' % i.reg_name(o.reg)[3:]
        return ('_mm_load_ss' if scalar else '_mm_loadu_ps') + '((float*)P(%s))' % self.ea(i, o)

    def mm(self, i, o):
        if o.type == cx.X86_OP_REG: return 'c->mm[%s]' % i.reg_name(o.reg)[2:]
        return 'M64(%s)' % self.ea(i, o)

    def simd(self, i, m, o, n):
        if n == 0: return None
        mem = [q.type == cx.X86_OP_MEM for q in o]
        P = lambda k, t='float': '((%s*)P(%s))' % (t, self.ea(i, o[k]))
        X = lambda k, s=False: self.x(i, o[k], s)
        if m in ('movups', 'movaps', 'movntps'): return '_mm_storeu_ps(%s,%s);' % (P(0), X(1)) if mem[0] else '%s=%s;' % (X(0), X(1))
        if m == 'movss':
            if mem[0]: return '_mm_store_ss(%s,%s);' % (P(0), X(1))
            return '%s=%s;' % (X(0), X(1, True)) if mem[1] else '%s=_mm_move_ss(%s,%s);' % (X(0), X(0), X(1))
        if m in ('movhps', 'movlps'):
            k = m[3]
            return '_mm_store%s_pi(%s,%s);' % (k, P(0, '__m64'), X(1)) if mem[0] else '%s=_mm_load%s_pi(%s,%s);' % (X(0), k, X(0), P(1, '__m64'))
        if m in ('movhlps', 'movlhps'): return '%s=_mm_move%s_ps(%s,%s);' % (X(0), 'hl' if m == 'movhlps' else 'lh', X(0), X(1))
        if m == 'shufps': return '%s=_mm_shuffle_ps(%s,%s,%d);' % (X(0), X(0), X(1), o[2].imm & 255)
        if m in SSE2OP: return '%s=_mm_%s(%s,%s);' % (X(0), SSE2OP[m], X(0), X(1, m.endswith('ss')))
        if m in SSE1OP: return '%s=_mm_%s(%s);' % (X(0), SSE1OP[m], X(1))
        if m in SSES1: return '%s=_mm_move_ss(%s,_mm_%s(%s));' % (X(0), X(0), SSES1[m], X(1, True))
        if m[:3] == 'cmp' and m[-2:] in ('ps', 'ss') and m[3:-2] in CMPPS:
            return '%s=_mm_%s_%s(%s,%s);' % (X(0), CMPPS[m[3:-2]], m[-2:], X(0), X(1, m[-2:] == 'ss'))
        if m in ('comiss', 'ucomiss'):
            return '{float a=_mm_cvtss_f32(%s),b=_mm_cvtss_f32(%s); u32 u=(a!=a)||(b!=b); zf=u||a==b; cf=u||a<b; pf=u; sf=of=0;}' % (X(0), X(1, True))
        if m == 'movmskps': return '%s=(u32)_mm_movemask_ps(%s);' % (self.rd(i, o[0]), X(1))
        if m == 'cvtsi2ss': return '%s=_mm_cvtsi32_ss(%s,(i32)%s);' % (X(0), X(0), self.rd(i, o[1]))
        if m in ('cvttss2si', 'cvtss2si'): return '%s=(u32)_mm_%s_si32(%s);' % (self.rd(i, o[0]), 'cvttss' if 'tt' in m else 'cvtss', X(1, True))
        if m in ('ldmxcsr', 'stmxcsr'): return '_mm_setcsr(%s);' % self.rd(i, o[0]) if m[0] == 'l' else '%s=_mm_getcsr();' % self.rd(i, o[0])
        # MMX registers are kept as 64-bit integers and computed with SSE2.
        isxmm = any(q.type == cx.X86_OP_REG and i.reg_name(q.reg).startswith('xmm') for q in o)
        if isxmm: return None
        M = lambda k: self.mm(i, o[k]); Q = '%s=(u64)_mm_cvtsi128_si64(%s);'; I = lambda k: '_mm_cvtsi64_si128((i64)%s)' % M(k)
        ism = lambda k: o[k].type == cx.X86_OP_REG and i.reg_name(o[k].reg).startswith('mm')
        if m in ('movq', 'movntq'): return '%s=%s;' % (M(0), M(1))
        if m == 'movd': return '%s=%s;' % (M(0), self.rd(i, o[1])) if ism(0) else '%s=(u32)%s;' % (self.rd(i, o[0]), M(1))
        if m in MMX: return Q % (M(0), '_mm_%s(%s,%s)' % (MMX[m], I(0), I(1)))
        if m in MMXHI: return Q % (M(0), '_mm_srli_si128(_mm_%s(%s,%s),8)' % (MMXHI[m], I(0), I(1)))
        if m in MMXPK: return Q % (M(0), '_mm_%s(_mm_unpacklo_epi64(%s,%s),_mm_setzero_si128())' % (MMXPK[m], I(0), I(1)))
        if m in MMXSH:
            k = '_mm_cvtsi32_si128(%d)' % (o[1].imm & 255) if o[1].type == cx.X86_OP_IMM else I(1)
            return Q % (M(0), '_mm_%s(%s,%s)' % (MMXSH[m], I(0), k))
        if m == 'pshufw': return Q % (M(0), '_mm_shufflelo_epi16(%s,%d)' % (I(1), o[2].imm & 255))
        if m == 'pinsrw': return Q % (M(0), '_mm_insert_epi16(%s,(int)%s,%d)' % (I(0), self.rd(i, o[1]), o[2].imm & 3))
        if m == 'pextrw': return '%s=(u32)_mm_extract_epi16(%s,%d);' % (self.rd(i, o[0]), I(1), o[2].imm & 3)
        if m == 'pmovmskb': return '%s=(u32)_mm_movemask_epi8(%s)&255;' % (self.rd(i, o[0]), I(1))
        if m == 'maskmovq': return 'rt_maskmovq(c->edi.d,%s,%s);' % (M(0), M(1))
        return None

    def x87(self, i):
        op, rm = i.opcode[0], i.modrm; reg, r = rm >> 3 & 7, rm & 7
        def arith(dst, a, k, b, pop=''):
            f = FP[k]
            if f[0] == 'r': a, b, f = b, a, f[1]
            return '%s=FPC(%s%s%s);%s' % (dst, a, f, b, pop)
        if rm < 0xC0:
            e = self.ea(i, next(q for q in i.operands if q.type == cx.X86_OP_MEM))
            if op in (0xD8, 0xDC, 0xDA, 0xDE):
                v = {0xD8: 'MF32(%s)', 0xDC: 'MF64(%s)', 0xDA: '(double)(i32)M32(%s)', 0xDE: '(double)(i16)M16(%s)'}[op] % e
                if reg in (2, 3): return 'FCOM(c,ST(0),%s);%s' % (v, 'POP();' if reg == 3 else '')
                return arith('ST(0)', 'ST(0)', reg, v)
            t = {(0xD9, 0): 'PUSH(MF32(%s));', (0xD9, 2): 'MF32(%s)=(float)ST(0);', (0xD9, 3): 'MF32(%s)=(float)ST(0);POP();',
                 (0xD9, 5): 'c->fcw=M16(%s);', (0xD9, 7): 'M16(%s)=c->fcw;', (0xD9, 4): 'rt_fldenv(c,%s);', (0xD9, 6): 'rt_fnstenv(c,%s);',
                 (0xDB, 0): 'PUSH((double)(i32)M32(%s));', (0xDB, 1): 'M32(%s)=(u32)(i32)F2I(ST(0));POP();',
                 (0xDB, 2): 'M32(%s)=(u32)FIST32(c,ST(0));', (0xDB, 3): 'M32(%s)=(u32)FIST32(c,ST(0));POP();',
                 (0xDB, 5): 'PUSH(rt_ld80(%s));', (0xDB, 7): 'rt_st80(%s,ST(0));POP();',
                 (0xDD, 0): 'PUSH(MF64(%s));', (0xDD, 2): 'MF64(%s)=ST(0);', (0xDD, 3): 'MF64(%s)=ST(0);POP();',
                 (0xDD, 1): 'M64(%s)=(u64)F2I(ST(0));POP();', (0xDD, 4): 'rt_frstor(c,%s);', (0xDD, 6): 'rt_fnsave(c,%s);',
                 (0xDD, 7): 'M16(%s)=FSW(c);', (0xDF, 0): 'PUSH((double)(i16)M16(%s));', (0xDF, 2): 'M16(%s)=(u16)FIST32(c,ST(0));',
                 (0xDF, 3): 'M16(%s)=(u16)FIST32(c,ST(0));POP();', (0xDF, 5): 'PUSH((double)(i64)M64(%s));',
                 (0xDF, 7): 'M64(%s)=(u64)FIST64(c,ST(0));POP();'}.get((op, reg))
            return t and t % e
        if op == 0xD8:
            return 'FCOM(c,ST(0),ST(%d));%s' % (r, 'POP();' if reg == 3 else '') if reg in (2, 3) else arith('ST(0)', 'ST(0)', reg, 'ST(%d)' % r)
        if op in (0xDC, 0xDE) and reg not in (2, 3):
            # Register forms swap the sense of the reversed subtract and divide.
            return arith('ST(%d)' % r, 'ST(%d)' % r, reg ^ (1 if reg >= 4 else 0), 'ST(0)', 'POP();' if op == 0xDE else '')
        if rm == 0xD9 and op == 0xDE or rm == 0xE9 and op == 0xDA: return 'FCOM(c,ST(0),ST(1));POP();POP();'
        if op == 0xDF and rm == 0xE0: return 'c->eax.w=FSW(c);'
        if op == 0xDB: return {0xE2: 'c->cc=0;', 0xE3: 'rt_fninit(c);'}.get(rm)
        if op == 0xDD: return {0: ';', 2: 'ST(%d)=ST(0);' % r, 3: 'ST(%d)=ST(0);POP();' % r, 4: 'FCOM(c,ST(0),ST(%d));' % r,
                               5: 'FCOM(c,ST(0),ST(%d));POP();' % r}.get(reg)
        if op == 0xD9:
            if reg == 0: return '{double t=ST(%d); PUSH(t);}' % r
            if reg == 1: return '{double t=ST(0); ST(0)=ST(%d); ST(%d)=t;}' % (r, r)
            return {0xD0: ';', 0xE0: 'ST(0)=-ST(0);', 0xE1: 'ST(0)=fabs(ST(0));', 0xE4: 'FCOM(c,ST(0),0.0);', 0xE5: 'rt_fxam(c);',
                    0xE8: 'PUSH(1.0);', 0xE9: 'PUSH(3.3219280948873623);', 0xEA: 'PUSH(1.4426950408889634);', 0xEB: 'PUSH(3.1415926535897932);',
                    0xEC: 'PUSH(0.30102999566398120);', 0xED: 'PUSH(0.69314718055994531);', 0xEE: 'PUSH(0.0);',
                    0xF0: 'ST(0)=exp2(ST(0))-1.0;', 0xF1: 'ST(1)=ST(1)*log2(ST(0));POP();', 0xF2: 'ST(0)=tan(ST(0));PUSH(1.0);c->cc&=~0x400;',
                    0xF3: 'ST(1)=atan2(ST(1),ST(0));POP();', 0xF5: 'rt_fprem(c,1);', 0xF6: 'c->top=(c->top-1)&7;', 0xF7: 'c->top=(c->top+1)&7;',
                    0xF8: 'rt_fprem(c,0);', 0xF9: 'ST(1)=ST(1)*log1p(ST(0))*1.4426950408889634;POP();', 0xFA: 'ST(0)=FPC(sqrt(ST(0)));',
                    0xFB: '{double t=ST(0); ST(0)=sin(t); PUSH(cos(t)); c->cc&=~0x400;}', 0xFC: 'ST(0)=FRND(c,ST(0));',
                    0xFD: 'ST(0)=ldexp(ST(0),(int)ST(1));', 0xFE: 'ST(0)=sin(ST(0));c->cc&=~0x400;', 0xFF: 'ST(0)=cos(ST(0));c->cc&=~0x400;'}.get(rm)
        return None

if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('xbe'); ap.add_argument('out')
    ap.add_argument('--overrides', help='file of "address name" lines implemented by the runtime')
    ap.add_argument('--files', type=int, default=40)
    p = ap.parse_args()
    over, special, patch, before = {}, {}, {}, {}
    if p.overrides:
        for l in open(p.overrides):
            l = l.split('#')[0].split(None, 1)
            if len(l) == 2 and l[1][0] == '=': patch[int(l[0], 16)] = '(%s)' % l[1][1:].strip(); continue  # address =expr: replaces that instruction's constant
            if len(l) == 2 and l[1][0] == '{': before[int(l[0], 16)] = l[1].strip(); continue  # address {code}: runs before that instruction
            l = ' '.join(l).split()
            if len(l) >= 2: (special if l[1][0] == '@' else over)[int(l[0], 16)] = l[1]
    a = Analysis(Xbe(p.xbe)); a.run(); a.gaps(); a.explore_later.clear()
    g = Gen(a, over, over); g.special = special; g.patch = patch; g.before = before
    os.makedirs(p.out, exist_ok=True)
    fs = sorted(a.funcs)
    body = [(f, g.func(f)) for f in fs if f not in over]
    if before: sys.exit('no instruction at ' + ', '.join('%x' % v for v in before))
    total = sum(len(b) for _, b in body); per = total // p.files + 1
    chunk, size, k = [], 0, 0
    def save(name, text):
        # Leave unchanged files alone so only affected code is rebuilt.
        path = os.path.join(p.out, name)
        if not os.path.exists(path) or open(path).read() != text: open(path, 'w').write(text)
    def flush():
        global chunk, size, k
        save('code_%02d.c' % k, '#include "cpu.h"\n#include "funcs.h"\n' + '\n'.join(chunk))
        chunk, size, k = [], 0, k + 1
    for _, b in body:
        chunk.append(b); size += len(b)
        if size >= per: flush()
    if chunk: flush()
    save('funcs.h', '#pragma once\n' + ''.join('void f_%08X(Ctx*c);\n' % f for f in fs))
    save('table.c', '#include "cpu.h"\n#include "funcs.h"\nconst FuncEntry g_funcs[]={\n' + ''.join('{0x%Xu,f_%08X},\n' % (f, f) for f in fs) +
                '};\nconst u32 g_nfuncs=%d;\n' % len(fs) + ''.join('void %s(Ctx*c); void f_%08X(Ctx*c){%s(c);}\n' % (n, f, n) for f, n in over.items() if f in a.funcs))
    print('%d functions, %d files, %.1f MB of C' % (len(body), k, total / 1e6))
    print('untranslated instructions: %d' % sum(g.missing.values()))
    for m, n in g.missing.most_common(): print('  %-10s %4d first at %#x in %s' % (m, n, g.where[m], (a.sec(g.where[m]) or {}).get('name')))
