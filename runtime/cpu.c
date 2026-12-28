#include "cpu.h"
void rt_cpuid(Ctx *c) { /* Pentium III, as fitted to the console */
    if (c->eax.d == 0) { c->eax.d = 2; c->ebx.d = 0x756E6547; c->edx.d = 0x49656E69; c->ecx.d = 0x6C65746E; }
    else { c->eax.d = 0x68A; c->ebx.d = 0; c->ecx.d = 0; c->edx.d = 0x0383F9FF; }
}
void rt_fninit(Ctx *c) { c->fcw = 0x37F; c->cc = 0; c->top = 0; }
void rt_fxam(Ctx *c) {
    double v = ST(0); u32 s = signbit(v) ? 0x200 : 0;
    c->cc = s | (isnan(v) ? 0x100 : isinf(v) ? 0x500 : v == 0 ? 0x4000 : 0x400);
}
void rt_fprem(Ctx *c, int nearest) {
    double a = ST(0), b = ST(1); int q = 0;
    double r = nearest ? remquo(a, b, &q) : fmod(a, b);
    if (!nearest) q = (int)fmod(trunc(a / b), 8.0);
    if (q < 0) q = -q;
    ST(0) = r; c->cc = (q & 4 ? 0x100 : 0) | (q & 2 ? 0x4000 : 0) | (q & 1 ? 0x200 : 0);
}
void rt_fnstenv(Ctx *c, u32 a) { memset(P(a), 0, 28); M32(a) = c->fcw; M32(a + 4) = FSW(c); M32(a + 8) = 0; }
void rt_fldenv(Ctx *c, u32 a) { c->fcw = M16(a); c->cc = M16(a + 4) & 0x4700; c->top = M16(a + 4) >> 11 & 7; }
void rt_fnsave(Ctx *c, u32 a) { rt_fnstenv(c, a); for (int i = 0; i < 8; i++) rt_st80(a + 28 + 10 * i, ST(i)); rt_fninit(c); }
void rt_frstor(Ctx *c, u32 a) { rt_fldenv(c, a); for (int i = 0; i < 8; i++) ST(i) = rt_ld80(a + 28 + 10 * i); }
double rt_ld80(u32 a) {
    u64 m = M64(a); u32 se = M16(a + 8), e = se & 0x7FFF; double v;
    if (e == 0x7FFF) v = m << 1 ? NAN : INFINITY; else v = m ? ldexp((double)m, (int)e - 16383 - 63) : 0.0;
    return se & 0x8000 ? -v : v;
}
void rt_st80(u32 a, double v) {
    u16 s = signbit(v) ? 0x8000 : 0; int e; v = fabs(v);
    if (isnan(v)) { M64(a) = 0xC000000000000000ull; M16(a + 8) = s | 0x7FFF; }
    else if (isinf(v)) { M64(a) = 0x8000000000000000ull; M16(a + 8) = s | 0x7FFF; }
    else if (v == 0) { M64(a) = 0; M16(a + 8) = s; }
    else { double f = frexp(v, &e); M64(a) = (u64)ldexp(f, 64); M16(a + 8) = (u16)(s | (e + 16382)); }
}
void rt_maskmovq(u32 d, u64 v, u64 m) { for (int i = 0; i < 8; i++) if (m >> (8 * i + 7) & 1) M8(d + i) = (u8)(v >> 8 * i); }
