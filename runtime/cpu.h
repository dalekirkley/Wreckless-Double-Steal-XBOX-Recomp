/* Guest CPU state and the primitives used by translated code. */
#pragma once
#include <stdint.h>
#include <math.h>
#include <string.h>
#include <intrin.h>
#include <setjmp.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t i8; typedef int16_t i16; typedef int32_t i32; typedef int64_t i64;

/* The guest's 4 GB address space is reserved at a fixed host address. */
#define GUEST_BASE 0x200000000ull
#define P(a)   ((void*)(GUEST_BASE + (u32)(a)))
#define M8(a)  (*(u8*)P(a))
#define M16(a) (*(u16*)P(a))
#define M32(a) (*(u32*)P(a))
#define M64(a) (*(u64*)P(a))
#define MF32(a) (*(float*)P(a))
#define MF64(a) (*(double*)P(a))

typedef union { u32 d; u16 w; struct { u8 l, h; } b; } Reg;
typedef struct Ctx {
    Reg eax, ecx, edx, ebx, esp, ebp, esi, edi;
    u32 fs, df, top, cc;
    u16 fcw, pad[3];
    double st[8];
    u64 mm[8];
    __declspec(align(16)) __m128 x[8];
    void *thread;
} Ctx;
typedef void (*GuestFn)(Ctx *);
typedef struct { u32 va; GuestFn fn; } FuncEntry;
extern const FuncEntry g_funcs[]; extern const u32 g_nfuncs;

/* Byte writes from the graphics and sound libraries. The audio codec's channel reset bit clears itself at once. */
static __forceinline void W8(u32 a, u8 v) { if ((a & 0xFFFFFE0Fu) == 0xFEC0000Bu) v &= (u8)~2; M8(a) = v; }
#define CODE_LO 0x10000u
#define CODE_HI 0x200000u
extern GuestFn g_dispatch[CODE_HI - CODE_LO];
void rt_calli_slow(Ctx *c, u32 va);
void rt_trap(Ctx *c, u32 va);
static __forceinline void CALLI(Ctx *c, u32 va) {
    u32 o = va - CODE_LO;
    if (o < CODE_HI - CODE_LO && g_dispatch[o]) g_dispatch[o](c); else rt_calli_slow(c, va);
}
#define TRAP(va) rt_trap(c, va)

/* Hardware registers live at 0xFD000000 (GPU) and 0xFE800000 (audio). */
u32 io_read(u32 a); void io_write(u32 a, u32 v); u8 rt_in(u16 port);
static __forceinline u32 R32(u32 a) { return a >= 0xFD000000u ? io_read(a) : *(volatile u32*)P(a); }
static __forceinline void W32(u32 a, u32 v) { if (a >= 0xFD000000u) io_write(a, v); else M32(a) = v; }

/* Picture rate during missions. The original does two logic steps of 1/60 s for each picture. See rt_picture and config/us.txt. */
extern u32 g_pace, g_wait, g_late, g_tick; void rt_picture(Ctx *c); int rt_keep_once(u32 slot);
/* Display settings in the game's menus. See settings.cpp. */
void rt_pause_table(Ctx *c); void rt_pause_sub(Ctx *c); void rt_menu_list(Ctx *c); int rt_menu_option(Ctx *c); void rt_front_input(Ctx *c); void rt_front_draw(Ctx *c, int main); void rt_menu_pad(Ctx *c); int rt_menu_enter(Ctx *c);

void rt_cpuid(Ctx *c); u64 rt_tsc(void);
void rt_fninit(Ctx *c); void rt_fxam(Ctx *c); void rt_fprem(Ctx *c, int nearest);
void rt_fldenv(Ctx *c, u32 a); void rt_fnstenv(Ctx *c, u32 a); void rt_frstor(Ctx *c, u32 a); void rt_fnsave(Ctx *c, u32 a);
double rt_ld80(u32 a); void rt_st80(u32 a, double v);
void rt_maskmovq(u32 dst, u64 v, u64 mask);

static __forceinline u32 PAR(u32 r) { return !(__popcnt(r & 255) & 1); }

/* setjmp must run in the translated function's own host frame. */
typedef struct JmpSlot { jmp_buf buf; Ctx saved; u32 seh; } JmpSlot;
JmpSlot *rt_jmpslot(Ctx *c, u32 guest_buf);
#define GUEST_SETJMP(c) do { JmpSlot *s_ = rt_jmpslot(c, M32((c)->esp.d)); if (!setjmp(s_->buf)) (c)->eax.d = 0; } while (0)

