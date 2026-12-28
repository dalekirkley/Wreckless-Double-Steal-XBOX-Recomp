// Audio chip: the voice processor that the game's own sound library drives, mixed in software to stereo.
// Voice descriptions live in guest memory; the library changes them by writing commands to 0xFE820000.
#include "rt.h"
#include <mmsystem.h>
#include <math.h>
#include <mutex>
enum { APU = 0xFE800000u, ISTS = 0x1000, IEN = 0x1004, FECTL = 0x1100, FENADDR = 0x115C, FEDECMETH = 0x1300, FEDECPARAM = 0x1304, FETFORCE1 = 0x1504, XGSCNT = 0x200C, VPVADDR = 0x202C, VPSGE = 0x2030, VPSSL = 0x2034, TVL2D = 0x2054, TVL3D = 0x2060, TVLMP = 0x206C };
#define A32(r) M32(APU + (r))
#define PHYS(a) (0x80000000u | ((a) & 0x03FFFFFF))
static std::recursive_mutex g_m; static u32 g_antecedent, g_current, g_sge, g_ssl; static bool g_ready;
struct Voice { double frac; u32 ssl_base[2], ssl_count[2]; int list, seg; i32 block; i16 pcm[2][65]; float l, r, fade; bool releasing; }; static Voice g_v[256];
#define TRACE(...) do { static bool on = getenv("RT_AUDIOLOG"); if (on) logf("voice: " __VA_ARGS__); } while (0)
static u32 VX(u32 v, u32 off) { return PHYS(A32(VPVADDR) + v * 0x80 + off); }
static void put(u32 v, u32 off, u32 mask, u32 val) { u32 a = VX(v, off); M32(a) = (M32(a) & ~mask) | (val & mask); }
static u32 g_raised;
static void raise(u32 bits) { volatile long *s = (volatile long *)P(APU + ISTS); long n = _InterlockedOr(s, bits) | bits; if (n & A32(IEN) & ~1u) { _InterlockedOr(s, 1); g_raised++; kernel_audio_isr(); } }
static void notify(u32 v, int which) { u32 base = A32(FENADDR); if (!base) return; M8(PHYS(base + 16 * (2 + v * 4 + which) + 15)) = 1; raise(0x40); }
static void voice_off(u32 v) { if (!(M32(VX(v, 0x54)) & 1u << 21)) return; TRACE("%02x stopped", v); put(v, 0x54, 1u << 21, 0); notify(v, M32(VX(v, 4)) & 1u << 24 ? g_v[v].list : 0); } // the library fills slot 3 itself once it has unlinked the voice

