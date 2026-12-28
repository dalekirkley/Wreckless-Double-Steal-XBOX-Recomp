#include "rt.h"
#include <stdio.h>
#include <stdarg.h>
#include <vector>
#include <map>
extern "C" GuestFn g_dispatch[CODE_HI - CODE_LO] = {};
static FILE *g_log; static thread_local Ctx *t_ctx;
void set_ctx(Ctx *c) { t_ctx = c; }
void logf(const char *f, ...) {
    char b[1024]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
    static ULONGLONG t0 = GetTickCount64(); double t = (GetTickCount64() - t0) / 1000.0; fprintf(stderr, "[%lu] %7.2f %s\n", GetCurrentThreadId(), t, b); if (g_log) { fprintf(g_log, "[%lu] %s\n", GetCurrentThreadId(), b); fflush(g_log); }
}
static bool readable(u32 a) { MEMORY_BASIC_INFORMATION m; return VirtualQuery(P(a), &m, sizeof m) && m.State == MEM_COMMIT && !(m.Protect & PAGE_NOACCESS); }
void dump(Ctx *c) {
    if (!c) return;
    logf("eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x esp=%08x", c->eax.d, c->ebx.d, c->ecx.d, c->edx.d, c->esi.d, c->edi.d, c->ebp.d, c->esp.d);
    std::string s; char b[16]; int n = 0; // likely return addresses, innermost first
    for (u32 a = c->esp.d & ~3u, k = 0; k < 400 && n < 24 && readable(a); a += 4, k++) {
        u32 v = M32(a); if (v < 0x11000 || v > 0x14F000) continue;
        if (M8(v - 5) == 0xE8 || (M8(v - 6) == 0xFF && M8(v - 5) == 0x15) || (M8(v - 2) == 0xFF) || (M8(v - 3) == 0xFF)) { snprintf(b, 16, " %x", v); s += b; n++; }
    }
    logf("guest stack:%s", s.c_str());
    auto show = [](const char *n, u32 p) { u32 w[8]; SIZE_T got = 0; if (p < 0x10000 || !ReadProcessMemory(GetCurrentProcess(), P(p & ~3u), w, 32, &got) || got != 32) return; logf("  %s %08x: %08x %08x %08x %08x %08x %08x %08x %08x", n, p, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]); };
    if (getenv("RT_DUMPMEM")) { show("esp", c->esp.d); show("eax", c->eax.d); show("ebx", c->ebx.d); show("ecx", c->ecx.d); show("edx", c->edx.d); show("esi", c->esi.d); show("edi", c->edi.d); show("edi-4c", c->edi.d - 0x4C); show("edi-54", c->edi.d - 0x54); }
}
static bool g_alone; // started without arguments, as by a double-click
void die(Ctx *c, const char *f, ...) {
    char b[1024]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
    logf("STOP: %s", b); dump(c ? c : t_ctx);
    static volatile long once; if (g_alone && !_InterlockedExchange(&once, 1)) { wchar_t me[1024]; GetModuleFileNameW(0, me, 1024); std::wstring cmd = L"\"" + std::wstring(me) + L"\" --stopped"; STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi; CreateProcessW(0, &cmd[0], 0, 0, FALSE, 0, 0, 0, &si, &pi); } // the message comes from a new process: this one is in no state to show it
    ExitProcess(3);
}
extern "C" void rt_trap(Ctx *c, u32 va) { die(c, "untranslated code reached at %08x", va); }
extern "C" void rt_calli_slow(Ctx *c, u32 va) { if (!kernel_call(c, va)) die(c, "indirect call to unknown address %08x", va); }
extern "C" void hle_memmove(Ctx *c) { u32 d = ARG(0); memmove(P(d), P(ARG(1)), ARG(2)); c->eax.d = d; c->esp.d += 4; }
static thread_local std::map<u32, JmpSlot *> t_jmp;
extern "C" JmpSlot *rt_jmpslot(Ctx *c, u32 b) { JmpSlot *&s = t_jmp[b]; if (!s) s = (JmpSlot *)_aligned_malloc(sizeof(JmpSlot), 16); s->saved = *c; s->seh = M32(c->fs); return s; }
extern "C" void hle_longjmp(Ctx *c) {
    u32 b = ARG(0), v = ARG(1); auto i = t_jmp.find(b); if (i == t_jmp.end()) die(c, "longjmp without setjmp (%08x)", b);
    JmpSlot *s = i->second; *c = s->saved; M32(c->fs) = s->seh; c->eax.d = v ? v : 1;
    ((_JUMP_BUFFER *)s->buf)->Frame = 0; longjmp(s->buf, 1); // plain register restore, no unwinding
}
extern "C" u64 rt_tsc(void) { LARGE_INTEGER f, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t); return (u64)((double)t.QuadPart * 733333333.0 / f.QuadPart); }
static u32 g_watch;
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *e) {
    auto *r = e->ExceptionRecord;
    if (r->ExceptionCode == EXCEPTION_SINGLE_STEP) { static int n; if (n++ < 6) { logf("watchpoint: value %08x", M32(g_watch)); dump(t_ctx); } e->ContextRecord->Dr6 = 0; if (n > 6) e->ContextRecord->Dr7 = 0; return EXCEPTION_CONTINUE_EXECUTION; }
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        u64 a = r->ExceptionInformation[1], host = (u64)r->ExceptionAddress - (u64)GetModuleHandleW(0);
        if (a - GUEST_BASE < 0x100000000ull) die(0, "guest %s of unmapped address %08x (host rva %llx)", r->ExceptionInformation[0] ? "write" : "read", (u32)(a - GUEST_BASE), host);
        die(0, "host access violation at rva %llx, address %llx", host, a);
    }
    if (r->ExceptionCode == EXCEPTION_INT_DIVIDE_BY_ZERO || r->ExceptionCode == EXCEPTION_STACK_OVERFLOW) die(0, "exception %08lx", r->ExceptionCode);
    return EXCEPTION_CONTINUE_SEARCH;
}
// Now and then Windows has already put something in the address range that the game needs. A new process gets a new layout.
static void relaunch() {
    DWORD e = GetLastError(); wchar_t v[8] = L"0"; GetEnvironmentVariableW(L"RT_RETRY", v, 8); int n = _wtoi(v); if (n >= 8) { SetLastError(e); return; }
    swprintf(v, 8, L"%d", n + 1); SetEnvironmentVariableW(L"RT_RETRY", v); STARTUPINFOW si = {sizeof si}; GetStartupInfoW(&si); PROCESS_INFORMATION pi; std::wstring cmd = GetCommandLineW(); if (g_log) fclose(g_log), g_log = 0;
    if (!CreateProcessW(0, &cmd[0], 0, 0, TRUE, 0, 0, 0, &si, &pi)) { SetLastError(e); return; }
    WaitForSingleObject(pi.hProcess, INFINITE); DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code); ExitProcess(code);
}
static void map_guest() {
    if (getenv("RT_TESTRETRY") && !getenv("RT_RETRY")) VirtualAlloc((void *)(GUEST_BASE + 0x84000000ull), 65536, MEM_RESERVE, PAGE_NOACCESS); // testing only: be in the way once
    auto need = [](void *p, u64 want) { if ((u64)p != want) relaunch(); if ((u64)p != want) die(0, "cannot reserve guest memory at %llx (error %lu)", want, GetLastError()); };
    need(VirtualAlloc((void *)GUEST_BASE, 0x80000000, MEM_RESERVE, PAGE_READWRITE), GUEST_BASE);
    HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, 0, PAGE_READWRITE, 0, 64 << 20, 0); // 64 MB of RAM, seen cached and write-combined
    for (u64 v : {0x80000000ull, 0xF0000000ull}) need(MapViewOfFileEx(m, FILE_MAP_ALL_ACCESS, 0, 0, 0, (void *)(GUEST_BASE + v)), GUEST_BASE + v);
    need(VirtualAlloc((void *)(GUEST_BASE + 0x84000000ull), 0x6C000000, MEM_RESERVE, PAGE_NOACCESS), GUEST_BASE + 0x84000000ull);
    need(VirtualAlloc((void *)(GUEST_BASE + 0xF4000000ull), 0x0C000000, MEM_RESERVE, PAGE_NOACCESS), GUEST_BASE + 0xF4000000ull);
    VirtualAlloc(P(0xFD000000), 0x1000000, MEM_COMMIT, PAGE_READWRITE); VirtualAlloc(P(0xFE800000), 0x500000, MEM_COMMIT, PAGE_READWRITE);
}
// RT_WATCH=n: after n seconds print where every guest thread is, then exit.
// RT_WIN=frame completes mission A-1 at that frame, by setting what destroying the last car sets (testing only)
u32 gpu_frame();
static DWORD WINAPI win_test(void *) {
    u32 f = atoi(getenv("RT_WIN")); while (gpu_frame() < f) Sleep(5); int n = 0;
    for (u64 a = 0x10000; a < 0xF0000000ull;) {
        MEMORY_BASIC_INFORMATION m; if (!VirtualQuery(P((u32)a), &m, sizeof m)) break; u64 e = (u64)m.BaseAddress - GUEST_BASE + m.RegionSize;
        if (m.State == MEM_COMMIT && !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD))) for (u64 q = a; q + 0x300 < e; q += 4) if (M32((u32)q) == 0x151EB4 && M32((u32)q + 0x2B0) - 1 < 8) { u32 o = (u32)q; logf("test: mission object %08x, state %u, %u cars left", o, M32(o + 0x2AC), M32(o + 0x2B0)); if (!n++) { M32(o + 0x2B0) = 0; M32(o + 0x2C0) = 0x5A; M32(o + 0x2AC) = 1; } }
        a = e; }
    logf("test: %s", n ? "mission marked as won" : "no mission object found"); return 0;
}
// RT_WATCHMEM=addr:seconds reports which guest code writes a 32-bit word
static DWORD WINAPI memwatch(void *) {
    char *q; g_watch = strtoul(getenv("RT_WATCHMEM"), &q, 16); Sleep(atoi(q + 1) * 1000);
    kernel_each_thread([](HANDLE h) { if (!h) return; SuspendThread(h); CONTEXT x = {}; x.ContextFlags = CONTEXT_DEBUG_REGISTERS; GetThreadContext(h, &x); x.Dr0 = (u64)P(g_watch); x.Dr7 = 1 | 0xDull << 16; SetThreadContext(h, &x); ResumeThread(h); }); return 0;
}
// RT_PROF=seconds samples every thread for six seconds from then on and writes instruction addresses to prof.txt
#include <tlhelp32.h>
static DWORD WINAPI profiler(void *) {
    Sleep(atoi(getenv("RT_PROF")) * 1000); std::vector<HANDLE> th; std::vector<DWORD> id; HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); THREADENTRY32 e = {sizeof e};
    for (BOOL k = Thread32First(s, &e); k; k = Thread32Next(s, &e)) if (e.th32OwnerProcessID == GetCurrentProcessId() && e.th32ThreadID != GetCurrentThreadId()) { th.push_back(OpenThread(THREAD_ALL_ACCESS, 0, e.th32ThreadID)); id.push_back(e.th32ThreadID); }
    std::vector<std::pair<DWORD, u64>> out; out.reserve(400000); u64 base = (u64)GetModuleHandleW(0); ULONGLONG end = GetTickCount64() + 6000;
    while (GetTickCount64() < end) { for (size_t i = 0; i < th.size(); i++) { CONTEXT c; c.ContextFlags = CONTEXT_CONTROL; if (SuspendThread(th[i]) == (DWORD)-1) continue; if (GetThreadContext(th[i], &c)) { u64 a = c.Rip - base; static u64 lim = base + ((IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew))->OptionalHeader.BaseOfCode + ((IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew))->OptionalHeader.SizeOfCode;
        if (c.Rip < base || c.Rip >= lim) { u64 st[512]; SIZE_T got = 0; ReadProcessMemory(GetCurrentProcess(), (void *)c.Rsp, st, sizeof st, &got); for (size_t k = 0; k < got / 8; k++) if (st[k] > base + 0x1000 && st[k] < lim) { a = (st[k] - base) | 1ull << 40; break; } }
        if (out.size() < 400000) out.push_back({id[i], a}); } ResumeThread(th[i]); } Sleep(1); }
    if (FILE *f = fopen("prof.txt", "w")) { for (auto &o : out) fprintf(f, "%lu %llx\n", o.first, o.second); fclose(f); } logf("profile written"); return 0;
}
// RT_STALL=1: whenever no new frame has come for 60 ms, print what every game thread is doing
void kernel_dpc_check();
static DWORD WINAPI stall_watch(void *) {
    u32 last = 0; ULONGLONG t = GetTickCount64(); bool said = false; int left = 12;
    for (;; Sleep(2)) { u32 f = gpu_frame(); if (f > 800) kernel_dpc_check(); if (f != last) { last = f; t = GetTickCount64(); said = false; } else if (!said && f > 750 && GetTickCount64() - t > 60 && left-- > 0) { said = true; logf("stall: frame %u", f); kernel_dump_threads(); } }
}
static DWORD WINAPI watchdog(void *n) { Sleep((DWORD)(size_t)n * 1000); logf("watchdog: guest threads"); kernel_dump_threads(); if (getenv("RT_GPU")) gpu_dump(); ExitProcess(4); }
void kernel_reserve_cpu();
int wmain(int argc, wchar_t **argv) {
    auto tell = [](const wchar_t *m) { MessageBoxW(0, m, L"Wreckless", MB_ICONERROR | MB_SETFOREGROUND); return 2; }; std::wstring from = argc > 1 ? argv[1] : L"";
    if (from == L"--stopped") return tell(L"The game stopped unexpectedly.\n\nThe reason is in wreckless.log, next to wreckless.exe.");
    if (from.empty()) { // use what is beside the program
        g_alone = true; wchar_t me[1024]; GetModuleFileNameW(0, me, 1024); std::wstring d = me; SetCurrentDirectoryW(d.substr(0, d.find_last_of(L'\\')).c_str());
        for (const wchar_t *n : {L"game", L"wreckless.iso"}) if (from.empty() && GetFileAttributesW(n) != INVALID_FILE_ATTRIBUTES) from = n;
        if (from.empty()) return tell(L"The game's files were not found.\n\nExtract the whole zip first, and keep the \"game\" folder next to wreckless.exe."); }
    g_log = _wfopen(L"wreckless.log", L"w"); if (!g_log && g_alone) return tell(L"This folder cannot be written to, so games and settings could not be saved.\n\nMove the whole folder somewhere else, such as the desktop."); AddVectoredExceptionHandler(1, on_fault); map_guest();
    if (getenv("RT_PROF")) CreateThread(0, 0, profiler, 0, 0, 0);
    if (getenv("RT_STALL")) CreateThread(0, 0, stall_watch, 0, 0, 0);
    if (getenv("RT_WIN")) CreateThread(0, 0, win_test, 0, 0, 0);
    if (getenv("RT_WATCHMEM")) CreateThread(0, 0, memwatch, 0, 0, 0);
    if (const char *w = getenv("RT_WATCH")) CreateThread(0, 0, watchdog, (void *)(size_t)atoi(w), 0, 0);
    if (!iso_open(from.c_str())) die(0, "not an original Xbox disc image or game folder");
    u64 off; u32 size; bool dir; if (!iso_find("DSTEAL_US.xbe", &off, &size, &dir)) die(0, "DSTEAL_US.xbe is not on this disc");
    std::vector<u8> x(size); iso_read(off, x.data(), size);
    auto u = [&](u32 o) { u32 v; memcpy(&v, &x[o], 4); return v; };
    u32 base = u(0x104), image = u(0x10C), entry = u(0x128) ^ 0xA8FC57AB, thunk = u(0x158) ^ 0x5B6D40B6;
    if (base != 0x10000 || entry != 0xEB57E || image != 0x1CB3C0) die(0, "this build supports the US executable only");
    VirtualAlloc(P(base), 0x1F0000, MEM_COMMIT, PAGE_READWRITE); memcpy(P(base), x.data(), u(0x108));
    for (u32 i = 0, s = u(0x120) - base; i < u(0x11C); i++, s += 0x38) memcpy(P(u(s + 4)), &x[u(s + 12)], u(s + 16));
    if (getenv("RT_MISSION")) for (int i = 0; i < 20; i++) M32(0x153278 + i * 4) = atoi(getenv("RT_MISSION")); // testing only: every menu entry starts this mission (0-9 = map A01-A10, 10-19 = B01-B10)
    for (u32 i = 0; i < g_nfuncs; i++) g_dispatch[g_funcs[i].va - CODE_LO] = g_funcs[i].fn;
    settings_init();
    kernel_reserve_cpu(); render_init(); gpu_init(); audio_init(); kernel_init(thunk, 0x200000);
    logf("loaded %u functions, entry %08x", g_nfuncs, entry);
    u32 h = kernel_start_thread(entry, 0, 0, 0x40000, 0, false); (void)h;
    MSG msg; while (GetMessageW(&msg, 0, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}
