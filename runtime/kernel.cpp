// Native replacements for the Xbox kernel exports this game imports.
#include "rt.h"
#include <bcrypt.h>
#include <map>
#include <set>
#include <deque>
#include <vector>
#include <mutex>
#include <condition_variable>
#include <algorithm>
#include <filesystem>
#include <functional>
void set_ctx(Ctx *c);
typedef std::unique_lock<std::mutex> Lock;
static std::mutex K, M; static std::condition_variable CV;
enum { OK = 0, TIMEOUT_ = 0x102, PENDING = 0x103, INVALID_HANDLE = 0xC0000008, NOT_FOUND = 0xC0000034, NO_PATH = 0xC000003A, NO_MEMORY_ = 0xC0000017,
       END_OF_FILE_ = 0xC0000011, NOT_IMPL = 0xC0000002, INVALID_PARAM = 0xC000000D, NO_MORE = 0x80000006, DENIED = 0xC0000022, IS_DIR = 0xC00000BA };

// ---- memory
static std::map<u32, u32> g_contig, g_virt; static std::map<u32, std::vector<u32>> g_poolfree; static u32 g_pool = 0x70000000, g_poolend = 0x70000000;
u32 mem_contig(u32 size, u32 align, u32 low, u32 high) { // highest fit, like the console
    Lock l(M); size = (size + 4095) & ~4095u; if (align < 4096) align = 4096; u32 end = 0x83FE0000;
    u32 top = high >= 0x03FFFFFF ? 0x84000000 : 0x80000001 + high; // the caller may need an address the hardware can hold in fewer bits
    for (auto i = g_contig.rbegin();; ++i) {
        u32 lo = i == g_contig.rend() ? 0x80010000 : i->first + i->second;
        u32 e = std::min(end, top); lo = std::max(lo, 0x80000000 + low); if (e >= size) { u32 a = (e - size) & ~(align - 1); if (a >= lo && a < e) { g_contig[a] = size; memset(P(a), 0, size); return a; } }
        if (i == g_contig.rend()) return 0; end = i->first;
    }
}
static void contig_free(u32 a) { Lock l(M); g_contig.erase(a); }
static u32 pool_alloc(u32 n) {
    Lock l(M); u32 k = 32; while (k < n + 16) k *= 2; auto &f = g_poolfree[k]; u32 a;
    if (!f.empty()) { a = f.back(); f.pop_back(); }
    else { a = g_pool; if (a + k > 0x7F000000) return 0; g_pool += k;
        while (g_poolend < g_pool) { VirtualAlloc(P(g_poolend), 0x100000, MEM_COMMIT, PAGE_READWRITE); g_poolend += 0x100000; } }
    M32(a) = k; M32(a + 4) = n; memset(P(a + 16), 0, k - 16); return a + 16;
}
static void pool_free(u32 a) { if (!a) return; Lock l(M); g_poolfree[M32(a - 16)].push_back(a - 16); }
// Critical sections. The game takes one for every small allocation, thousands of times at a change of scene, so taking and leaving a
// free one must cost next to nothing: no lock of ours, and nobody is woken unless somebody waits.
#pragma comment(lib, "synchronization.lib")
static std::atomic<int> g_cswait;
static void cs_enter(u32 s, u32 me) { // guest layout: +10 count of entries, from -1; +14 depth; +18 owner
    volatile LONG *own = (volatile LONG *)P(s + 0x18); InterlockedIncrement((volatile LONG *)P(s + 0x10));
    if (*own != (LONG)me) while (LONG o = InterlockedCompareExchange(own, me, 0)) { g_cswait++; WaitOnAddress(own, &o, 4, 20); g_cswait--; }
    M32(s + 0x14)++;
}
static void cs_leave(u32 s) {
    InterlockedDecrement((volatile LONG *)P(s + 0x10)); if (--M32(s + 0x14)) return;
    InterlockedExchange((volatile LONG *)P(s + 0x18), 0); if (g_cswait) WakeByAddressAll(P(s + 0x18));
}
static u32 virt_alloc(u32 *base, u32 *size, u32 type) {
    Lock l(M); u32 b = *base, s = *size;
    if (b) { u32 e = (b + s + 4095) & ~4095u; b &= ~4095u; s = e - b; if (type & MEM_RESERVE) { b &= ~0xFFFFu; s = e - b; g_virt[b] = s; } }
    else { s = (s + 4095) & ~4095u; u32 at = 0x400000; for (auto &v : g_virt) { if (v.first >= at && v.first - at >= s) break; at = std::max(at, (v.first + v.second + 0xFFFF) & ~0xFFFFu); }
        if (at + s > 0x6F000000) return NO_MEMORY_; b = at; g_virt[b] = s; }
    if (type & MEM_COMMIT && !VirtualAlloc(P(b), s, MEM_COMMIT, PAGE_READWRITE)) return NO_MEMORY_;
    *base = b; *size = s; return OK;
}