static HANDLE g_kick; // set when a voice is switched off: the library is about to wait for it to be released
void audio_write(u32 a, u32 v) {
    if (a < APU || a >= APU + 0x80000) { M32(a) = v; return; }
    // Plain registers take no lock: the interrupt routine writes them, and if it waited for the mixer, game code would run in between.
    u32 r = a - APU; volatile long *ists = (volatile long *)P(APU + ISTS);
    if (r == ISTS) { long o = *ists, n, was; for (;;) { n = o & ~v; if (!(n & A32(IEN) & ~1u)) n &= ~1u; was = _InterlockedCompareExchange(ists, n, o); if (was == o) return; o = was; } }
    if (r < 0x20000 || r >= 0x30000) { M32(a) = v; if (r == 0x2040) g_ready = true; return; }
    std::lock_guard<std::recursive_mutex> l(g_m);
    u32 m = r - 0x20000, cur = g_current & 255, h = v & 255; if (m == 0x10) return;
    switch (m) {
    case 0x120: g_antecedent = v; break;
    case 0x124: { // start: link the voice into a list, then mark it active
        u32 list = g_antecedent >> 16 & 3; TRACE("%02x start, after %08x, fmt %08x, pos %x, end %x, loop %x, base %x, pitch %d, vol %08x", h, g_antecedent, M32(VX(h, 4)), M32(VX(h, 0x58)), M32(VX(h, 0x5C)), M32(VX(h, 0x24)), M32(VX(h, 0x20)), (i16)(M32(VX(h, 0x7C)) >> 16), M32(VX(h, 0x60))); if (list) { u32 top = list == 1 ? TVL2D : list == 2 ? TVL3D : TVLMP; put(h, 0x7C, 0xFFFF, A32(top)); A32(top) = h; } else { u32 p = g_antecedent & 255; put(h, 0x7C, 0xFFFF, M32(VX(p, 0x7C))); put(p, 0x7C, 0xFFFF, h); }
        Voice &q = g_v[h]; q.frac = 0; q.block = -1; q.list = q.seg = 0; q.fade = 1; q.releasing = false; q.l = q.r = -1; if (M32(VX(h, 4)) & 1u << 24) put(h, 0x58, 0xFFFFFF, 0); put(h, 0x54, 1u << 21, 1u << 21); break; }
    case 0x128: TRACE("%02x off command", h); voice_off(h); SetEvent(g_kick); break; case 0x12C: g_v[h].releasing = true; break;
    case 0x140: put(h, 0x54, 1u << 18, v); break;
    case 0x190: g_ssl = v; break; case 0x2F8: g_current = v; break; case 0x2FC: break;
    case 0x320: g_v[cur].ssl_base[0] = v >> 8; g_v[cur].ssl_count[0] = v & 255; break; case 0x35C: g_v[cur].ssl_base[1] = v >> 8; g_v[cur].ssl_count[1] = v & 255; break;
    case 0x300: case 0x304: case 0x308: case 0x30C: case 0x310: case 0x314: case 0x318: case 0x31C: put(cur, m - 0x300, ~0u, v); break;
    case 0x360: case 0x364: case 0x368: case 0x36C: case 0x370: case 0x374: case 0x378: put(cur, m - 0x300, ~0u, v); break;
    case 0x37C: put(cur, 0x7C, 0xFFFF0000, v); break;
    case 0x3A0: put(cur, 0x20, 0xFFFFFF, v); g_v[cur].block = -1; break; case 0x3A4: put(cur, 0x24, 0xFFFFFF, v); break;
    case 0x3D8: TRACE("%02x position %x", cur, v); put(cur, 0x58, 0xFFFFFF, v); g_v[cur].block = -1; g_v[cur].frac = 0; break; case 0x3DC: TRACE("%02x end %x", cur, v); put(cur, 0x5C, 0xFFFFFF, v); break;
    case 0x804: g_sge = v; break; case 0x808: M32(PHYS(A32(VPSGE) + g_sge * 8)) = v & 0xFFFFF000; break;
    default: if (m >= 0x200 && m < 0x2C0) TRACE("headroom %x = %x", m, v); if (m >= 0x600 && m < 0x800) M32(PHYS(A32(VPSSL) + g_ssl * 8 + (m - 0x600))) = v; else M32(a) = v;
    }
}

