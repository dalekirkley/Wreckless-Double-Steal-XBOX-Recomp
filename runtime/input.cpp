// Controllers: the console's input API mapped to XInput pads, with the keyboard standing in for pad 1.
#include "rt.h"
#include <xinput.h>
enum { GAMEPAD_TYPE = 0x1478A0, HANDLE_BASE = 0x50414400 };
u32 gpu_frame();
#define RET(v, n) do { c->eax.d = (u32)(v); c->esp.d += 4 + 4 * (n); return; } while (0)
void kernel_signal_handle(u32 h);
static u32 g_packet[4]; static XINPUT_GAMEPAD g_last[4]; static u32 g_known; static bool g_focus_any = getenv("RT_ANYFOCUS") != nullptr;
static u32 connected() { // probing empty slots is slow, so do it every two seconds
    static ULONGLONG next; static u32 mask = 1; ULONGLONG n = GetTickCount64();
    if (n >= next) { next = n + 2000; u32 m = 1; XINPUT_STATE s; for (int i = 0; i < 4; i++) if (!XInputGetState(i, &s)) m |= 1u << i; mask = m; }
    return mask;
}
static bool key(int k) { return (GetAsyncKeyState(k) & 0x8000) != 0; }
static bool focused() { DWORD p = 0; GetWindowThreadProcessId(GetForegroundWindow(), &p); return p == GetCurrentProcessId() || g_focus_any; }
// RT_PRESS="120:10,300:1000": hold these XInput button bits for 8 frames from the given frame (testing only)
static WORD scripted() {
    static const char *e = getenv("RT_PRESS"); if (!e) return 0; u32 now = gpu_frame(); WORD r = 0;
    for (const char *p = e; *p;) { char *q; u32 f = strtoul(p, &q, 10); if (*q != ':') break; u32 b = strtoul(q + 1, &q, 16); if (now >= f && now < f + 8) r |= (WORD)b; p = *q == ',' ? q + 1 : q; if (*q != ',') break; }
    return r;
}
// Missions run at 60 pictures a second unless that is switched off. The menus always run at 30.
extern "C" { u32 g_pace = 2, g_wait = 2, g_late = (u32)-2, g_tick = 1; }
extern "C" void f_0002FE10(Ctx *);
// At the start of each picture of a mission: decide how many logic steps it stands for (g_pace), how many screen refreshes it
// should last (g_wait), and whether it does the work that the game does once per picture at 30 a second (g_tick). That work
// falls on even values of the mission clock, as it did originally, so a mission plays out the same at either rate. The
// scripted introduction (state 3) stays at 30: it places the cars 30 times a second and hands over after an even step. When the
// computer cannot keep up, a picture stands for two steps, so the game drops pictures rather than slowing down.
extern "C" void rt_picture(Ctx *c) {
    u32 clk = M32(0x16D820), o = c->esi.d; static u32 last_clk, last_steps = 1, debt, last_tick, dump = getenv("RT_DUMPAT") ? atoi(getenv("RT_DUMPAT")) : 0, sane;
    static u32 from = getenv("RT_PACEFRAME") ? atoi(getenv("RT_PACEFRAME")) : 0, at = getenv("RT_PACEAT") ? atoi(getenv("RT_PACEAT")) : 0, jitter = getenv("RT_JITTER") ? atoi(getenv("RT_JITTER")) : 0; // testing: 30 until this frame, or this mission clock; random late pictures
    if (clk < 100) sane = 1; static bool on; if (at && sane && clk >= at) on = true;
    static bool now60; if (g_set.sixty || !(clk & 1)) now60 = g_set.sixty; // at 30 the clock counts in twos, so go back to it on an even value
    bool sixty = now60 && M32(o + 0x10) > 3 && !(from && gpu_frame() < from) && !(at && !on);
    if (!sixty) g_pace = g_wait = 2, g_late = (u32)-2, g_tick = 1, debt = 0;
    else {
        u32 e = M32(o + 0x1FC); debt = e > 10 ? 0 : std::min(3, std::max(0, (int)(debt + e - last_steps)));
        if (jitter) { jitter = jitter * 1664525 + 1013904223; if ((jitter >> 16 & 7) == 0) debt = 2; }
        bool stopped = clk == last_clk, even = !(clk & 1); g_pace = !stopped && even && debt ? 2 : 1;
        g_tick = stopped ? !last_tick : even; g_wait = g_pace - std::min(debt, g_pace); g_late = (u32)-1000;
    }
    static FILE *tf = getenv("RT_TIMES") ? fopen("steps.txt", "w") : 0; if (tf) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); fprintf(tf, "%u %.3f %u %u %u\n", clk, t.QuadPart * 1000.0 / f.QuadPart, M32(o + 0x10), g_pace, M32(o + 0x1FC)); }
    last_tick = g_tick; last_clk = clk; last_steps = g_pace; if (!sane) return;
    static bool pos = getenv("RT_POS"); u32 cam = M32(0x155EE8); // RT_POS: log the camera at every picture
    if (pos && cam) { u32 o = c->esi.d, car = 0; Ctx k = *c; if (M32(o + 0x164) - 1 < 4 && M32(o + 0x168) && M32(M32(o + 0x168) + 0xFC)) { k.ecx.d = M32(o + 0x168); k.esp.d -= 4; M32(k.esp.d) = 0; f_0002FE10(&k); car = k.eax.d; }
        logf("cam %u %.3f %.3f %.3f fov %.4f %.4f st %u play %u car %.3f %.3f", clk, MF32(cam + 0x8C8), MF32(cam + 0x8CC), MF32(cam + 0x8D0), MF32(cam + 0x978), MF32(cam + 0x97C), M32(o + 0x10), M32(o + 0x1C0), car ? MF32(car + 0x30) : 0, car ? MF32(car + 0x38) : 0); }
    if (dump && clk >= dump) { dump = 0; FILE *f = fopen("ram.bin", "wb"); fwrite(P(0x80000000), 1, 64 << 20, f); fclose(f); f = fopen("low.bin", "wb"); for (u32 a = 0x10000; a < 0x1000000; a += 4096) { static u8 z[4096]; MEMORY_BASIC_INFORMATION m; VirtualQuery(P(a), &m, sizeof m); fwrite(m.State == MEM_COMMIT && !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ? (u8 *)P(a) : z, 1, 4096, f); } fclose(f); logf("test: memory saved at clock %u", clk); }
}
// Some sparks and flashes are drawn once and removed. At 60 pictures a second they stay for two, to be seen for as long.
extern "C" int rt_keep_once(u32 slot) { static u8 seen[1 << 16]; u8 &f = seen[slot >> 2 & 0xFFFF]; return g_pace == 1 && (f ^= 1); }
extern "C" {
void hle_XInitDevices(Ctx *c) { RET(0, 2); }
void hle_XGetDevices(Ctx *c) { u32 t = ARG(0), m = t == GAMEPAD_TYPE ? connected() : 0; if (t == GAMEPAD_TYPE) g_known = m; RET(m, 1); }
void hle_XGetDeviceChanges(Ctx *c) {
    u32 in = 0, out = 0; if (ARG(0) == GAMEPAD_TYPE) { u32 m = connected(); in = m & ~g_known; out = g_known & ~m; g_known = m; }
    M32(ARG(1)) = in; M32(ARG(2)) = out; RET((in | out) != 0, 3);
}
void hle_XInputOpen(Ctx *c) { bool ok = ARG(0) == GAMEPAD_TYPE && ARG(1) < 4; RET(ok ? HANDLE_BASE + ARG(1) : 0, 4); }
void hle_XInputClose(Ctx *c) { RET(0, 1); }
void hle_XInputGetCapabilities(Ctx *c) { u32 p = ARG(1); memset(P(p), 0, 25); M8(p) = 1; memset(P(p + 3), 0xFF, 22); RET(0, 2); }
void hle_XInputGetState(Ctx *c) {
    u32 i = ARG(0) - HANDLE_BASE, p = ARG(1); if (i >= 4) RET(1167, 2);
    XINPUT_STATE s = {}; XInputGetState(i, &s); XINPUT_GAMEPAD &g = s.Gamepad;
    if (i == 0) { g.wButtons |= scripted(); static int gas = getenv("RT_GAS") ? atoi(getenv("RT_GAS")) : 0; static u32 gasend = getenv("RT_GASEND") ? atoi(getenv("RT_GASEND")) : ~0u; if (gas && (int)gpu_frame() >= gas && gpu_frame() < gasend) {
        static u32 seed = getenv("RT_BOT") ? atoi(getenv("RT_BOT")) : 0, r, until; g.bRightTrigger = 255; // RT_BOT=seed: drive at random, for soak tests
        if (seed) { u32 f = gpu_frame(); if (f >= until) { r = seed = seed * 1664525 + 1013904223; until = f + 10 + (r >> 8 & 31); } g.sThumbLX = (i16)(((int)(r >> 16 & 3) - 1) * 30000 % 32767); if ((r >> 20 & 7) == 0) { g.bRightTrigger = 0; g.bLeftTrigger = 255; until = std::max(until, f + 1); } } } }
    if (i == 0 && focused()) {
        struct { int k; WORD b; } map[] = {{VK_UP, 1}, {VK_DOWN, 2}, {VK_LEFT, 4}, {VK_RIGHT, 8}, {VK_RETURN, 0x10}, {VK_BACK, 0x20}, {VK_SPACE, XINPUT_GAMEPAD_A}, {VK_ESCAPE, XINPUT_GAMEPAD_B}, {'X', XINPUT_GAMEPAD_X}, {'C', XINPUT_GAMEPAD_Y}, {'Q', XINPUT_GAMEPAD_LEFT_SHOULDER}, {'E', XINPUT_GAMEPAD_RIGHT_SHOULDER}};
        for (auto &m : map) if (key(m.k)) g.wButtons |= m.b;
        if (key('A')) g.sThumbLX = -32768; if (key('D')) g.sThumbLX = 32767; if (key('W')) g.bRightTrigger = 255; if (key('S')) g.bLeftTrigger = 255;
    }
    if (memcmp(&g, &g_last[i], sizeof g)) { g_last[i] = g; g_packet[i]++; }
    M32(p) = g_packet[i]; M16(p + 4) = g.wButtons & 0xFF; // low byte has the same layout on both systems
    const WORD ab[6] = {XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y, XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER};
    for (int k = 0; k < 6; k++) M8(p + 6 + k) = g.wButtons & ab[k] ? 255 : 0;
    M8(p + 12) = g.bLeftTrigger; M8(p + 13) = g.bRightTrigger; M16(p + 14) = g.sThumbLX; M16(p + 16) = g.sThumbLY; M16(p + 18) = g.sThumbRX; M16(p + 20) = g.sThumbRY; RET(0, 2);
}
void hle_XInputSetState(Ctx *c) {
    u32 i = ARG(0) - HANDLE_BASE, p = ARG(1); if (i >= 4) RET(1167, 2);
    XINPUT_VIBRATION v = {M16(p + 0x42), M16(p + 0x44)}; XInputSetState(i, &v); M32(p) = 0; if (M32(p + 4)) kernel_signal_handle(M32(p + 4)); RET(0, 2);
}
}