// ---- objects
struct Obj { int kind = 0; u32 body = 0; u64 off = 0, pos = 0; u32 size = 0; bool dir = false, iso = false; HANDLE h = INVALID_HANDLE_VALUE; std::string path; std::wstring host; std::vector<std::wstring> list; size_t next = 0; HANDLE thread = 0; int refs = 1; };
enum { FILE_ = 1, THREAD_, LINK_ };
struct Apc { u32 fn, ctx, iosb; };
static HANDLE g_isr_thread, g_dpc_thread;
struct Thread { Ctx c; u32 ethread, start, a1, a2; std::deque<Apc> apcs; Obj *obj; };
static std::map<u32, Obj *> g_h; static u32 g_nexth = 0x100; static std::map<std::string, std::string> g_links; static std::map<u32, Obj *> g_body;
static Obj *get(u32 h) { Lock l(M); auto i = g_h.find(h); return i == g_h.end() ? nullptr : i->second; }
static u32 put(Obj *o) { Lock l(M); u32 h = g_nexth += 4; g_h[h] = o; return h; }
static Thread *self(Ctx *c) { return (Thread *)c->thread; }
static u64 now100() { return GetTickCount64() * 10000; }
static u64 systime() { FILETIME f; GetSystemTimePreciseAsFileTime(&f); return (u64)f.dwHighDateTime << 32 | f.dwLowDateTime; }
// Interrupt levels are real locks. On the console, code at level 2 or above cannot be interrupted by deferred calls,
// and device-level code cannot be interrupted by interrupt routines; the game's libraries depend on both.
// The one CPU that all game code shares: a fast core, and not the first, which Windows itself uses most. Our other threads
// and the graphics driver's are kept off that core, and off its twin, because anything running there makes the game wait.
static DWORD_PTR guest_cpu() {
    static DWORD_PTR m = [] {
        ULONG n = 0; GetSystemCpuSetInformation(0, 0, &n, GetCurrentProcess(), 0); std::vector<u8> b(n); std::vector<SYSTEM_CPU_SET_INFORMATION *> all; int top = 0;
        if (n && GetSystemCpuSetInformation((SYSTEM_CPU_SET_INFORMATION *)b.data(), n, &n, GetCurrentProcess(), 0)) for (ULONG o = 0; o < n;) { auto q = (SYSTEM_CPU_SET_INFORMATION *)&b[o]; if (q->CpuSet.Group == 0) all.push_back(q), top = std::max(top, (int)q->CpuSet.EfficiencyClass); o += q->Size; }
        SYSTEM_CPU_SET_INFORMATION *pick = 0; int want = getenv("RT_CPU") ? atoi(getenv("RT_CPU")) : -1;
        for (auto q : all) if (want >= 0 ? q->CpuSet.LogicalProcessorIndex == want : !pick && q->CpuSet.CoreIndex != 0 && q->CpuSet.EfficiencyClass == top) pick = q;
        std::vector<ULONG> rest; if (pick) for (auto q : all) if (q->CpuSet.CoreIndex != pick->CpuSet.CoreIndex) rest.push_back(q->CpuSet.Id);
        if (rest.size() >= 3) { SetProcessDefaultCpuSets(GetCurrentProcess(), rest.data(), (ULONG)rest.size()); SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS); /* not HIGH: there, the interrupt and deferred-call threads would get the same level */ }
        int cpu = want >= 0 ? want : pick ? pick->CpuSet.LogicalProcessorIndex : 0; logf("kernel: game code on CPU %d, everything else on %u others", cpu, (u32)rest.size()); return (DWORD_PTR)1 << cpu; }();
    return m;
}
void kernel_reserve_cpu() { guest_cpu(); }
static HANDLE g_dpc_lock, g_irq; static CRITICAL_SECTION g_dev_lock; static thread_local bool t_dpc, t_dev;
static u32 set_irql(Ctx *c, u32 n) {
    u32 o = M8(c->fs + 0x24); if (n >= 2 && !t_dpc) { WaitForSingleObject(g_dpc_lock, INFINITE); t_dpc = true; } if (n > 2 && !t_dev) { EnterCriticalSection(&g_dev_lock); t_dev = true; }
    M8(c->fs + 0x24) = (u8)n; if (n <= 2 && t_dev) { t_dev = false; LeaveCriticalSection(&g_dev_lock); } if (n < 2 && t_dpc) { t_dpc = false; ReleaseMutex(g_dpc_lock); } return o;
}
static u32 call_guest(Ctx *c, u32 fn, std::initializer_list<u32> a) {
    for (auto i = std::rbegin(a); i != std::rend(a); ++i) { c->esp.d -= 4; M32(c->esp.d) = *i; }
    c->esp.d -= 4; M32(c->esp.d) = 0xDEAD0000; CALLI(c, fn); return c->eax.d;
}
static bool run_apcs(Ctx *c) {
    bool any = false; for (;;) { Apc a; { Lock l(K); auto &q = self(c)->apcs; if (q.empty()) return any; a = q.front(); q.pop_front(); } any = true; Ctx s = *c; call_guest(c, a.fn, {a.ctx, a.iosb, 0}); *c = s; }
}
static u32 wait_body(Ctx *c, u32 b, bool alert, u32 tp) {
    i64 t = tp ? (i64)M64(tp) : 0; bool inf = !tp; if (t > 0) t = std::min<i64>(0, (i64)systime() - t);
    auto dl = std::chrono::steady_clock::now() + std::chrono::nanoseconds(-t * 100);
    for (;;) {
        if (alert && run_apcs(c)) return 0xC0;
        Lock l(K);
        if ((i32)M32(b + 4) > 0) { u8 ty = M8(b); if (ty == 1 || ty == 9) M32(b + 4) = 0; else if (ty == 5) M32(b + 4)--; return OK; }
        if (!inf && std::chrono::steady_clock::now() >= dl) return TIMEOUT_;
        auto step = std::chrono::steady_clock::now() + std::chrono::milliseconds(50); CV.wait_until(l, inf ? step : std::min(step, dl));
    }
}
static u32 signal(u32 b, u32 v) { Lock l(K); u32 o = M32(b + 4); M32(b + 4) = v; CV.notify_all(); return o; }
void kernel_signal_handle(u32 h) { if (Obj *o = get(h)) signal(o->body, 1); }
static DWORD WINAPI thread_main(void *p) {
    Thread *t = (Thread *)p; set_ctx(&t->c); call_guest(&t->c, t->start, {t->a1, t->a2}); signal(t->ethread, 1); return 0;
}
static std::vector<Thread *> g_threads;
std::string kernel_busy() { // processor time used since the last call: by the busiest game thread, and by everything on the game's CPU
    static std::map<HANDLE, u64> was; static u64 tsc0; static LARGE_INTEGER q0; LARGE_INTEGER q, f; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&q); u64 tsc = __rdtsc(); if (!tsc0) tsc0 = tsc, q0 = q;
    double per = q.QuadPart > q0.QuadPart ? (tsc - tsc0) * (double)f.QuadPart / (q.QuadPart - q0.QuadPart) / 1000 : 1e30; std::string o; Lock l(K);
    auto add = [&](HANDLE h, const char *name, u32 id) { u64 c; if (!h || !QueryThreadCycleTime(h, &c)) return; u64 &w = was[h]; double ms = w ? (c - w) / per : 0; w = c; if (ms >= 1) { char t[64]; snprintf(t, sizeof t, " %s%x:%.0f", name, id, ms); o += t; } };
    for (Thread *t : g_threads) if (t->obj) add(t->obj->thread, "", t->a1 ? t->a1 : t->start); add(g_isr_thread, "isr", 0); add(g_dpc_thread, "dpc", 0); return o;
}
void kernel_dump_threads() { for (Thread *t : g_threads) { logf("thread object %x start %08x", t->ethread, t->start); dump(&t->c); } }
void kernel_each_thread(void (*f)(HANDLE)) { for (Thread *t : g_threads) if (t->obj) f(t->obj->thread); }
static Thread *new_thread(u32 stack, u32 tls) {
    Thread *t = (Thread *)_aligned_malloc(sizeof(Thread), 64); memset((void *)t, 0, sizeof *t); new (&t->apcs) std::deque<Apc>();
    stack = std::max(stack, 0x20000u) + 0x4000; u32 s = 0; virt_alloc(&s, &stack, MEM_RESERVE | MEM_COMMIT); u32 top = s + stack - 0x210; // guest code finds its TLS block at exactly top - tls
    u32 pcr = pool_alloc(0x300); t->ethread = pool_alloc(0x200); M8(t->ethread) = 6; M32(t->ethread + 0x28) = top - tls;
    static volatile LONG id = 0x10; M32(t->ethread + 0x12C) = InterlockedIncrement(&id);
    M32(pcr) = 0xFFFFFFFF; M32(pcr + 4) = top; M32(pcr + 8) = s; M32(pcr + 0x1C) = pcr; M32(pcr + 0x20) = pcr + 0x28; M32(pcr + 0x28) = t->ethread;
    t->c.fs = pcr; t->c.fcw = 0x27F; t->c.esp.d = (top - tls - 16) & ~15u; t->c.thread = t; { Lock l(M); g_threads.push_back(t); } return t;
}
static u32 spawn(u32 fn, u32 a1, u32 a2, u32 stack, u32 tls, bool susp, u32 *id) {
    Thread *t = new_thread(stack, tls); t->start = fn; t->a1 = a1; t->a2 = a2; Obj *o = t->obj = new Obj; o->kind = THREAD_; o->body = t->ethread; { Lock l(M); g_body[o->body] = o; }
    u32 h = put(o); if (id) *id = M32(t->ethread + 0x12C); logf("thread %x start %08x (%08x, %08x)", h, fn, a1, a2);
    o->thread = CreateThread(0, 64 << 20, thread_main, t, CREATE_SUSPENDED | STACK_SIZE_PARAM_IS_A_RESERVATION, 0);
    SetThreadAffinityMask(o->thread, guest_cpu()); SetThreadPriorityBoost(o->thread, TRUE); // the console has one CPU, and game code relies on that
    if (!susp) ResumeThread(o->thread); return h;
}
u32 kernel_start_thread(u32 s, u32 a, u32 b, u32 st, u32 tls, bool susp) { return spawn(s, a, b, st, tls, susp, 0); }