static void adpcm(const u8 *p, int ch, i16 out[2][65]) {
    static const i16 st[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767}; static const int ix[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
    for (int c = 0; c < ch; c++) { int s = *(i16 *)(p + c * 4), k = std::min<int>(p[c * 4 + 2], 88); out[c][0] = (i16)s;
        for (int i = 0; i < 64; i++) { u8 b = p[ch * 4 + (i / 8) * 4 * ch + c * 4 + (i % 8) / 2]; int n = i & 1 ? b >> 4 : b & 15, d = st[k] >> 3; if (n & 1) d += st[k] >> 2; if (n & 2) d += st[k] >> 1; if (n & 4) d += st[k]; s = std::min(32767, std::max(-32768, n & 8 ? s - d : s + d)); k = std::min(88, std::max(0, k + ix[n & 7])); out[c][i + 1] = (i16)s; } }
}
static float gain(u32 v) { static float t[4096]; if (t[0] == 0) for (int i = 0; i < 4096; i++) t[i] = i == 4095 ? 1e-9f : powf(10.f, i / (64.f * -20.f)); return v >= 4095 ? 0 : t[v]; }
// Fetches one sample frame at position pos. Buffers go through the page list, stream packets are physical.
static void fetch(Voice &q, u32 v, u32 fmt, u32 base, bool phys, u32 pos, float *s) {
    int ch = (fmt >> 16 & 31) + 1, cont = fmt >> 30, size = fmt >> 28 & 3; if (ch > 2) ch = 2;
    auto at = [&](u32 o) -> u32 { u32 a = base + o; return phys ? PHYS(a) : PHYS(M32(PHYS(A32(VPSGE) + (a >> 12) * 8)) + (a & 4095)); };
    if (cont == 2) { i32 b = pos / 64; if (q.block != b) { u8 raw[72]; u32 n = 36 * ch; for (u32 i = 0; i < n; i += 4) *(u32 *)(raw + i) = M32(at(b * n + i)); adpcm(raw, ch, q.pcm); q.block = b; } for (int c = 0; c < ch; c++) s[c] = q.pcm[c][pos & 63] / 32768.f; }
    else { int w = cont == 0 ? 1 : cont == 1 ? 2 : 4; for (int c = 0; c < ch; c++) { u32 a = at((pos * ch + c) * w); s[c] = w == 1 ? (M8(a) - 128) / 128.f : w == 2 ? (i16)M16(a) / 32768.f : size == 2 ? ((i32)(M32(a) << 8)) / 2147483648.f : (i32)M32(a) / 2147483648.f; } }
    if (ch == 1) s[1] = s[0];
}
// The game's sound-effect program on the DSP. Voices sent to bins 11-18 (the player's own engine) are distorted there and written
// back to memory, where another voice plays the result. The effects' settings are read from the game's memory; the filters are the
// original's, the distortion curve is an approximation.
static float g_bus[8][32]; static bool g_busy[8];
static void effects(int n) {
    static float mem[8][8]; static int tail[8]; u32 table = A32(0x2040), sge = A32(VPSGE); if (!table || !sge) return; u32 out = M32(PHYS(sge + 0x7FF * 8)); if (!out) return;
    for (int e = 0; e < 8; e++) {
        u32 at = 0x2754 + e * 0x9C, page = M32(PHYS(table + (at >> 12) * 8)); if (!page) return; u32 st = PHYS(page + (at & 4095)); if (M32(st) != 0xC000 || M32(st + 0x14) != 0x1560u + e * 0x20) return; // not the expected program
        if (g_busy[e]) tail[e] = 4800; else if (tail[e] <= 0) continue; else tail[e] -= n;
        auto num = [&](int k) { return (float)((i32)(M32(st + 0x1C + k * 4) << 8) / 2147483648.0); }; float c[10], *m = mem[e]; for (int k = 0; k < 10; k++) c[k] = num(k + 1) * 2; float amount = std::min(.95f, std::max(0.f, num(0))), k = 2 * amount / (1 - amount);
        auto pass = [](const float *c, float *m, float x) { float y = c[0] * x + c[1] * m[0] + c[2] * m[1] + c[3] * m[2] + c[4] * m[3]; if (fabsf(y) < 1e-12f) y = 0; m[1] = m[0]; m[0] = x; m[3] = m[2]; m[2] = y; return y; };
        for (int i = 0; i < n; i++) { float x = pass(c, m, g_bus[e][i]); x = x * (1 + k) / (1 + k * fabsf(x)); x = pass(c + 5, m + 4, x); M32(PHYS(out + e * 0x80 + i * 4)) = (u32)(i32)(std::min(1.f, std::max(-1.f, tail[e] > 0 ? x : 0.f)) * 8388607) & 0xFFFFFF; }
    }
}
static double g_lev[256]; static u32 g_levn[256]; // testing: how loud each voice is
static void mix_voice(u32 v, float (*out)[2], int n) {
    Voice &q = g_v[v]; u32 fmt = M32(VX(v, 4)), st = M32(VX(v, 0x54)); if (st & 1u << 18 || fmt & 1u << 21) return; // paused, or a hardware sub-mix pass
    bool stream = fmt & 1u << 24, stereo = fmt & 1u << 27; double step = pow(2.0, (i16)(M32(VX(v, 0x7C)) >> 16) / 4096.0); u32 bins = M32(VX(v, 0)), a = M32(VX(v, 0x60)), b = M32(VX(v, 0x64)), c = M32(VX(v, 0x68));
    u32 vol[8] = {a >> 4 & 0xFFF, a >> 20, b >> 4 & 0xFFF, b >> 20, c >> 4 & 0xFFF, c >> 20, (a & 15) | (b & 15) << 4 | (c & 15) << 8, (a >> 16 & 15) | (b >> 16 & 15) << 4 | (c >> 16 & 15) << 8}, bin[8] = {bins & 31, bins >> 5 & 31, bins >> 10 & 31, bins >> 16 & 31, bins >> 21 & 31, bins >> 26 & 31, fmt & 31, fmt >> 5 & 31};
    float g[2][2] = {}, send[8] = {}; bool sends = false; for (int i = 0; i < 8; i++) { bool dup = false; for (int j = 0; j < i; j++) dup |= bin[j] == bin[i] && !(stereo && (i ^ j) & 1); if (dup) continue; float x = gain(vol[i]) / (1 << (v < 64 && i < 4 ? A32(0x20280) & 7 : M32(APU + 0x20200 + bin[i] * 4) & 7)), L = 0, R = 0; if (bin[i] >= 11 && bin[i] < 19 && x > 0) { send[bin[i] - 11] += x; sends = g_busy[bin[i] - 11] = true; } // send each bin to the nearer speaker
        switch (bin[i]) { case 0: case 6: L = 1; break; case 1: case 7: R = 1; break; case 2: L = R = .707f; break; case 3: L = R = .5f; break; case 4: case 8: L = .707f; break; case 5: case 9: R = .707f; break; } int src = stereo ? i & 1 : 0; g[src][0] += x * L; g[src][1] += x * R; }
    u32 pos = M32(VX(v, 0x58)) & 0xFFFFFF, end = M32(VX(v, 0x5C)) & 0xFFFFFF, loop = M32(VX(v, 0x24)) & 0xFFFFFF, base = M32(VX(v, 0x20)) & 0xFFFFFF; u32 segfmt = fmt; bool starved = false;
    auto segment = [&]() -> bool { for (int guard = 0; guard < 4; guard++) { if (q.seg < (int)q.ssl_count[q.list]) { u32 e = PHYS(A32(VPSSL) + (q.ssl_base[q.list] + q.seg) * 8), len = M32(e + 4); base = M32(e); end = (len & 0xFFFF) - 1; segfmt = (fmt & 0x3FE0FFFF) | (len >> 16 & 3) << 30 | (len >> 18 & 31) << 16; if (len & 0xFFFF) return true; q.seg++; continue; }
            if (!q.ssl_count[q.list]) return false; q.ssl_count[q.list] = 0; notify(v, q.list); q.list ^= 1; q.seg = 0; q.block = -1; } return false; };
    if (stream && !segment()) { if (!(fmt & 1u << 23)) voice_off(v); return; }
    for (int i = 0; i < n; i++) {
        float s[2], t[2]; fetch(q, v, segfmt, base, stream, pos, s); if (q.frac > 0 && pos < end && (pos & 63) != 63) { fetch(q, v, segfmt, base, stream, pos + 1, t); s[0] += (t[0] - s[0]) * (float)q.frac; s[1] += (t[1] - s[1]) * (float)q.frac; }
        if (q.releasing) { q.fade -= 1.f / 480; if (q.fade <= 0) { voice_off(v); break; } }
        if (stereo) { out[i][0] += q.fade * (s[0] * g[0][0] + s[1] * g[1][0]); out[i][1] += q.fade * (s[0] * g[0][1] + s[1] * g[1][1]); } else { out[i][0] += q.fade * s[0] * g[0][0]; out[i][1] += q.fade * s[0] * g[0][1]; }
        if (sends) for (int e = 0; e < 8; e++) g_bus[e][i] += q.fade * (stereo ? (s[0] + s[1]) / 2 : s[0]) * send[e];
        { float x = sends ? s[0] * send[0] : stereo ? s[0] * (g[0][0] + g[0][1]) + s[1] * (g[1][0] + g[1][1]) : s[0] * (g[0][0] + g[0][1]); g_lev[v] += x * x; g_levn[v]++; }
        q.frac += step; u32 adv = (u32)q.frac; q.frac -= adv; pos += adv;
        while (pos > end) { if (stream) { pos -= end + 1; q.seg++; q.block = -1; if (!segment()) { if (!(fmt & 1u << 23)) voice_off(v); starved = true; pos = 0; break; } } else if (fmt & 1u << 25) { pos = end >= loop ? loop + (pos - end - 1) % (end - loop + 1) : loop; q.block = -1; } else { voice_off(v); starved = true; pos = 0; break; } }
        if (starved) break;
    }
    put(v, 0x58, 0xFFFFFF, pos);
}
static void idle_trap(u32 v) { // tell the library that a listed voice has stopped, so that it unlinks it
    if (!(A32(FETFORCE1) & 0x8000) || (A32(FECTL) & 0xE0) == 0xE0) return; TRACE("%02x idle trap", v); A32(FEDECMETH) = 0x8000; A32(FEDECPARAM) = v; _InterlockedOr((volatile long *)P(APU + FECTL), 0xFE0); raise(0x10);
}
static u32 g_active;
static void mix(float (*out)[2], int n) {
    std::lock_guard<std::recursive_mutex> l(g_m); if (!g_ready || (A32(0x2000) & 15) == 0 || !A32(VPVADDR)) return; g_active = 0; memset(g_bus, 0, sizeof g_bus); memset(g_busy, 0, sizeof g_busy);
    for (u32 top : {(u32)TVL2D, (u32)TVL3D, (u32)TVLMP}) { u32 v = A32(top) & 0xFFFF; for (int guard = 0; v != 0xFFFF && v < 256 && guard < 256; guard++) { u32 nx = M32(VX(v, 0x7C)) & 0xFFFF; if (M32(VX(v, 0x54)) & 1u << 21) { g_active++; mix_voice(v, out, n); } else idle_trap(v); v = nx; } }
    static bool off = getenv("RT_NOFX"); if (!off) effects(n); A32(XGSCNT) += n;
    static int stress = getenv("RT_STRESS") ? atoi(getenv("RT_STRESS")) : 0; if (stress) { LARGE_INTEGER f, t0, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0); do QueryPerformanceCounter(&t); while ((t.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart < stress); } // hold the lock longer, to provoke races
    static bool bad; if (!bad) { u8 seen[256] = {}; for (u32 top : {(u32)TVL2D, (u32)TVL3D, (u32)TVLMP}) for (u32 v = A32(top) & 0xFFFF; v < 256; v = M32(VX(v, 0x7C)) & 0xFFFF) if (seen[v]++) { bad = true; logf("audio: FAULT voice list %x loops at voice %02x", top, v); break; }
        for (u32 v = 0; v < 256 && !bad; v++) if (!seen[v] && M32(VX(v, 0x54)) & 1u << 21) { bad = true; logf("audio: FAULT voice %02x is playing but in no list", v); } }
    static std::string was; std::string now; char b[32]; for (u32 v = A32(TVL2D) & 0xFFFF, k = 0; v < 256 && k < 12; k++, v = M32(VX(v, 0x7C)) & 0xFFFF) { snprintf(b, 32, " %02x%s", v, M32(VX(v, 0x54)) & 1u << 21 ? "" : "*"); now += b; }
    if (now != was) { TRACE("list%s, control %x status %x", now.c_str(), A32(FECTL), A32(ISTS)); was = now; }
}
// Release stopped voices at once instead of at the next block of sound. The library waits for this with the game held up behind it.
static void service() {
    u8 seen[256] = {}; LARGE_INTEGER f, t0, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    for (;;) {
        { std::lock_guard<std::recursive_mutex> l(g_m); if (!g_ready || (A32(0x2000) & 15) == 0 || !A32(VPVADDR)) return;
            if ((A32(FECTL) & 0xE0) != 0xE0) { // the last one has been dealt with
                u32 pick = ~0u; for (u32 top : {(u32)TVL2D, (u32)TVL3D, (u32)TVLMP}) { u32 v = A32(top) & 0xFFFF; for (int guard = 0; v != 0xFFFF && v < 256 && guard < 256; guard++) { if (pick == ~0u && !seen[v] && !(M32(VX(v, 0x54)) & 1u << 21) && !(M32(VX(v, 4)) & 1u << 23)) pick = v; v = M32(VX(v, 0x7C)) & 0xFFFF; } }
                if (pick == ~0u) return; seen[pick] = 1; idle_trap(pick); } }
        for (int i = 0; i < 50; i++) YieldProcessor(); QueryPerformanceCounter(&t); if (t.QuadPart - t0.QuadPart > f.QuadPart / 500) return; // the regular pass picks up the rest
    }
}
static DWORD WINAPI audio_main(void *) {
    enum { N = 256, B = 8 }; static i16 pcm[B][N][2]; static WAVEHDR hd[B]; HWAVEOUT w = 0; HANDLE ev = CreateEventW(0, 0, 0, 0); WAVEFORMATEX f = {WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); static bool quiet = getenv("RT_MUTE") && atoi(getenv("RT_MUTE")) == 2; /* 2: use the device, but play silence */ if (getenv("RT_MUTE") && !quiet || waveOutOpen(&w, WAVE_MAPPER, &f, (DWORD_PTR)ev, 0, CALLBACK_EVENT)) { w = 0; logf("audio: no output device, running silently"); }
    for (int i = 0; i < B && w; i++) { hd[i].lpData = (char *)pcm[i]; hd[i].dwBufferLength = sizeof pcm[i]; waveOutPrepareHeader(w, &hd[i], sizeof hd[i]); hd[i].dwFlags |= WHDR_DONE; }
    FILE *wav = getenv("RT_WAV") ? fopen("sound.raw", "wb") : 0; LARGE_INTEGER qf, t0, t; QueryPerformanceFrequency(&qf); QueryPerformanceCounter(&t0); u64 made = 0; double peak = 0, sum = 0; u32 cnt = 0; ULONGLONG next = GetTickCount64() + 5000;
    for (int k = 0;; k = (k + 1) % B) {
        if (w) while (!(hd[k].dwFlags & WHDR_DONE)) { HANDLE both[2] = {ev, g_kick}; if (WaitForMultipleObjects(2, both, FALSE, 20) == WAIT_OBJECT_0 + 1) service(); } else for (;;) { QueryPerformanceCounter(&t); if ((double)(t.QuadPart - t0.QuadPart) / qf.QuadPart * 48000 >= made) break; if (WaitForSingleObject(g_kick, 1) == WAIT_OBJECT_0) service(); }
        u32 table = A32(0x2040); if (table) if (u32 page = M32(PHYS(table)) & 0x03FFF000) { volatile u32 *cmd = (volatile u32 *)P(PHYS(page + 0x810)); if (*cmd) *cmd = 0; } // answer the DSP mailbox
        float o[N][2] = {}; for (int i = 0; i < N; i += 32) mix(o + i, 32); made += N;
        for (int i = 0; i < N; i++) for (int c = 0; c < 2; c++) { float x = o[i][c]; peak = std::max(peak, (double)fabsf(x)); sum += x * x; pcm[k][i][c] = (i16)(std::min(1.f, std::max(-1.f, x)) * 32767); } cnt += N;
        if (wav) fwrite(pcm[k], sizeof pcm[k], 1, wav); if (quiet) memset(pcm[k], 0, sizeof pcm[k]); if (w) waveOutWrite(w, &hd[k], sizeof hd[k]);
        static FILE *vf = getenv("RT_VOICES") ? fopen("voices.txt", "w") : 0; if (vf && k == 0 && g_ready && A32(VPVADDR)) { // testing: every voice, about 23 times a second
            fprintf(vf, "T %.3f state %u rev", made / 48000., M32(0x16D820)); for (u32 v = 0; v < 256; v++) { u32 s = M32(VX(v, 0x54)); if (s & 1u << 21) fprintf(vf, " | %02x L%.5f G%x,%x b%x p%x/%x f%d v%03x,%03x,%03x,%03x,%03x,%03x%s%s", v, g_levn[v] ? sqrt(g_lev[v] / g_levn[v]) : 0., M32(VX(v, 0)), M32(VX(v, 4)), M32(VX(v, 0x20)) & 0xFFFFFF, M32(VX(v, 0x58)) & 0xFFFFFF, M32(VX(v, 0x5C)) & 0xFFFFFF, (i16)(M32(VX(v, 0x7C)) >> 16), M32(VX(v, 0x60)) >> 4 & 0xFFF, M32(VX(v, 0x60)) >> 20, M32(VX(v, 0x64)) >> 4 & 0xFFF, M32(VX(v, 0x64)) >> 20, M32(VX(v, 0x68)) >> 4 & 0xFFF, M32(VX(v, 0x68)) >> 20, s & 1u << 18 ? " paused" : "", M32(VX(v, 4)) & 1u << 25 ? " loop" : ""); } memset(g_lev, 0, sizeof g_lev); memset(g_levn, 0, sizeof g_levn); fprintf(vf, "\n"); }
        if (GetTickCount64() >= next) { next += 5000; if (peak > 0 || g_active) logf("audio: %u voices, peak %.2f, level %.3f, %u interrupts", g_active, peak, sqrt(sum / cnt / 2), g_raised); peak = sum = 0; cnt = 0; if (wav) fflush(wav); }
    }
}
void audio_init() { g_kick = CreateEventW(0, 0, 0, 0); CreateThread(0, 0, audio_main, 0, 0, 0); }