/* x87: values are kept as doubles, matching the 53-bit precision the CRT selects. */
#define ST(i) c->st[(c->top + (i)) & 7]
#define PUSH(v) do { double v_ = (v); c->top = (c->top - 1) & 7; c->st[c->top] = v_; } while (0)
#define POP() (c->top = (c->top + 1) & 7)
#define FPC(v) (v)
#define FSW(c) ((u16)((c)->cc | (c)->top << 11))
static __forceinline void FCOM(Ctx *c, double a, double b) {
    c->cc = (a != a || b != b) ? 0x4500 : a < b ? 0x100 : a == b ? 0x4000 : 0;
}
static __forceinline double FRND(Ctx *c, double v) {
    switch (c->fcw >> 10 & 3) { case 0: return nearbyint(v); case 1: return floor(v); case 2: return ceil(v); default: return trunc(v); }
}
static __forceinline i64 F2I(double v) { return _mm_cvttsd_si64(_mm_set_sd(v)); }
static __forceinline i64 FIST64(Ctx *c, double v) { return F2I(FRND(c, v)); }
static __forceinline i32 FIST32(Ctx *c, double v) { return _mm_cvttsd_si32(_mm_set_sd(FRND(c, v))); }

#define ROT(b) \
static __forceinline u##b rol##b(u##b a, u32 n, u32 *cf) { n &= 31; if (!n) return a; u32 k = n % b; u##b r = k ? (u##b)(a << k | a >> (b - k)) : a; *cf = r & 1; return r; } \
static __forceinline u##b ror##b(u##b a, u32 n, u32 *cf) { n &= 31; if (!n) return a; u32 k = n % b; u##b r = k ? (u##b)(a >> k | a << (b - k)) : a; *cf = r >> (b - 1) & 1; return r; } \
static __forceinline u##b rcl##b(u##b a, u32 n, u32 *cf) { for (n = (n & 31) % (b + 1); n; n--) { u32 t = a >> (b - 1) & 1; a = (u##b)(a << 1 | *cf); *cf = t; } return a; } \
static __forceinline u##b rcr##b(u##b a, u32 n, u32 *cf) { for (n = (n & 31) % (b + 1); n; n--) { u32 t = a & 1; a = (u##b)(a >> 1 | (u##b)*cf << (b - 1)); *cf = t; } return a; }
ROT(8) ROT(16) ROT(32)
static __forceinline u32 shld32(u32 a, u32 b, u32 n, u32 *cf) { n &= 31; if (!n) return a; *cf = a >> (32 - n) & 1; return a << n | b >> (32 - n); }
static __forceinline u32 shrd32(u32 a, u32 b, u32 n, u32 *cf) { n &= 31; if (!n) return a; *cf = a >> (n - 1) & 1; return a >> n | b << (32 - n); }