// ---- timers and deferred calls
struct Timer { u64 due; u32 period; }; static std::map<u32, Timer> g_timers; static u32 g_gpuint; static volatile long g_isr;
static u32 g_apuint; static volatile long g_aisr; void kernel_audio_isr() { _InterlockedExchange(&g_aisr, 1); SetEvent(g_irq); }
void kernel_isr() { _InterlockedExchange(&g_isr, 1); SetEvent(g_irq); }
 static std::deque<u32> g_dpcs;
// Interrupt routines, deferred calls and game threads share one CPU at falling priority: as on the console, each level finishes
// before the one below continues, and an interrupt can break into a deferred call that is waiting for it.
static DWORD WINAPI isr_main(void *) {
    SetThreadAffinityMask(GetCurrentThread(), guest_cpu()); SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    Thread *t = new_thread(0x20000, 64); set_ctx(&t->c); M8(t->c.fs + 0x24) = 5;
    for (;;) {
        WaitForSingleObject(g_irq, INFINITE); u32 which[2] = {}; if (g_gpuint && _InterlockedExchange(&g_isr, 0)) which[0] = g_gpuint; if (g_apuint && _InterlockedExchange(&g_aisr, 0)) which[1] = g_apuint;
        EnterCriticalSection(&g_dev_lock); for (u32 i : which) if (i) call_guest(&t->c, M32(i), {i, M32(i + 4)}); LeaveCriticalSection(&g_dev_lock);
    }
}
static volatile ULONGLONG g_dpc_since; static Thread *g_dpc_ctx;
void kernel_dpc_check() { static int left = 40; ULONGLONG s = g_dpc_since; if (s && GetTickCount64() - s >= 3 && left-- > 0) { logf("stall: inside a deferred call"); dump(&g_dpc_ctx->c); } }
static DWORD WINAPI dpc_main(void *) {
    SetThreadAffinityMask(GetCurrentThread(), guest_cpu()); SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); SetThreadPriorityBoost(GetCurrentThread(), TRUE);
    Thread *t = new_thread(0x20000, 64); g_dpc_ctx = t; set_ctx(&t->c);
    for (;;) {
        std::vector<u32> run; { Lock l(K); u64 n = now100();
            for (auto i = g_timers.begin(); i != g_timers.end();) if (i->second.due <= n) { u32 a = i->first; M32(a + 4) = 1; if (M32(a + 0x20)) run.push_back(M32(a + 0x20)); CV.notify_all();
                if (i->second.period) { i->second.due = n + i->second.period * 10000ull; ++i; } else i = g_timers.erase(i); } else ++i;
            while (!g_dpcs.empty()) { run.push_back(g_dpcs.front()); M8(g_dpcs.front() + 2) = 0; g_dpcs.pop_front(); }
            if (run.empty()) CV.wait_for(l, std::chrono::milliseconds(g_timers.empty() ? 20 : 1)); }
        if (run.empty()) continue; WaitForSingleObject(g_dpc_lock, INFINITE); t_dpc = true; M8(t->c.fs + 0x24) = 2;
        for (u32 d : run) { static bool on = getenv("RT_STALL"); LARGE_INTEGER f, q0, q1; if (on) QueryPerformanceFrequency(&f), QueryPerformanceCounter(&q0); u32 fn = M32(d + 12); g_dpc_since = on ? GetTickCount64() : 0;
            call_guest(&t->c, fn, {d, M32(d + 16), M32(d + 20), M32(d + 24)}); if (on) { QueryPerformanceCounter(&q1); double ms = (q1.QuadPart - q0.QuadPart) * 1000.0 / f.QuadPart; g_dpc_since = 0; if (ms > 3) logf("stall: deferred call %08x took %.1f ms", fn, ms); } }
        t_dpc = false; ReleaseMutex(g_dpc_lock);
    }
}

