// NV2A front end: registers, interrupts and the command-buffer reader.
#include "rt.h"
#include <mmsystem.h>
#include <timeapi.h>
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <vector>
#define REG(a) M32(0xFD000000u + (a))
enum { PMC_INTR = 0x100, PFIFO_INTR = 0x2100, PGRAPH_INTR = 0x400100, NSOURCE = 0x400108, TRAP_ADDR = 0x400704, TRAP_DATA = 0x400708, PCRTC_INTR = 0x600100, PCRTC_EN = 0x600140,
       PCRTC_START = 0x600800, USER_PUT = 0x800040, USER_GET = 0x800044, USER_REF = 0x800048 };
static CRITICAL_SECTION g_cs; static std::atomic<u32> g_frames, g_words; static std::map<u32, u32> g_seen; static u32 g_state[8][0x800], g_semaphore, g_report;
static void raise_irq(u32 reg, u32 bit) { EnterCriticalSection(&g_cs); REG(reg) |= bit; LeaveCriticalSection(&g_cs); kernel_isr(); }
static u32 pending() { return (REG(PCRTC_INTR) & REG(PCRTC_EN) ? 1u << 24 : 0) | (REG(PGRAPH_INTR) ? 1u << 12 : 0) | (REG(PFIFO_INTR) ? 1u << 8 : 0); }
extern "C" u32 io_read(u32 a) {
    if (a >= 0xFE000000) return M32(a);
    u32 r = a & 0xFFFFFF;
    switch (r) {
    case 0x000000: return 0x02A000A1; case PMC_INTR: return pending();
    case 0x002400: return 0x10; case 0x003214: return 0x10; case 0x003220: return REG(r) & ~0x10u; // queues always read as drained
    case 0x003240: case 0x003210: return REG(USER_PUT); case 0x003244: case 0x003270: return REG(USER_GET);
    case 0x009400: return (u32)(rt_tsc() / 733 * 1000) & ~31u; case 0x009410: return (u32)(rt_tsc() / 733 * 1000 >> 32);
    case 0x100200: return 0x03070003; case 0x10020C: return 64 << 20; case 0x100410: return REG(r) & ~0x10000u;
    case 0x400700: return 0; case 0x680500: return 0x00011C01; case 0x680504: return 0x00011801; case 0x680508: return 0x0003C20D;
    }
    return REG(r);
}
extern "C" void io_write(u32 a, u32 v) {
    if (a >= 0xFE000000) { audio_write(a, v); return; }
    u32 r = a & 0xFFFFFF;
    switch (r) {
    case PCRTC_INTR: case PGRAPH_INTR: case PFIFO_INTR: EnterCriticalSection(&g_cs); REG(r) &= ~v; LeaveCriticalSection(&g_cs);
        { static int gap = getenv("RT_ACKGAP") ? atoi(getenv("RT_ACKGAP")) : 0; if (gap && r == PGRAPH_INTR) { u64 e = rt_tsc() + gap * 733ull; while (rt_tsc() < e) YieldProcessor(); } } return; // RT_ACKGAP: testing only // write one to clear
    case 0x003214: case 0x002400: return; case 0x003220: REG(r) = v & ~0x10u; return; // status bits, also read bytewise from memory
    case 0x003240: REG(USER_PUT) = v; return; case 0x003244: REG(USER_GET) = v; return;
    }
    REG(r) = v;
}
extern "C" u8 rt_in(u16 port) { return port == 0x80C0 ? (u8)(GetTickCount64() / 16 & 1 ? 0x20 : 0) : 0; } // interlaced field flag