static __forceinline void mul32(Ctx *c, u32 v, u32 *cf, u32 *of) { u64 t = (u64)c->eax.d * v; c->eax.d = (u32)t; c->edx.d = (u32)(t >> 32); *cf = *of = c->edx.d != 0; }
static __forceinline void mul16(Ctx *c, u16 v, u32 *cf, u32 *of) { u32 t = (u32)c->eax.w * v; c->eax.w = (u16)t; c->edx.w = (u16)(t >> 16); *cf = *of = c->edx.w != 0; }
static __forceinline void mul8(Ctx *c, u8 v, u32 *cf, u32 *of) { c->eax.w = (u16)(c->eax.b.l * v); *cf = *of = c->eax.b.h != 0; }
static __forceinline void imul32(Ctx *c, u32 v, u32 *cf, u32 *of) { i64 t = (i64)(i32)c->eax.d * (i32)v; c->eax.d = (u32)t; c->edx.d = (u32)(t >> 32); *cf = *of = t != (i32)t; }
static __forceinline void imul16(Ctx *c, u16 v, u32 *cf, u32 *of) { i32 t = (i32)(i16)c->eax.w * (i16)v; c->eax.w = (u16)t; c->edx.w = (u16)(t >> 16); *cf = *of = t != (i16)t; }
static __forceinline void imul8(Ctx *c, u8 v, u32 *cf, u32 *of) { i32 t = (i32)(i8)c->eax.b.l * (i8)v; c->eax.w = (u16)t; *cf = *of = t != (i8)t; }
static __forceinline void div32(Ctx *c, u32 v) { u64 t = (u64)c->edx.d << 32 | c->eax.d; c->eax.d = (u32)(t / v); c->edx.d = (u32)(t % v); }
static __forceinline void div16(Ctx *c, u16 v) { u32 t = (u32)c->edx.w << 16 | c->eax.w; c->eax.w = (u16)(t / v); c->edx.w = (u16)(t % v); }
static __forceinline void div8(Ctx *c, u8 v) { u32 t = c->eax.w; c->eax.b.l = (u8)(t / v); c->eax.b.h = (u8)(t % v); }
static __forceinline void idiv32(Ctx *c, u32 v) { i64 t = (i64)((u64)c->edx.d << 32 | c->eax.d); c->eax.d = (u32)(t / (i32)v); c->edx.d = (u32)(t % (i32)v); }
static __forceinline void idiv16(Ctx *c, u16 v) { i32 t = (i32)((u32)c->edx.w << 16 | c->eax.w); c->eax.w = (u16)(t / (i16)v); c->edx.w = (u16)(t % (i16)v); }
static __forceinline void idiv8(Ctx *c, u8 v) { i32 t = (i16)c->eax.w; c->eax.b.l = (u8)(t / (i8)v); c->eax.b.h = (u8)(t % (i8)v); }

/* String instructions. */
#define STR(b) \
static __inline void movs##b(Ctx *c, int rep) { u32 n = rep ? c->ecx.d : 1, k = b / 8, s = c->esi.d, d = c->edi.d; \
    if (!c->df && (u32)(d - s) >= n * k && (u32)(s - d) >= n * k) { memcpy(P(d), P(s), (size_t)n * k); s += n * k; d += n * k; } \
    else { i32 j = c->df ? -(i32)k : (i32)k; while (n--) { M##b(d) = M##b(s); s += j; d += j; } } \
    c->esi.d = s; c->edi.d = d; if (rep) c->ecx.d = 0; } \
static __inline void stos##b(Ctx *c, int rep) { u32 n = rep ? c->ecx.d : 1, d = c->edi.d; i32 j = c->df ? -(b / 8) : b / 8; u##b v = (u##b)c->eax.d; \
    while (n--) { M##b(d) = v; d += j; } c->edi.d = d; if (rep) c->ecx.d = 0; } \
static __inline void cmpf##b(u##b x, u##b y, u32 *cf, u32 *zf, u32 *sf, u32 *of, u32 *pf) { u##b r = (u##b)(x - y); \
    *cf = x < y; *zf = !r; *sf = r >> (b - 1) & 1; *of = ((x ^ y) & (x ^ r)) >> (b - 1) & 1; *pf = PAR(r); } \
static __inline void cmps##b(Ctx *c, int rep, u32 *cf, u32 *zf, u32 *sf, u32 *of, u32 *pf) { i32 j = c->df ? -(b / 8) : b / 8; \
    if (rep && !c->ecx.d) return; \
    do { cmpf##b(M##b(c->esi.d), M##b(c->edi.d), cf, zf, sf, of, pf); c->esi.d += j; c->edi.d += j; \
    } while (rep && --c->ecx.d && *zf == (rep == 1)); } \
static __inline void scas##b(Ctx *c, int rep, u32 *cf, u32 *zf, u32 *sf, u32 *of, u32 *pf) { i32 j = c->df ? -(b / 8) : b / 8; \
    if (rep && !c->ecx.d) return; \
    do { cmpf##b((u##b)c->eax.d, M##b(c->edi.d), cf, zf, sf, of, pf); c->edi.d += j; } while (rep && --c->ecx.d && *zf == (rep == 1)); }
STR(8) STR(16) STR(32)
static __inline void lods8(Ctx *c, int rep) { (void)rep; c->eax.b.l = M8(c->esi.d); c->esi.d += c->df ? -1 : 1; }
static __inline void lods16(Ctx *c, int rep) { (void)rep; c->eax.w = M16(c->esi.d); c->esi.d += c->df ? -2 : 2; }
static __inline void lods32(Ctx *c, int rep) { (void)rep; c->eax.d = M32(c->esi.d); c->esi.d += c->df ? -4 : 4; }
#ifdef __cplusplus
}
#endif