// ---- files
static std::string astr(u32 s) { return s ? std::string((char *)P(M32(s + 4)), M16(s)) : ""; }
static std::string resolve(std::string p) {
    if (p.rfind("\\??\\", 0) == 0) p = p.substr(4);
    for (int n = 0; n < 4; n++) { bool hit = false; for (auto &l : g_links) if (_strnicmp(p.c_str(), l.first.c_str(), l.first.size()) == 0) { p = l.second + p.substr(l.first.size()); hit = true; break; } if (!hit) break; }
    return p;
}
static std::string oa_path(u32 oa) { std::string p = astr(M32(oa + 4)); u32 r = M32(oa); if (r && r < 0xFFFFFFF0) if (Obj *o = get(r)) { std::string b = o->path; if (!b.empty() && b.back() != '\\') b += '\\'; return b + p; } return resolve(p); }
static bool strip(std::string &p, const char *pre) { size_t n = strlen(pre); if (_strnicmp(p.c_str(), pre, n)) return false; p = p.substr(n); return true; }
static bool host_path(std::string p, std::wstring &out) {
    if (!strip(p, "\\Device\\Harddisk0\\")) return false; if (p.find("..") != std::string::npos || p.find(':') != std::string::npos) return false;
    out = L"save\\" + std::wstring(p.begin(), p.end()); while (out.back() == L'\\') out.pop_back(); return true;
}
static u32 open_file(u32 ph, u32 oa, u32 iosb, u32 disp, u32 opts) {
    std::string p = oa_path(oa), q = p; Obj *o = new Obj; o->kind = FILE_; o->path = p; o->body = pool_alloc(32); u32 st = OK, info = 1;
    if (strip(q, "\\Device\\CdRom0")) { o->iso = true; if (!iso_find(q, &o->off, &o->size, &o->dir)) st = NOT_FOUND; }
    else if (host_path(p, o->host)) {
        std::error_code e; bool ex = std::filesystem::exists(o->host, e), root = std::count(o->host.begin(), o->host.end(), L'\\') < 2; if (root) std::filesystem::create_directories(o->host, e), ex = true;
        o->dir = ex ? std::filesystem::is_directory(o->host, e) : (opts & 1) != 0;
        if (!ex && (disp == 1 || disp == 4)) st = NOT_FOUND; else if (ex && disp == 2 && !root) st = 0xC0000035;
        else if (o->dir) { if (!ex) std::filesystem::create_directory(o->host, e), info = 2; if (opts & 0x40) st = IS_DIR; }
        else { o->h = CreateFileW(o->host.c_str(), GENERIC_READ | GENERIC_WRITE, 7, 0, disp == 0 || disp == 5 ? CREATE_ALWAYS : disp == 1 || disp == 4 ? OPEN_EXISTING : OPEN_ALWAYS, 0, 0); if (o->h == INVALID_HANDLE_VALUE) st = GetLastError() == ERROR_PATH_NOT_FOUND ? NO_PATH : DENIED; if (!ex) info = 2; }
    } else st = NO_PATH;
    logf("open %s -> %08x", p.c_str(), st); if (iosb) { M32(iosb) = st; M32(iosb + 4) = info; }
    if (st) { delete o; M32(ph) = 0; return st; } M32(ph) = put(o); return OK;
}
static u32 fsize(Obj *o) { if (o->iso) return o->size; LARGE_INTEGER s = {}; GetFileSizeEx(o->h, &s); return (u32)s.QuadPart; }
static u32 rw(Ctx *c, bool wr) {
    Obj *o = get(ARG(0)); u32 ev = ARG(1), apc = ARG(2), actx = ARG(3), io = ARG(4), buf = ARG(5), n = ARG(6), po = ARG(7); if (!o || o->kind != FILE_) return INVALID_HANDLE;
    u64 at = po && (i64)M64(po) >= 0 ? M64(po) : o->pos; u32 st = OK, got = 0;
    if (o->iso) { if (wr) st = DENIED; else if (o->dir || at >= o->size) st = END_OF_FILE_; else got = iso_read(o->off + at, P(buf), std::min<u64>(n, o->size - at)); }
    else { OVERLAPPED v = {}; v.Offset = (DWORD)at; DWORD g = 0; if (wr) WriteFile(o->h, P(buf), n, &g, &v); else ReadFile(o->h, P(buf), n, &g, &v); got = g; if (!got && n) st = wr ? DENIED : END_OF_FILE_; }
    o->pos = at + got; M32(io) = st; M32(io + 4) = got; if (st) return st; if (ev) if (Obj *e = get(ev)) signal(e->body, 1); signal(o->body, 1);
    if (apc) { Lock l(K); self(c)->apcs.push_back({apc, actx, io}); CV.notify_all(); } return OK;
}
static u32 qinfo(u32 h, u32 io, u32 p, u32 n, u32 cls) {
    Obj *o = get(h); if (!o) return INVALID_HANDLE; memset(P(p), 0, n);
    if (cls == 5) { u32 s = o->dir ? 0 : fsize(o); M64(p) = (s + 2047) & ~2047u; M64(p + 8) = s; M32(p + 16) = 1; M8(p + 21) = o->dir; }
    else if (cls == 14) M64(p) = o->pos; else if (cls == 4 || cls == 34) { u32 a = cls == 34 ? 48 : 32; if (cls == 34) { u32 s = o->dir ? 0 : fsize(o); M64(p + 32) = s; M64(p + 40) = s; } M32(p + a) = o->dir ? 0x10 : 0x80; }
    else if (cls == 6) M64(p) = o->off; else { logf("query file class %u", cls); return NOT_IMPL; } M32(io) = 0; M32(io + 4) = n; return OK;
}
static u32 sinfo(u32 h, u32 io, u32 p, u32 cls) {
    Obj *o = get(h); if (!o) return INVALID_HANDLE; M32(io) = 0;
    if (cls == 14) o->pos = M64(p); else if (cls == 20 || cls == 19) { LARGE_INTEGER s; s.QuadPart = (i64)M64(p); if (cls == 20 && o->h != INVALID_HANDLE_VALUE) { SetFilePointerEx(o->h, s, 0, 0); SetEndOfFile(o->h); } }
    else if (cls == 13) { if (M8(p) && !o->host.empty()) { if (o->h != INVALID_HANDLE_VALUE) CloseHandle(o->h), o->h = INVALID_HANDLE_VALUE; std::error_code e; std::filesystem::remove(o->host, e); } } // one file or an empty folder inside save
    else if (cls != 4) { logf("set file class %u", cls); return NOT_IMPL; } return OK;
}
static u32 qdir(Ctx *c) {
    Obj *o = get(ARG(0)); if (!o || !o->dir || o->iso) return INVALID_PARAM; u32 io = ARG(4), p = ARG(5); std::error_code e;
    if (ARG(9) || o->list.empty()) { o->list.clear(); o->next = 0; for (auto &d : std::filesystem::directory_iterator(o->host, e)) o->list.push_back(d.path().filename().wstring()); }
    if (o->next >= o->list.size()) { M32(io) = NO_MORE; return NO_MORE; } std::wstring n = o->list[o->next++], f = o->host + L"\\" + n; bool d = std::filesystem::is_directory(f, e); u64 s = d ? 0 : std::filesystem::file_size(f, e);
    memset(P(p), 0, 64); M64(p + 40) = s; M64(p + 48) = s; M32(p + 56) = d ? 0x10 : 0x80; M32(p + 60) = (u32)n.size(); for (size_t i = 0; i < n.size(); i++) M8(p + 64 + i) = (u8)n[i]; M32(io) = 0; M32(io + 4) = 64 + (u32)n.size(); return OK;
}