// Resolve a DMA object handle to its physical base address through the GPU's hash table.
static u32 dma_base(u32 handle) {
    u32 ht = REG(0x2210), t = 0xFD700000 + ((ht & 0x1F0) << 8), n = 0x1000u << (ht >> 16 & 3);
    for (u32 o = 0; o < n; o += 8) if (M32(t + o) == handle && M32(t + o + 4) >> 31) {
        u32 i = 0xFD700000 + ((M32(t + o + 4) & 0xFFFF) << 4); return (M32(i + 8) & 0x07FFF000) + (M32(i) >> 20); }
    logf("gpu: unknown DMA object %x", handle); return 0;
}
static u32 g_callbacks; static double g_cbtime;
static float g_launch[4], g_const[192][4], g_attr[16][4]; static u32 g_prog[136][4], g_prim; static std::vector<u32> g_idx, g_inl;
static void draw_method(u32 m, u32 v) {
    u32 *st = g_state[0]; float f; memcpy(&f, &v, 4);
    if (m >= 0xB00 && m < 0xB80) { u32 &p = st[0x1E9C >> 2], w = m >> 2 & 3; if (p < 136) g_prog[p][w] = v; if (w == 3) p++; }
    else if (m >= 0xB80 && m < 0xC00) { u32 &p = st[0x1EA4 >> 2], w = m >> 2 & 3; if (p < 192) g_const[p][w] = f; if (w == 3) p++; }
    else if (m >= 0xAF0 && m < 0xB00) g_const[58][m >> 2 & 3] = f; // viewport scale and offset are visible to programs
    else if (m >= 0xA20 && m < 0xA30) g_const[59][m >> 2 & 3] = f;
    else if (m >= 0x1E80 && m < 0x1E90) g_launch[m >> 2 & 3] = f;
    else if (m == 0x1E90) render_state_program(g_prog, v, g_const, g_launch);
    else if (m >= 0x1A00 && m < 0x1B00) g_attr[(m - 0x1A00) >> 4][m >> 2 & 3] = f;
    else if (m >= 0x1880 && m < 0x1900) { float *a = g_attr[(m - 0x1880) >> 3]; a[m >> 2 & 1] = f; a[2] = 0; a[3] = 1; }
    else if (m >= 0x1940 && m < 0x1980) for (int i = 0; i < 4; i++) g_attr[(m - 0x1940) >> 2][i] = (v >> 8 * i & 255) / 255.f;
    else switch (m) {
    case 0x17FC: if (v) { g_prim = v; g_idx.clear(); g_inl.clear(); } else render_draw(st, g_prim, g_idx, g_inl, g_const, g_prog, g_attr); break;
    case 0x1800: g_idx.push_back(v & 0xFFFF); g_idx.push_back(v >> 16); break; case 0x1808: g_idx.push_back(v); break;
    case 0x1810: for (u32 i = 0; i <= v >> 24; i++) g_idx.push_back((v & 0xFFFFFF) + i); break; case 0x1818: g_inl.push_back(v); break;
    case 0x1D94: render_clear(st); break; case 0x130: render_present(g_frames); break;
    }
}
static void method(u32 sub, u32 m, u32 v) {
    g_state[sub][m >> 2] = v;
    // RT_FRAME=n: write every command of frame n to frame.txt
    static int want = getenv("RT_FRAME") ? atoi(getenv("RT_FRAME")) : -1; static FILE *cap;
    if (want >= 0 && (int)g_frames.load() == want) { if (!cap) cap = fopen("frame.txt", "w"); fprintf(cap, "%u %04x %08x\n", sub, m, v); }
    else if (cap) { fclose(cap); cap = nullptr; want = -1; }
    if (!g_seen[sub << 16 | m]++) logf("gpu: first use of method %04x on channel %u, value %08x", m, sub, v);
    if (m == 0x50) { REG(USER_REF) = v; return; }
    if (sub) return;
    draw_method(m, v);
    switch (m) {
    case 0x1D8C: REG(0x401A88) = v; break; // the driver passes callback arguments through the clear-value registers
    case 0x1D90: REG(0x401A8C) = v; break;
    case 0x100: if (v) { // software request: the driver's interrupt handler acts on it
        REG(TRAP_ADDR) = m; REG(TRAP_DATA) = v; REG(NSOURCE) = 1; raise_irq(PGRAPH_INTR, 1u << 20);
        g_callbacks++; LARGE_INTEGER f, t0, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0); // answered in microseconds, so spin
        static bool early = getenv("RT_EARLY"); // the handler acknowledges first, does the work, then lets commands flow again through FIFO_ACCESS
        while (*(volatile u32 *)&REG(PGRAPH_INTR) & 1u << 20 || !early && !(*(volatile u32 *)&REG(0x400720) & 1)) { for (int i = 0; i < 64; i++) YieldProcessor(); QueryPerformanceCounter(&t); if (t.QuadPart - t0.QuadPart > f.QuadPart * 2) { logf("gpu: driver callback %x was not answered", v); break; } if (t.QuadPart - t0.QuadPart > f.QuadPart / 200) SwitchToThread(); }
        QueryPerformanceCounter(&t); g_cbtime += (double)(t.QuadPart - t0.QuadPart) / f.QuadPart; } break;
    case 0x130: g_frames++; break;
    case 0x1A4: g_semaphore = dma_base(v); break;
    case 0x1A8: g_report = dma_base(v); break;
    case 0x17C8: render_count_clear(); break; case 0x17CC: render_count(v & 1); break; case 0x17D0: render_report(0x80000000 | (g_report + (v & 0xFFFFFF) & 0x03FFFFFF)); break;
    case 0x1D70: { u32 a = 0x80000000 | (g_semaphore + g_state[0][0x1D6C >> 2] & 0x03FFFFFF); M32(a) = v; break; }
    }
}
static DWORD WINAPI pusher(void *) {
    u32 ret = 0, hop[16][3] = {}, hops = 0; // recent jumps, for the error message
    for (;;) {
        u32 get = REG(USER_GET), put = REG(USER_PUT); int budget = 1 << 16;
        render_reports();
        if (get == put) { Sleep(0); YieldProcessor(); continue; }
        while (get != put && budget-- > 0) {
            u32 w = M32(0x80000000 | (get & 0x03FFFFFF)); get += 4; g_words++; u32 at = get;
            if ((w & 3) == 1) get = w & ~3u; else if ((w & 3) == 2) {
                ret = get; static bool no = getenv("RT_NORET"); if (!no) REG(0x324C) = ret | 1; // the library reads the return address here to see how much of its queue is free
                get = w & ~3u; static int slow = getenv("RT_SLOWCALL") ? atoi(getenv("RT_SLOWCALL")) : 0; static u32 calls; // RT_SLOWCALL=n: linger in every nth list (testing only)
                if (slow && ++calls % slow == 0) { REG(USER_GET) = get; static int ms = getenv("RT_SLOWMS") ? atoi(getenv("RT_SLOWMS")) : 30; Sleep(ms); }
            } else if (w == 0x20000) get = ret;
            else if ((w & 0xE0000003) == 0x20000000) get = w & 0x1FFFFFFC;
            else if ((w & 0xA0030003) == 0) {
                u32 m = w & 0x1FFC, sub = w >> 13 & 7, n = w >> 18 & 0x7FF; bool inc = !(w & 0x40000000);
                for (; n; n--, get += 4) { method(sub, m, M32(0x80000000 | (get & 0x03FFFFFF))); if (inc) m += 4; }
            } else {
                for (u32 i = 0; i < 16; i++) { u32 *h = hop[(hops + i) & 15]; logf("gpu: jump at %08x (%08x) to %08x", h[0] - 4, h[1], h[2]); }
                for (int i = -8; i < 8; i++) logf("gpu: %08x: %08x", get - 4 + i * 4, M32(0x80000000 | (get - 4 + i * 4 & 0x03FFFFFF)));
                logf("gpu: put was %08x, now %08x", put, REG(USER_PUT)); die(0, "bad GPU command %08x at %08x", w, get - 4); }
            if ((w & 3) == 1 || (w & 3) == 2 || w == 0x20000 || (w & 0xE0000003) == 0x20000000) { u32 *h = hop[hops++ & 15]; h[0] = at; h[1] = w; h[2] = get; }
            REG(USER_GET) = get;
        }
    }
}
static DWORD WINAPI vblank(void *) { // paced by the clock, not by sleep lengths
    timeBeginPeriod(1); SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    LARGE_INTEGER f, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t); double step = f.QuadPart / 59.94, next = (double)t.QuadPart, last = next; u32 lf = 0;
    for (u32 n = 1;; n++) {
        next += step; for (;;) { QueryPerformanceCounter(&t); double left = (next - t.QuadPart) * 1000 / f.QuadPart; if (left <= 0) break; if (left > 1.5) Sleep((DWORD)(left - 1)); else YieldProcessor(); }
        raise_irq(PCRTC_INTR, 1);
        if (n % 300 == 0) { double dt = (t.QuadPart - last) / f.QuadPart; logf("gpu: %.1f vblanks/s, %.1f frames/s, %u words, %u callbacks/frame taking %.2f ms", 300 / dt, (g_frames - lf) / dt, g_words.load(), g_callbacks / std::max(1u, g_frames - lf), g_cbtime * 1000 / std::max(1u, g_frames - lf)); g_callbacks = 0; g_cbtime = 0; lf = g_frames; last = (double)t.QuadPart; }
    }
}
u32 gpu_frame() { return g_frames; }
void gpu_dump() {
    logf("RAMHT %08x RAMFC %08x RAMRO %08x", REG(0x2210), REG(0x2214), REG(0x2218));
    for (u32 b : {0xFD700000u, 0x83F00000u}) for (u32 o = 0, n = 0; o < 0x100000 && n < 48; o += 16)
        if (M32(b + o) | M32(b + o + 4) | M32(b + o + 8) | M32(b + o + 12)) { logf("inst %08x: %08x %08x %08x %08x", b + o, M32(b + o), M32(b + o + 4), M32(b + o + 8), M32(b + o + 12)); n++; }
}
void gpu_init() { InitializeCriticalSection(&g_cs); REG(0x3214) = REG(0x2400) = 0x10;
    M32(0xFE820010) = 0x80; M32(0xFEC00130) = 0x100; // audio: voice FIFO has space, codec is ready
    CreateThread(0, 0, pusher, 0, 0, 0); CreateThread(0, 0, vblank, 0, 0, 0); }