// ---- export table
typedef std::function<u32(Ctx *)> Fn; struct Exp { const char *name; int args; Fn fn; }; static std::map<u32, Exp> E; static std::map<u32, BCRYPT_HASH_HANDLE> g_sha; static BCRYPT_ALG_HANDLE g_alg;
#define X(ord, name, n, ...) E[ord] = Exp{#name, n, [](Ctx *c) -> u32 { (void)c; __VA_ARGS__ }};
static void exports() {
    X(1, AvGetSavedDataAddress, 0, return 0;) X(2, AvSendTVEncoderOption, 4, if (ARG(3)) M32(ARG(3)) = 0; return 0;) X(3, AvSetDisplayMode, 6, return 0;) X(4, AvSetSavedDataAddress, 1, return 0;)
    X(5, DbgBreakPoint, 0, die(c, "DbgBreakPoint");) X(8, DbgPrint, 0, logf("DbgPrint: %.200s", (char *)P(ARG(0))); return 0;)
    X(14, ExAllocatePool, 1, return pool_alloc(ARG(0));) X(15, ExAllocatePoolWithTag, 2, return pool_alloc(ARG(0));) X(17, ExFreePool, 1, pool_free(ARG(0)); return 0;) X(23, ExQueryPoolBlockSize, 1, return M32(ARG(0) - 12);)
    X(24, ExQueryNonVolatileSetting, 5, u32 v = ARG(0) == 7 ? 1 : ARG(0) == 0x104 || ARG(0) == 0x103 ? 0x100 : 0; if (ARG(0) == 0x104) v = 1; memset(P(ARG(2)), 0, ARG(3)); if (ARG(3) >= 4) M32(ARG(2)) = v; if (ARG(1)) M32(ARG(1)) = 4; if (ARG(4)) M32(ARG(4)) = 4; return OK;)
    X(44, HalGetInterruptVector, 2, if (ARG(1)) M8(ARG(1)) = 0; return 0x30 + ARG(0);) X(46, HalReadWritePCISpace, 6, if (!ARG(5)) memset(P(ARG(3)), 0, ARG(4)); return 0;) X(47, HalRegisterShutdownNotification, 2, return 0;)
    X(49, HalReturnToFirmware, 1, die(c, "game asked to return to the dashboard (%u)", ARG(0));) X(67, IoCreateSymbolicLink, 2, std::string a = astr(ARG(0)); if (a.rfind("\\??\\", 0) == 0) a = a.substr(4); g_links[a] = astr(ARG(1)); logf("link %s = %s", a.c_str(), g_links[a].c_str()); return OK;)
    X(69, IoDeleteSymbolicLink, 1, std::string a = astr(ARG(0)); if (a.rfind("\\??\\", 0) == 0) a = a.substr(4); g_links.erase(a); return OK;) X(91, IoDismountVolumeByName, 1, return OK;)
    X(95, KeBugCheck, 1, die(c, "KeBugCheck %08x", ARG(0));) X(97, KeCancelTimer, 1, Lock l(K); return (u32)g_timers.erase(ARG(0));) X(98, KeConnectInterrupt, 1, logf("interrupt %x connected, routine %08x", M32(ARG(0) + 8), M32(ARG(0))); if (M32(ARG(0) + 8) == 0x33) { Lock l(K); g_gpuint = ARG(0); SetEvent(g_irq); } if (M32(ARG(0) + 8) == 0x35) { Lock l(K); g_apuint = ARG(0); SetEvent(g_irq); } return 1;) X(100, KeDisconnectInterrupt, 1, return 1;)
    X(99, KeDelayExecutionThread, 3, if (ARG(1) && run_apcs(c)) return 0xC0; i64 t = (i64)M64(ARG(2)); if (t > 0) t = (i64)systime() - t; DWORD ms = t < 0 ? (DWORD)(-t / 10000) : 0; if (!ms) SwitchToThread(); else Sleep(ms); return ARG(1) && run_apcs(c) ? 0xC0 : OK;)
    X(107, KeInitializeDpc, 3, u32 d = ARG(0); M16(d) = 0x13; M8(d + 2) = 0; M32(d + 12) = ARG(1); M32(d + 16) = ARG(2); return 0;)
    X(109, KeInitializeInterrupt, 7, u32 d = ARG(0); M32(d) = ARG(1); M32(d + 4) = ARG(2); M32(d + 8) = ARG(3); return 0;) X(113, KeInitializeTimerEx, 2, u32 t = ARG(0); memset(P(t), 0, 0x28); M8(t) = (u8)(8 + ARG(1)); return 0;)
    X(119, KeInsertQueueDpc, 3, Lock l(K); u32 d = ARG(0); if (M8(d + 2)) return 0; M8(d + 2) = 1; M32(d + 20) = ARG(1); M32(d + 24) = ARG(2); g_dpcs.push_back(d); CV.notify_all(); return 1;) X(137, KeRemoveQueueDpc, 1, Lock l(K); u32 d = ARG(0); M8(d + 2) = 0; auto i = std::find(g_dpcs.begin(), g_dpcs.end(), d); if (i == g_dpcs.end()) return 0; g_dpcs.erase(i); return 1;)
    X(125, KeQueryInterruptTime, 0, u64 t = now100(); c->edx.d = (u32)(t >> 32); return (u32)t;) X(128, KeQuerySystemTime, 1, M64(ARG(0)) = systime(); return 0;) X(129, KeRaiseIrqlToDpcLevel, 0, return set_irql(c, 2);)
    X(160, KfRaiseIrql, 0, return set_irql(c, c->ecx.b.l);) X(161, KfLowerIrql, 0, set_irql(c, c->ecx.b.l); return 0;) X(139, KeRestoreFloatingPointState, 1, return 0;) X(142, KeSaveFloatingPointState, 1, return 0;) X(143, KeSetBasePriorityThread, 2, return 0;)
    X(145, KeSetEvent, 3, return signal(ARG(0), 1);) X(225, NtSetEvent, 2, Obj *o = get(ARG(0)); if (!o) return INVALID_HANDLE; u32 p = signal(o->body, 1); if (ARG(1)) M32(ARG(1)) = p; return OK;)
    X(149, KeSetTimer, 4, Lock l(K); u32 t = ARG(0); i64 d = (i64)((u64)ARG(2) << 32 | ARG(1)); u32 was = (u32)g_timers.count(t); M32(t + 4) = 0; M32(t + 0x20) = ARG(3); g_timers[t] = {now100() + (d < 0 ? -d : 0), 0}; CV.notify_all(); return was;)
    X(151, KeStallExecutionProcessor, 1, u64 e = rt_tsc() + ARG(0) * 733ull; while (rt_tsc() < e) YieldProcessor(); return 0;) X(153, KeSynchronizeExecution, 3, EnterCriticalSection(&g_dev_lock); u32 r = call_guest(c, ARG(1), {ARG(2)}); LeaveCriticalSection(&g_dev_lock); return r;)
    X(159, KeWaitForSingleObject, 5, return wait_body(c, ARG(0), ARG(3) & 255, ARG(4));) X(233, NtWaitForSingleObject, 3, Obj *o = get(ARG(0)); return o ? wait_body(c, o->body, ARG(1) & 255, ARG(2)) : INVALID_HANDLE;)
    X(165, MmAllocateContiguousMemory, 1, return mem_contig(ARG(0), 0);) X(166, MmAllocateContiguousMemoryEx, 5, u32 a = mem_contig(ARG(0), ARG(3), ARG(1), ARG(2)); if (!a) logf("contiguous allocation of %u between %x and %x failed", ARG(0), ARG(1), ARG(2)); return a;) X(171, MmFreeContiguousMemory, 1, contig_free(ARG(0)); return 0;)
    X(168, MmClaimGpuInstanceMemory, 2, if (ARG(1)) M32(ARG(1)) = 0x10000; return 0x83FF0000;) X(173, MmGetPhysicalAddress, 1, u32 a = ARG(0); return a >= 0x80000000 ? a & 0x03FFFFFF : a;) X(175, MmLockUnlockBufferPages, 3, return 0;) X(176, MmLockUnlockPhysicalPage, 2, return 0;)
    X(178, MmPersistContiguousMemory, 3, return 0;) X(179, MmQueryAddressProtect, 1, return 4;) X(180, MmQueryAllocationSize, 1, Lock l(M); auto i = g_contig.find(ARG(0)); if (i != g_contig.end()) return i->second; auto j = g_virt.find(ARG(0)); return j == g_virt.end() ? 0 : j->second;) X(182, MmSetAddressProtect, 3, return 0;)
    X(184, NtAllocateVirtualMemory, 5, return virt_alloc(&M32(ARG(0)), &M32(ARG(2)), ARG(3));)
    X(199, NtFreeVirtualMemory, 3, Lock l(M); u32 b = M32(ARG(0)); u32 s = M32(ARG(1)); if (ARG(2) & MEM_RELEASE) { auto i = g_virt.find(b); if (i == g_virt.end()) return INVALID_PARAM; s = i->second; g_virt.erase(i); } if (s) VirtualFree(P(b), s, MEM_DECOMMIT); return OK;)
    X(217, NtQueryVirtualMemory, 2, MEMORY_BASIC_INFORMATION m; u32 o = ARG(1); u32 a = ARG(0); VirtualQuery(P(a), &m, sizeof m); M32(o) = a & ~4095u; M32(o + 4) = a & ~0xFFFFu; M32(o + 8) = 4; M32(o + 12) = (u32)std::min<u64>(m.RegionSize, 0x7FFFF000); M32(o + 16) = m.State; M32(o + 20) = m.State == MEM_COMMIT ? 4 : 0; M32(o + 24) = m.State == MEM_FREE ? 0 : 0x20000; return OK;)
    X(187, NtClose, 1, Obj *o; { Lock l(M); auto i = g_h.find(ARG(0)); if (i == g_h.end()) return INVALID_HANDLE; o = i->second; g_h.erase(i); } if (o->kind == FILE_) { if (o->h != INVALID_HANDLE_VALUE) CloseHandle(o->h); pool_free(o->body); delete o; } return OK;)
    X(190, NtCreateFile, 9, return open_file(ARG(0), ARG(2), ARG(3), ARG(7), ARG(8));) X(202, NtOpenFile, 6, return open_file(ARG(0), ARG(2), ARG(3), 1, ARG(5));) X(219, NtReadFile, 8, return rw(c, false);) X(236, NtWriteFile, 8, return rw(c, true);)
    X(196, NtDeviceIoControlFile, 10, logf("ioctl %08x", ARG(5)); if (ARG(8)) memset(P(ARG(8)), 0, ARG(9)); if (ARG(5) == 0x70000 && ARG(9) >= 24) { M64(ARG(8)) = 1000; M32(ARG(8) + 8) = 12; M32(ARG(8) + 12) = 255; M32(ARG(8) + 16) = 63; M32(ARG(8) + 20) = 512; } if (ARG(5) == 0x74004 && ARG(9) >= 16) M64(ARG(8) + 8) = 0x2EE00000; M32(ARG(4)) = 0; return OK;)
    X(200, NtFsControlFile, 10, logf("fsctl %08x", ARG(5)); M32(ARG(4)) = 0; return OK;) X(198, NtFlushBuffersFile, 2, M32(ARG(1)) = 0; return OK;) X(207, NtQueryDirectoryFile, 10, return qdir(c);) X(211, NtQueryInformationFile, 5, return qinfo(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4));) X(226, NtSetInformationFile, 5, return sinfo(ARG(0), ARG(1), ARG(2), ARG(4));)
    X(210, NtQueryFullAttributesFile, 2, std::string p = oa_path(ARG(0)); std::string q = p; u32 o = ARG(1); u64 off; u32 s = 0; bool d = false; std::wstring h; if (strip(q, "\\Device\\CdRom0")) { if (!iso_find(q, &off, &s, &d)) return NOT_FOUND; } else { std::error_code e; if (!host_path(p, h) || !std::filesystem::exists(h, e)) return NOT_FOUND; d = std::filesystem::is_directory(h, e); if (!d) s = (u32)std::filesystem::file_size(h, e); } memset(P(o), 0, 56); M64(o + 32) = s; M64(o + 40) = s; M32(o + 48) = d ? 0x10 : 0x80; return OK;)
    X(218, NtQueryVolumeInformationFile, 5, u32 p = ARG(2); memset(P(p), 0, ARG(3)); M32(ARG(1)) = 0; Obj *o = get(ARG(0)); if (ARG(4) == 3) { M64(p) = 0x20000; M64(p + 8) = 0x10000; M32(p + 16) = o && o->iso ? 1 : 32; M32(p + 20) = o && o->iso ? 2048 : 512; } else if (ARG(4) == 1) M32(p + 8) = 0x12345678; else logf("volume class %u", ARG(4)); return OK;)
    X(203, NtOpenSymbolicLinkObject, 2, std::string n = astr(M32(ARG(1) + 4)); if (n.rfind("\\??\\", 0) == 0) n = n.substr(4); auto i = g_links.find(n); if (i == g_links.end()) return NOT_FOUND; Obj *o = new Obj; o->kind = LINK_; o->path = i->second; M32(ARG(0)) = put(o); return OK;) X(215, NtQuerySymbolicLinkObject, 3, Obj *o = get(ARG(0)); if (!o) return INVALID_HANDLE; u32 s = ARG(1); u32 n = std::min<u32>((u32)o->path.size(), M16(s + 2)); memcpy(P(M32(s + 4)), o->path.data(), n); M16(s) = (u16)n; if (ARG(2)) M32(ARG(2)) = n; return OK;)
    X(224, NtResumeThread, 2, Obj *o = get(ARG(0)); if (!o) return INVALID_HANDLE; u32 p = ResumeThread(o->thread); if (ARG(1)) M32(ARG(1)) = p; return OK;) X(231, NtSuspendThread, 2, Obj *o = get(ARG(0)); if (!o) return INVALID_HANDLE; u32 p = SuspendThread(o->thread); if (ARG(1)) M32(ARG(1)) = p; return OK;)
    X(246, ObReferenceObjectByHandle, 3, u32 h = ARG(0); Obj *o = h == 0xFFFFFFFE ? self(c)->obj : get(h); if (!o) return INVALID_HANDLE; M32(ARG(2)) = o->body; return OK;) X(250, ObfDereferenceObject, 0, return 0;)
    X(255, PsCreateSystemThreadEx, 10, u32 id; M32(ARG(0)) = spawn(ARG(9), ARG(5), ARG(6), ARG(2), ARG(3), ARG(7) & 255, &id); if (ARG(4)) M32(ARG(4)) = id; return OK;) X(258, PsTerminateSystemThread, 1, logf("thread exit %08x", ARG(0)); signal(self(c)->ethread, 1); ExitThread(0);)
    X(269, RtlCompareMemoryUlong, 3, u32 i = 0; for (; i + 4 <= ARG(1); i += 4) if (M32(ARG(0) + i) != ARG(2)) break; return i;)
    X(277, RtlEnterCriticalSection, 1, cs_enter(ARG(0), self(c)->ethread); return 0;)
    X(294, RtlLeaveCriticalSection, 1, cs_leave(ARG(0)); return 0;) X(291, RtlInitializeCriticalSection, 1, u32 s = ARG(0); memset(P(s), 0, 0x1C); M32(s + 0x10) = 0xFFFFFFFF; return 0;)
    X(279, RtlEqualString, 3, std::string a = astr(ARG(0)); std::string b = astr(ARG(1)); return a.size() == b.size() && !(ARG(2) & 255 ? _stricmp(a.c_str(), b.c_str()) : a.compare(b));) X(289, RtlInitAnsiString, 2, u32 d = ARG(0); u32 s = ARG(1); u32 n = s ? (u32)strlen((char *)P(s)) : 0; M16(d) = (u16)n; M16(d + 2) = (u16)(s ? n + 1 : 0); M32(d + 4) = s; return 0;)
    X(301, RtlNtStatusToDosError, 1, switch (ARG(0)) { case OK: return 0; case NOT_FOUND: return 2; case NO_PATH: return 3; case DENIED: return 5; case INVALID_HANDLE: return 6; case NO_MEMORY_: return 8; case END_OF_FILE_: return 38; case NO_MORE: return 18; case PENDING: return 997; case INVALID_PARAM: return 87; case 0xC0000035: return 183; } return 317;)
    X(302, RtlRaiseException, 1, die(c, "guest exception %08x at %08x", M32(ARG(0)), M32(ARG(0) + 12));) X(312, RtlUnwind, 4, die(c, "RtlUnwind");)
    X(305, RtlTimeToTimeFields, 2, SYSTEMTIME s; FileTimeToSystemTime((FILETIME *)P(ARG(0)), &s); u32 o = ARG(1); u16 v[8] = {s.wYear, s.wMonth, s.wDay, s.wHour, s.wMinute, s.wSecond, s.wMilliseconds, s.wDayOfWeek}; memcpy(P(o), v, 16); return 0;) X(304, RtlTimeFieldsToTime, 2, u16 v[8]; memcpy(v, P(ARG(0)), 16); SYSTEMTIME s = {v[0], v[1], 0, v[2], v[3], v[4], v[5], v[6]}; return SystemTimeToFileTime(&s, (FILETIME *)P(ARG(1))) != 0;)
    X(327, XeLoadSection, 1, M32(ARG(0) + 0x18)++; return OK;) X(328, XeUnloadSection, 1, M32(ARG(0) + 0x18)--; return OK;) X(358, HalIsResetOrShutdownPending, 0, return 0;) X(360, HalInitiateShutdown, 0, die(c, "shutdown requested");)
    X(335, XcSHAInit, 1, Lock l(M); if (!g_alg) BCryptOpenAlgorithmProvider(&g_alg, BCRYPT_SHA1_ALGORITHM, 0, 0); BCRYPT_HASH_HANDLE h; BCryptCreateHash(g_alg, &h, 0, 0, 0, 0, 0); g_sha[ARG(0)] = h; return 0;) X(336, XcSHAUpdate, 3, Lock l(M); BCryptHashData(g_sha[ARG(0)], (u8 *)P(ARG(1)), ARG(2), 0); return 0;) X(337, XcSHAFinal, 2, Lock l(M); BCRYPT_HASH_HANDLE h = g_sha[ARG(0)]; BCryptFinishHash(h, (u8 *)P(ARG(1)), 20, 0); BCryptDestroyHash(h); g_sha.erase(ARG(0)); return 0;)
}
static u32 g_tick; static DWORD WINAPI tick_main(void *) { for (;;) { M32(g_tick) = (u32)GetTickCount64(); Sleep(1); } }
static bool g_trace = getenv("RT_TRACE") != nullptr;
void kernel_init(u32 thunk, u32) {
    exports(); u32 d = pool_alloc(0x400); auto data = [&](u32 o) { return d + 16 * (o == 16 ? 0 : o == 40 ? 1 : o == 156 ? 2 : o == 164 ? 3 : o == 259 ? 4 : o == 322 ? 5 : o == 323 ? 6 : o == 325 ? 7 : o == 356 ? 8 : 16); };
    for (u32 v; (v = M32(thunk)); thunk += 4) { u32 o = v & 0xFFFF; bool is = o == 16 || o == 40 || o == 156 || o == 164 || o == 259 || o == 322 || o == 323 || o == 325 || o == 354 || o == 356; M32(thunk) = is ? data(o) : 0xFE000000 + o * 16; }
    g_dpc_lock = CreateMutexW(0, FALSE, 0); g_irq = CreateEventW(0, FALSE, FALSE, 0); InitializeCriticalSection(&g_dev_lock); M32(data(40)) = 3; g_tick = data(156); M32(g_tick) = (u32)GetTickCount64(); g_links["D:"] = "\\Device\\CdRom0"; CreateThread(0, 0, tick_main, 0, 0, 0); g_isr_thread = CreateThread(0, 0, isr_main, 0, 0, 0); g_dpc_thread = CreateThread(0, 16 << 20, dpc_main, 0, STACK_SIZE_PARAM_IS_A_RESERVATION, 0);
}
bool kernel_call(Ctx *c, u32 va) {
    if (va < 0xFE000000 || va >= 0xFE002000) return false; u32 o = (va - 0xFE000000) / 16; auto i = E.find(o); if (i == E.end()) die(c, "kernel export %u is not implemented", o);
    if (g_trace && o != 277 && o != 294 && o != 119 && o != 145 && o != 289 && o != 279) logf("%s(%x, %x, %x)", i->second.name, ARG(0), ARG(1), ARG(2)); u32 r = i->second.fn(c); c->eax.d = r; c->esp.d += 4 + 4 * i->second.args; return true;
}
