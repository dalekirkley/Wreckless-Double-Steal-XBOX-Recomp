// Direct3D 11 back end: turns NV2A state into shaders, textures and draws.
#include "rt.h"
#include <d3d11.h>
#include <dxgi1_5.h>
#include <d3dcompiler.h>
#include <map>
#include <set>
#include <deque>
#include <memory>
#include <string>
#include <vector>
#include <stdio.h>
#include <math.h>
#define S(m) st[(m) >> 2]
#define VRAM(a) ((u8 *)P(0x80000000 | ((a) & 0x03FFFFFF)))
typedef std::string Str;
static ID3D11Device *dev; static ID3D11DeviceContext *ctx; static IDXGISwapChain *chain; static HWND g_wnd;
static ID3D11Buffer *cb;
struct Target { ID3D11Texture2D *t; ID3D11RenderTargetView *rtv; ID3D11ShaderResourceView *srv; u32 w, h; };
struct Depth { ID3D11Texture2D *t; ID3D11DepthStencilView *v; ID3D11ShaderResourceView *srv; float k; }; static std::map<u32, Depth *> depth_at; static u32 zaddr;
static std::map<u32, Target> targets; static std::map<u64, Depth> depths; static Target *cur; static Depth *curz;
u32 gpu_frame(); static u32 g_seen; // RT_WHEN=text: the frame in which a message with this text was first logged. RT_DUMP then counts from there, and RT_SHOT lasts 200 frames
static void once(const Str &s) { static std::set<Str> seen; if (!seen.insert(s).second) return; logf("render: %s", s.c_str()); static const char *w = getenv("RT_WHEN"); if (w && !g_seen && s.find(w) != Str::npos) { g_seen = gpu_frame(); logf("RT_WHEN: frame %u", g_seen); } }
static Str fmt(const char *f, ...) { char b[512]; va_list a; va_start(a, f); vsnprintf(b, 512, f, a); va_end(a); return b; }

// The scene is drawn at a multiple of the console's 640x480, chosen to at least fill the monitor. Shadow maps and the small
// blur and reflection targets keep their own size, because the game's effects are tuned to it.
static UINT g_tear; static u32 g_ow, g_oh; static float g_scale; // 2.5 makes 640x480 into 1600x1200. See rescale.
static ID3D11RenderTargetView *g_bb; static bool scalable(u32 w, u32 h) { return w == 640 && (h == 480 || h == 448) || w == 512 && h == 384; }
static float scale_of(u32 w, u32 h) { return scalable(w, h) ? g_scale : 1.f; }
// The window has a frame, or none and covers its monitor. Exclusive full screen starts from the second kind. All on the window's own thread.
static bool g_full;
static void frame_window(HWND h, bool full) {
    static WINDOWPLACEMENT was = {sizeof was}; if (full == g_full) return; g_full = full;
    if (full) { MONITORINFO mi = {sizeof mi}; GetWindowPlacement(h, &was); GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi); RECT &m = mi.rcMonitor; SetWindowLongPtrW(h, GWL_STYLE, WS_POPUP | WS_VISIBLE); SetWindowPos(h, HWND_TOP, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_FRAMECHANGED); }
    else { SetWindowLongPtrW(h, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE); SetWindowPlacement(h, &was); SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED); }
}
enum { WM_FRAME = WM_APP + 1 };
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    static int full = 1; if (m == WM_CLOSE) ExitProcess(0); if (m == WM_FRAME) { frame_window(h, w != 0); return 0; }
    if (m == WM_KEYDOWN && w == VK_F11 && !(l & 1 << 30) || m == WM_SYSKEYDOWN && w == VK_RETURN && !(l & 1 << 30)) { int s = g_set.screen; if (s) full = s; settings_screen(s ? 0 : full); return 0; } // between a window and the last kind of full screen
    if (m == WM_SETCURSOR && g_full && LOWORD(l) == HTCLIENT) { SetCursor(0); return TRUE; }
    if (m == WM_SYSCHAR && w == VK_RETURN) return 0; return DefWindowProcW(h, m, w, l);
}
void quit_game() { logf("quit to desktop"); PostMessageW(g_wnd, WM_CLOSE, 0, 0); Sleep(INFINITE); }
static void resize_buffers() { // to the window's size
    RECT r; if (!GetClientRect(g_wnd, &r) || r.right <= 0 || r.bottom <= 0) return; ctx->OMSetRenderTargets(0, 0, 0); if (g_bb) g_bb->Release(), g_bb = 0; g_ow = r.right; g_oh = r.bottom;
    HRESULT hr = chain->ResizeBuffers(0, g_ow, g_oh, DXGI_FORMAT_UNKNOWN, g_tear); if (FAILED(hr)) logf("render: resizing to %ux%u failed (%08lx)", g_ow, g_oh, hr);
}
static bool g_excl; // whether the screen is ours alone at the moment
static void screen_mode() { // between pictures: make the window what the settings say
    static int now = -1; static ULONGLONG again; BOOL ex = FALSE; chain->GetFullscreenState(&ex, 0); if (g_excl && !ex) logf("render: exclusive lost for now"); g_excl = ex;
    if (g_set.screen != now) {
        int want = g_set.screen; if (ex && want != 2) { chain->SetFullscreenState(FALSE, 0); g_excl = false; }
        SendMessageW(g_wnd, WM_FRAME, want != 0, 0); resize_buffers(); now = want; again = 0; logf("render: %s, %ux%u", want == 0 ? "window" : want == 1 ? "borderless" : "exclusive", g_ow, g_oh);
    }
    if (now != 2 || g_excl || GetForegroundWindow() != g_wnd || IsIconic(g_wnd) || GetTickCount64() < again) return; // also comes back after Alt+Tab
    again = GetTickCount64() + 1000; MONITORINFOEXW mi; mi.cbSize = sizeof mi; GetMonitorInfoW(MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST), &mi); DEVMODEW dm = {}; dm.dmSize = sizeof dm; EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm);
    DXGI_MODE_DESC w = {dm.dmPelsWidth, dm.dmPelsHeight, {dm.dmDisplayFrequency, 1}, DXGI_FORMAT_B8G8R8A8_UNORM}, d = w; IDXGIOutput *o; if (SUCCEEDED(chain->GetContainingOutput(&o))) { if (FAILED(o->FindClosestMatchingMode(&w, &d, dev))) d = w; o->Release(); } // the desktop's own size and rate, so the screen does not change mode
    chain->ResizeTarget(&d); HRESULT hr = chain->SetFullscreenState(TRUE, 0); chain->GetFullscreenState(&ex, 0); g_excl = ex; resize_buffers();
    static HRESULT said = 0; if (ex || hr != said) logf("render: exclusive %s (%08lx), %ux%u at %.2f Hz", ex ? "on" : "refused", hr, g_ow, g_oh, d.RefreshRate.Denominator ? (double)d.RefreshRate.Numerator / d.RefreshRate.Denominator : 0.); said = hr;
}
void render_init() { // on the message-loop thread
    WNDCLASSW wc = {}; wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleW(0); wc.lpszClassName = L"recomp"; wc.hCursor = LoadCursor(0, IDC_ARROW); RegisterClassW(&wc);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); // otherwise Windows blurs the picture on scaled desktops
    MONITORINFO mi = {sizeof mi}; GetMonitorInfoW(MonitorFromPoint({60, 40}, MONITOR_DEFAULTTOPRIMARY), &mi); u32 mh = mi.rcMonitor.bottom - mi.rcMonitor.top; g_oh = (mi.rcWork.bottom - mi.rcWork.top) * 85 / 100; g_oh = std::min(g_oh, 1200u); if (getenv("RT_HEIGHT")) g_oh = atoi(getenv("RT_HEIGHT")); g_ow = g_oh * 4 / 3;
    g_scale = g_set.scale; logf("render: scene %ux%u, window %ux%u, monitor height %u", (u32)(640 * g_scale), (u32)(480 * g_scale), g_ow, g_oh, mh);
    RECT r = {0, 0, (LONG)g_ow, (LONG)g_oh}; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_wnd = CreateWindowW(L"recomp", L"Wreckless (native x64)", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 60, 40, r.right - r.left, r.bottom - r.top, 0, 0, wc.hInstance, 0);
    if (g_set.screen) { frame_window(g_wnd, true); RECT q; GetClientRect(g_wnd, &q); g_ow = q.right; g_oh = q.bottom; }
    DXGI_SWAP_CHAIN_DESC d = {}; d.BufferDesc.Width = g_ow; d.BufferDesc.Height = g_oh; d.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.BufferCount = 3; d.OutputWindow = g_wnd; d.Windowed = TRUE; d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGIFactory5 *f5; BOOL tear = FALSE; if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory5), (void **)&f5))) { if (FAILED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tear, sizeof tear))) tear = FALSE; f5->Release(); } if (tear) d.Flags = g_tear = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING; // lets vsync off show pictures at once
    HRESULT hr = D3D11CreateDeviceAndSwapChain(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, 0, 0, D3D11_SDK_VERSION, &d, &chain, &dev, 0, &ctx); if (FAILED(hr)) die(0, "Direct3D 11 is not available (%08lx)", hr);
    IDXGIFactory *fac; if (SUCCEEDED(chain->GetParent(__uuidof(IDXGIFactory), (void **)&fac))) { fac->MakeWindowAssociation(g_wnd, DXGI_MWA_NO_ALT_ENTER); fac->Release(); }
    D3D11_BUFFER_DESC b = {(192 + 32) * 16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE}; dev->CreateBuffer(&b, 0, &cb);
}

// ---- vertex programs
static u32 bits(const u32 *d, int w, int o, int n) { return d[w] >> o & ((1u << n) - 1); }
static Str vs_source(const u32 (*prog)[4], u32 start) {
    Str s = "cbuffer C:register(b0){float4 c[192];float4 k[32];}\nstruct O{float4 p:SV_Position;float4 d0:COLOR0;float4 d1:COLOR1;float4 f:FOG;float4 t0:TEXCOORD0;float4 t1:TEXCOORD1;float4 t2:TEXCOORD2;float4 t3:TEXCOORD3;};\n"
            "O main(float4 v[16]:ATTR){float4 r[13];float4 o[13];[unroll]for(int i=0;i<13;i++){r[i]=0;o[i]=float4(0,0,0,1);}o[3]=1;int a0=0;float4 A,B,C,m,l;\n";
    for (u32 pc = start; pc < 136; pc++) {
        const u32 *d = prog[pc]; u32 mac = bits(d, 1, 21, 4), ilu = bits(d, 1, 25, 3), cn = bits(d, 1, 13, 8), v = bits(d, 1, 9, 4); bool rel = d[3] & 2;
        auto src = [&](u32 mux, u32 r, u32 sw, u32 neg) { Str x = mux == 1 ? r == 12 ? "o[0]" : fmt("r[%u]", r) : mux == 2 ? fmt("v[%u]", v) : rel ? fmt("c[clamp(a0+%u,0,191)]", cn) : fmt("c[%u]", cn); const char *q = "xyzw"; return fmt("%s%s.%c%c%c%c", neg ? "-" : "", x.c_str(), q[sw >> 6 & 3], q[sw >> 4 & 3], q[sw >> 2 & 3], q[sw & 3]); };
        s += "A=" + src(bits(d, 2, 26, 2), bits(d, 2, 28, 4), bits(d, 1, 0, 8), bits(d, 1, 8, 1)) + ";B=" + src(bits(d, 2, 11, 2), bits(d, 2, 13, 4), bits(d, 2, 17, 8), bits(d, 2, 25, 1)) + ";C=" + src(bits(d, 3, 28, 2), bits(d, 2, 0, 2) << 2 | bits(d, 3, 30, 2), bits(d, 2, 2, 8), bits(d, 2, 10, 1)) + ";";
        static const char *M[] = {"0", "A", "A*B", "A+C", "A*B+C", "dot(A.xyz,B.xyz)", "dot(float4(A.xyz,1),B)", "dot(A,B)", "float4(1,A.y*B.y,A.z,B.w)", "min(A,B)", "max(A,B)", "(float4)(A<B)", "(float4)(A>=B)", "A", "0", "0"};
        static const char *I[] = {"0", "C", "(C.x==0?1e30:1/C.x)", "(C.x==0?1e19:sign(C.x)*clamp(abs(1/C.x),5.42101e-20,1.884467e19))", "(C.x==0?1e30:rsqrt(abs(C.x)))", "float4(exp2(floor(C.x)),frac(C.x),exp2(C.x),1)",
                                  "(C.x==0?float4(-1e30,1,-1e30,1):float4(floor(log2(abs(C.x))),abs(C.x)/exp2(floor(log2(abs(C.x)))),log2(abs(C.x)),1))", "float4(1,max(C.x,0),C.x>0?pow(max(C.y,0),clamp(C.w,-127.9,127.9)):0,1)"};
        if (mac) s += fmt("m=%s;", M[mac]); if (ilu) s += fmt("l=%s;", I[ilu]);
        auto wr = [&](const Str &dst, u32 mask, const char *val) { if (!mask) return Str(); Str q; for (int i = 0; i < 4; i++) if (mask >> (3 - i) & 1) q += "xyzw"[i]; return dst + "." + q + "=" + val + "." + q + ";"; };
        u32 out = bits(d, 3, 20, 4); auto reg = [&](u32 r) { return r == 12 ? Str("o[0]") : fmt("r[%u]", r > 12 ? 0 : r); };
        if (mac == 13) s += "a0=(int)floor(m.x);"; else if (mac) s += wr(reg(out), bits(d, 3, 24, 4), "m");
        if (ilu) s += wr(reg(mac ? 1 : out), bits(d, 3, 16, 4), "l");
        if (bits(d, 3, 11, 1) && bits(d, 3, 3, 8) < 13) s += wr(fmt("o[%u]", bits(d, 3, 3, 8)), bits(d, 3, 12, 4), d[3] & 4 ? "l" : "m");
        s += "\n"; if (d[3] & 1) break;
    }
    Str tail = "O q;float w=o[0].w;if(w==0)w=1;q.p=float4((o[0].x*k[0].x-1)*w,(1-o[0].y*k[0].y)*w,o[0].z*k[0].z*w,w);q.d0=saturate(o[3]);q.d1=saturate(o[4]);q.f=float4(o[5].x,PSIZE,0,0);q.t0=o[9];q.t1=o[10];q.t2=o[11];q.t3=o[12];return q;}\n"; tail.replace(tail.find("PSIZE"), 5, s.find("o[6].") != Str::npos ? "o[6].x" : "k[2].w"); return s + tail;
}
// Vertex state programs run without drawing: they compute matrices and store them in constant memory.
void render_state_program(const u32 (*prog)[4], u32 start, float (*c)[4], const float *v0) {
    static float reg[13][4]; int a0 = 0;
    for (u32 pc = start; pc < 136; pc++) {
        const u32 *d = prog[pc]; u32 mac = bits(d, 1, 21, 4), ilu = bits(d, 1, 25, 3), cn = bits(d, 1, 13, 8), v = bits(d, 1, 9, 4); int ci = (int)cn + (d[3] & 2 ? a0 : 0); static const float zero[4] = {}; float A[4], B[4], C[4], m[4] = {}, l[4] = {};
        auto src = [&](float *o, u32 mux, u32 r, u32 sw, u32 neg) { const float *x = mux == 1 ? reg[std::min(r, 12u)] : mux == 2 ? (v ? zero : v0) : ci >= 0 && ci < 192 ? c[ci] : zero; for (int i = 0; i < 4; i++) { o[i] = x[sw >> (6 - 2 * i) & 3]; if (neg) o[i] = -o[i]; } };
        src(A, bits(d, 2, 26, 2), bits(d, 2, 28, 4), bits(d, 1, 0, 8), bits(d, 1, 8, 1)); src(B, bits(d, 2, 11, 2), bits(d, 2, 13, 4), bits(d, 2, 17, 8), bits(d, 2, 25, 1)); src(C, bits(d, 3, 28, 2), bits(d, 2, 0, 2) << 2 | bits(d, 3, 30, 2), bits(d, 2, 2, 8), bits(d, 2, 10, 1));
        float dot3 = A[0] * B[0] + A[1] * B[1] + A[2] * B[2];
        for (int i = 0; i < 4; i++) switch (mac) { case 1: case 13: m[i] = A[i]; break; case 2: m[i] = A[i] * B[i]; break; case 3: m[i] = A[i] + C[i]; break; case 4: m[i] = A[i] * B[i] + C[i]; break; case 5: m[i] = dot3; break; case 6: m[i] = dot3 + B[3]; break; case 7: m[i] = dot3 + A[3] * B[3]; break;
            case 8: m[i] = i == 0 ? 1 : i == 1 ? A[1] * B[1] : i == 2 ? A[2] : B[3]; break; case 9: m[i] = std::min(A[i], B[i]); break; case 10: m[i] = std::max(A[i], B[i]); break; case 11: m[i] = A[i] < B[i]; break; case 12: m[i] = A[i] >= B[i]; break; }
        float x = C[0], ax = fabsf(x), t;
        switch (ilu) { case 1: memcpy(l, C, 16); break; case 2: t = x ? 1 / x : INFINITY; l[0] = l[1] = l[2] = l[3] = t; break; case 3: t = x ? copysignf(std::min(std::max(fabsf(1 / x), 5.42101e-20f), 1.884467e19f), x) : 1.884467e19f; l[0] = l[1] = l[2] = l[3] = t; break; case 4: t = x ? 1 / sqrtf(ax) : INFINITY; l[0] = l[1] = l[2] = l[3] = t; break;
        case 5: l[0] = exp2f(floorf(x)); l[1] = x - floorf(x); l[2] = exp2f(x); l[3] = 1; break; case 6: if (x) { l[0] = floorf(log2f(ax)); l[1] = ax / exp2f(l[0]); l[2] = log2f(ax); } else { l[0] = l[2] = -INFINITY; l[1] = 1; } l[3] = 1; break; case 7: l[0] = l[3] = 1; l[1] = std::max(x, 0.f); l[2] = x > 0 ? powf(std::max(C[1], 0.f), std::min(std::max(C[3], -127.9f), 127.9f)) : 0; break; }
        auto wr = [](float *o, u32 mask, const float *val) { for (int i = 0; i < 4; i++) if (mask >> (3 - i) & 1) o[i] = val[i]; };
        u32 out = bits(d, 3, 20, 4); if (mac == 13) a0 = (int)floorf(m[0]); else if (mac) wr(reg[std::min(out, 12u)], bits(d, 3, 24, 4), m); if (ilu) wr(reg[mac ? 1 : std::min(out, 12u)], bits(d, 3, 16, 4), l);
        u32 oa = bits(d, 3, 3, 8), om = bits(d, 3, 12, 4); if (om) { const float *val = d[3] & 4 ? l : m; if (bits(d, 3, 11, 1)) { if (oa == 0) wr(reg[12], om, val); } else if (oa < 192) wr(c[oa], om, val); }
        if (d[3] & 1) break;
    }
}
// ---- register combiners
static Str comb_in(u32 b, bool alpha) {
    static const char *R[] = {"zero", "c0", "c1", "fog", "v0", "v1", "zero", "zero", "t0", "t1", "t2", "t3", "r0", "r1", "sum", "ef"}; Str x = R[b & 15];
    x += alpha ? (b & 16 ? ".a" : ".b") : (b & 16 ? ".aaa" : ".rgb"); const char *X = x.c_str();
    switch (b >> 5) { case 0: return fmt("max(%s,0)", X); case 1: return fmt("(1-saturate(%s))", X); case 2: return fmt("(2*max(%s,0)-1)", X); case 3: return fmt("(1-2*max(%s,0))", X); case 4: return fmt("(max(%s,0)-.5)", X); case 5: return fmt("(.5-max(%s,0))", X); case 6: return x; } return fmt("(-%s)", X);
}
static int tex_kind(const u32 *st, int i);
// ---- visible-pixel counters. The game asks how many pixels of an object were drawn and waits for the answer in memory.
typedef std::shared_ptr<ID3D11Query> Query; struct Report { u32 addr; float k; std::vector<Query> q; };
static std::vector<ID3D11Query *> q_free; static std::vector<Query> q_sum; static Query q_on; static std::deque<Report> q_wait;
void render_count(bool on) {
    if (q_on) { ctx->End(q_on.get()); q_sum.push_back(q_on); q_on = nullptr; } if (!on) return;
    ID3D11Query *q = 0; if (!q_free.empty()) q = q_free.back(), q_free.pop_back(); else { D3D11_QUERY_DESC d = {D3D11_QUERY_OCCLUSION, 0}; dev->CreateQuery(&d, &q); } if (!q) return;
    q_on = Query(q, [](ID3D11Query *x) { q_free.push_back(x); }); ctx->Begin(q);
}
void render_count_clear() { bool on = (bool)q_on; render_count(false); q_sum.clear(); if (on) render_count(true); }
void render_report(u32 addr) { bool on = (bool)q_on; render_count(false); q_wait.push_back({addr, cur ? scale_of(cur->w, cur->h) : 1.f, q_sum}); if (on) render_count(true); }
void render_reports() { // deliver finished counts, in order: 8 bytes of time, the count, then 0 for "done"
    while (!q_wait.empty()) {
        Report &r = q_wait.front(); u64 n = 0, v; for (auto &q : r.q) { HRESULT h = ctx->GetData(q.get(), &v, 8, 0); if (h == S_FALSE) return; if (h == S_OK) n += v; }
        *(u64 *)P(r.addr) = rt_tsc(); M32(r.addr + 8) = (u32)ceil(n / (r.k * r.k)); _ReadWriteBarrier(); M32(r.addr + 12) = 0; q_wait.pop_front();
    }
}
// The game's last pass averages three samples of the 512x384 scene, a fraction of a pixel apart, to soften its enlargement.
// With the scene drawn larger, that spread shrinks with the pixels. Wide spreads are deliberate blur effects and stay.
static float soft_taps(const u32 *st) {
    u32 a = S(0x1B00) & 0x03FFFFFF; if ((S(0x1E70) & 0x7FFF) != 0x421 || (S(0x1B40) & 0x03FFFFFF) != a || (S(0x1B80) & 0x03FFFFFF) != a) return 1; for (int i = 0; i < 3; i++) if (!(S(0x1B0C + i * 64) >> 30)) return 1;
    auto t = targets.find(a); return t == targets.end() || &t->second == cur ? 1.f : scale_of(t->second.w, t->second.h);
}
// The last pass, from the 512x384 scene to the 640x480 screen, also adds the glow. The options leave out its softening and the glow.
enum { NO_SOFT = 1, NO_GLOW = 2 };
static int last_pass(const u32 *st) {
    u32 a = S(0x1B00) & 0x03FFFFFF; if ((S(0x1E70) & 0x7FFF) != 0x421 || (S(0x1B40) & 0x03FFFFFF) != a || (S(0x1B80) & 0x03FFFFFF) != a || !cur || cur->w != 640 || cur->h != 480) return 0;
    auto t = targets.find(a); return t != targets.end() && t->second.w == 512 && t->second.h == 384 ? (g_set.soft ? 0 : NO_SOFT) | (g_set.glow ? 0 : NO_GLOW) : 0;
}
// The scene is mixed with a blurred copy of itself, by distance: a lookup from the scene's own depth buffer.
static bool depth_blur(const u32 *st, u32 prim) { return prim == 6 && S(0x1E70) == 0x85E1 && cur && cur->w == 512 && cur->h == 384 && zaddr && (S(0x1B00) & 0x03FFFFFF) == zaddr; }
static Str ps_source(const u32 *st) {
    Str s = "cbuffer C:register(b0){float4 c[192];float4 k[32];}\nstruct O{float4 p:SV_Position;float4 d0:COLOR0;float4 d1:COLOR1;float4 f:FOG;float4 t0:TEXCOORD0;float4 t1:TEXCOORD1;float4 t2:TEXCOORD2;float4 t3:TEXCOORD3;};SamplerState sm[4]:register(s0);\n";
    for (int i = 0; i < 4; i++) s += fmt("Texture%s x%d:register(t%d);\n", S(0x1B04 + i * 64) & 4 ? "Cube" : "2D", i, i);
    s += "float4 main(O i):SV_Target{float4 zero=0,v0=i.d0,v1=i.d1,r0=0,r1=0,c0,c1,sum=0,ef=0,t0=0,t1=0,t2=0,t3=0,fog=float4(k[2].rgb,1);{float d=i.f.x,p=k[3].x,q=k[3].y;fog.a=saturate(k[3].z==1?p+d*q-1:k[3].z==2?p+exp2(d*q*16)-1.5:k[3].z==3?p+exp2(-d*d*q*q*32)-1.5:1);}\n";
    int last = last_pass(st); if (last & NO_SOFT) s += "{float2 m=(i.t0.xy/i.t0.w+i.t1.xy/i.t1.w+i.t2.xy/i.t2.w)/3;i.t0=i.t1=i.t2=float4(m,0,1);}";
    else if (float q = soft_taps(st); q > 1) s += fmt("{float2 a=i.t0.xy/i.t0.w,b=i.t1.xy/i.t1.w,e=i.t2.xy/i.t2.w,m=(a+b+e)/3;float n=max(length(a-m),max(length(b-m),length(e-m))),h=lerp(1./%g,1,saturate((n-1)/3));i.t0=float4(m+(a-m)*h,0,1);i.t1=float4(m+(b-m)*h,0,1);i.t2=float4(m+(e-m)*h,0,1);}", q);
    for (int i = 0; i < 4; i++) { u32 mode = S(0x1E70) >> (5 * i) & 31; bool cube = S(0x1B04 + i * 64) & 4; if (!mode || !(S(0x1B0C + i * 64) >> 30)) { if (mode) s += fmt("t%d=float4(0,0,0,1);", i); continue; }
        if (i == 3 && last & NO_GLOW) { s += "t3=0;"; continue; }
        int kd = tex_kind(st, i); if (kd == 3) { s += fmt("t%d=1;", i); continue; }
        if (kd == 1 && getenv("RT_LIT")) { s += fmt("t%d=1;", i); continue; }
        if (kd == 1) { u32 c = S(0x1B04 + i * 64) >> 8 & 255; bool z16 = c == 0x2C || c == 0x2D || c == 0x30 || c == 0x31; static const char *F[] = {"0", "g<z", "g==z", "g<=z", "g>z", "g!=z", "g>=z", "1"};
            s += fmt("{float2 u=i.t%d.xy/i.t%d.w,f=frac(u-.5);float z=i.t%d.z/i.t%d.w/%s;float4 g=x%d.GatherRed(sm[%d],(floor(u-.5)+1)*k[%d].xy);float4 h=(float4)(%s);t%d=lerp(lerp(h.w,h.z,f.x),lerp(h.x,h.y,f.x),f.y);", i, i, i, i, z16 ? "65535." : "16777215.", i, i, 4 + i, F[S(0x1E6C) & 7], i); if ((S(0x1B08 + i * 64) & 15) == 4) s += fmt("if(any(u<0)||any(u*k[%d].xy>1))t%d=1;", 4 + i, i); s += "}"; continue; }
        if (kd == 2) { s += fmt("{uint z=(uint)(x%d.Load(int3(i.t%d.xy/i.t%d.w*k[%d].z,0)).r*16777215.+.5);t%d=float4(z>>8&255,z&255,0,z>>16)/255;}", i, i, i, 4 + i, i); continue; }
        if (mode == 15 || mode == 16) { u32 from = i == 1 ? 0 : i == 2 ? S(0x1E78) >> 16 & 1 : S(0x1E78) >> 20 & 3; s += fmt("t%d=x%d.Sample(sm[%d],t%u.%s);", i, i, i, from, mode == 15 ? "ar" : "gb"); continue; }
        if (mode == 6 && i && !cube) { // bent by the green and blue of an earlier texture, whose bytes are read as signed. The matrix is stored 00, 01, 11, 10, in units of the coordinates
            u32 from = i == 1 ? 0 : i == 2 ? S(0x1E78) >> 16 & 1 : S(0x1E78) >> 20 & 3; if (S(0x1B14 + from * 64) >> 28) once("signed bump textures are approximated");
            s += fmt("{float2 e=t%u.bg*255;e=(e>=127.5?e-256:e)/127;t%d=x%d.Sample(sm[%d],(i.t%d.xy/i.t%d.w+float2(dot(e,k[%d].xw),dot(e,k[%d].yz)))*k[%d].xy);}", from, i, i, i, i, i, 26 + i, 26 + i, 4 + i);
        } else if (mode == 4) s += fmt("t%d=saturate(i.t%d);", i, i); else { if (mode != 1 && mode != 3) once(fmt("texture mode %u is approximated", mode)); s += cube ? fmt("t%d=x%d.Sample(sm[%d],i.t%d.xyz);", i, i, i, i) : fmt("t%d=x%d.Sample(sm[%d],i.t%d.xy/i.t%d.w*k[%d].xy);", i, i, i, i, i, 4 + i);
            if (S(0x1B0C + i * 64) & 4) s += fmt("if(t%d.a<=0)discard;", i); }
        s += fmt("t%d.a=max(t%d.a,k[%d].w);", i, i, 4 + i); } // alpha kill. A drawn picture read in a format without alpha is opaque
    s += "r0.a=t0.a;\n"; static const char *D[] = {"", "", "", "", "v0", "v1", "", "", "t0", "t1", "t2", "t3", "r0", "r1", "", ""}; u32 n = S(0x1E60) & 15, ctl = S(0x1E60);
    for (u32 j = 0; j < n && j < 8; j++) {
        s += fmt("c0=k[%u];c1=k[%u];{", 8 + (ctl >> 12 & 1 ? j : 0), 16 + (ctl >> 16 & 1 ? j : 0)); Str post;
        for (int al = 0; al < 2; al++) {
            u32 in = al ? S(0x260 + j * 4) : S(0xAC0 + j * 4), o = al ? S(0xAA0 + j * 4) : S(0x1E40 + j * 4); const char *T = al ? "float" : "float3", *q = al ? "a" : "rgb", *N = al ? "a" : "c", *op;
            switch (o >> 15 & 7) { case 1: op = "(%s-.5)"; break; case 2: op = "(%s*2)"; break; case 3: op = "((%s-.5)*2)"; break; case 4: op = "(%s*4)"; break; case 6: op = "(%s*.5)"; break; default: op = "(%s)"; }
            s += fmt("%s A%s=%s,B%s=%s,", T, N, comb_in(in >> 24, al).c_str(), N, comb_in(in >> 16 & 255, al).c_str()) + fmt("C%s=%s,D%s=%s;", N, comb_in(in >> 8 & 255, al).c_str(), N, comb_in(in & 255, al).c_str());
            Str ab = fmt(!al && o & 0x2000 ? "dot(A%s,B%s).xxx" : "A%s*B%s", N, N), cd = fmt(!al && o & 0x1000 ? "dot(C%s,D%s).xxx" : "C%s*D%s", N, N); s += fmt("%s P%s=%s,Q%s=%s;", T, N, ab.c_str(), N, cd.c_str());
            Str su = o & 0x4000 ? fmt("(r0.a>=.5?Q%s:P%s)", N, N) : fmt("(P%s+Q%s)", N, N);
            auto put = [&](u32 r, const Str &v) { if (*D[r & 15]) post += fmt("%s.%s=clamp(", D[r & 15], q) + fmt(op, v.c_str()) + ",-1,1);"; };
            put(o >> 4, fmt("P%s", N)); put(o, fmt("Q%s", N));
            auto blue = [&](u32 r, const char *v) { if (*D[r & 15]) post += fmt("%s.a=clamp(", D[r & 15]) + fmt(op, v) + ",-1,1);"; }; if (!al) { if (o & 0x80000) blue(o >> 4, "Pc.b"); if (o & 0x40000) blue(o, "Qc.b"); } // blue to alpha
            s += fmt("%s U%s=%s;", T, N, su.c_str()); put(o >> 8, fmt("U%s", N));
        }
        s += post + "}\n";
    }
    u32 a = S(0x288), e = S(0x28C); s += "c0=k[24];c1=k[25];sum=float4(saturate(r0.rgb+v1.rgb),0);";
    s += "ef.rgb=" + comb_in(e >> 24, false) + "*" + comb_in(e >> 16 & 255, false) + ";float3 A=" + comb_in(a >> 24, false) + ";float4 z;z.rgb=(A*" + comb_in(a >> 16 & 255, false) + "+(1-A)*" + comb_in(a >> 8 & 255, false) + "+" + comb_in(a & 255, false) + ");z.a=" + comb_in(e >> 8 & 255, true) + ";z=saturate(z);";
    if (S(0x300)) { static const char *F[] = {"false", "z.a<R", "z.a==R", "z.a<=R", "z.a>R", "z.a!=R", "z.a>=R", "true"}; s += fmt("z.a=round(z.a*255)/255;float R=k[1].x;if(!(%s))discard;", F[S(0x33C) & 7]); }
    return s + "return z;}\n";
}
static ID3DBlob *compile_now(const Str &s, const char *prof) { ID3DBlob *b = 0, *e = 0; if (FAILED(D3DCompile(s.data(), s.size(), 0, 0, 0, "main", prof, D3DCOMPILE_SKIP_VALIDATION, 0, &b, &e))) { once(fmt("%s shader failed: %.300s", prof, e ? (char *)e->GetBufferPointer() : "")); if (FILE *f = fopen("bad_shader.txt", "w")) { fputs(s.c_str(), f); fclose(f); } } return b; }
// Compiling takes long enough to be seen as a pause, so results are kept in shaders.bin beside the log, and found again by hash.
static double now_ms() { LARGE_INTEGER f, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t); return t.QuadPart * 1000.0 / f.QuadPart; }
static double g_cms; static u32 g_cn, g_chit;
static ID3DBlob *compile(const Str &s, const char *prof) {
    static std::map<std::pair<u64, u64>, std::vector<u8>> cache; static FILE *out; static const u32 MAGIC = 0x31435357; struct Rec { u32 magic, size; u64 a, b; } r;
    if (!out) {
        long good = 0; if (FILE *f = fopen("shaders.bin", "rb")) { while (fread(&r, sizeof r, 1, f) == 1 && r.magic == MAGIC && r.size < 1 << 20) { std::vector<u8> d(r.size); if (fread(d.data(), 1, r.size, f) != r.size) break; cache[{r.a, r.b}] = std::move(d); good = ftell(f); } fclose(f); }
        out = fopen("shaders.bin", good ? "r+b" : "wb"); if (out) fseek(out, good, SEEK_SET); logf("render: %u shaders in the cache", (u32)cache.size()); // a cut-off last record is overwritten
    }
    double t0 = now_ms(); u64 a = 14695981039346656037ull, b = 0x9E3779B97F4A7C15ull; for (const char *q = prof; *q; q++) a = (a ^ (u8)*q) * 1099511628211ull; for (char ch : s) { a = (a ^ (u8)ch) * 1099511628211ull; b = (b + (u8)ch) * 0xD6E8FEB86659FD93ull; b ^= b >> 32; }
    ID3DBlob *o = 0; auto c = cache.find({a, b});
    if (c != cache.end() && SUCCEEDED(D3DCreateBlob(c->second.size(), &o))) { memcpy(o->GetBufferPointer(), c->second.data(), c->second.size()); g_chit++; }
    else if ((o = compile_now(s, prof))) { g_cn++; r = {MAGIC, (u32)o->GetBufferSize(), a, b}; const u8 *d = (const u8 *)o->GetBufferPointer(); cache[{a, b}] = std::vector<u8>(d, d + r.size); if (out) { fwrite(&r, sizeof r, 1, out); fwrite(d, 1, r.size, out); fflush(out); } }
    g_cms += now_ms() - t0; return o;
}

// ---- textures: everything uncompressed becomes BGRA8
static u32 g_upl; u32 gpu_frame(); struct Tex { u64 hash; ID3D11ShaderResourceView *srv; u32 frame; }; static std::map<u64, Tex> texs;
static u32 morton(u32 x, u32 y, u32 w, u32 h) { u32 r = 0, b = 0; for (u32 m = 1; m < w || m < h; m <<= 1) { if (m < w) r |= (x & m ? 1u : 0) << b++; if (m < h) r |= (y & m ? 1u : 0) << b++; } return r; }
static u32 texel(u32 f, const u8 *p, const u8 *pal) {
    u32 v = p[0]; auto e5 = [](u32 x) { x &= 31; return x << 3 | x >> 2; }; auto e6 = [](u32 x) { x &= 63; return x << 2 | x >> 4; }; u32 w = p[0] | p[1] << 8;
    switch (f) { case 0x00: case 0x13: return 0xFF000000 | v * 0x10101; case 0x01: case 0x1B: return v * 0x1010101; case 0x19: case 0x1F: if (f == 0x19) return v << 24 | 0xFFFFFF; return v << 24 | 0xFFFFFF;
    case 0x0B: return *(u32 *)(pal + v * 4); case 0x1A: case 0x20: return p[1] << 24 | v * 0x10101; case 0x05: case 0x11: return 0xFF000000 | e5(w >> 11) << 16 | e6(w >> 5) << 8 | e5(w);
    case 0x02: case 0x10: return (w >> 15 ? 0xFF000000 : 0) | e5(w >> 10) << 16 | e5(w >> 5) << 8 | e5(w); case 0x03: case 0x1C: return 0xFF000000 | e5(w >> 10) << 16 | e5(w >> 5) << 8 | e5(w);
    case 0x04: case 0x1D: return (w >> 12) * 17 << 24 | (w >> 8 & 15) * 17 << 16 | (w >> 4 & 15) * 17 << 8 | (w & 15) * 17; case 0x06: case 0x12: return *(u32 *)p; case 0x07: case 0x1E: return *(u32 *)p | 0xFF000000; case 0x27: case 0x28: return 0xFF000000 | w; } return 0xFFFF00FF;
}
static int tex_kind(const u32 *st, int i) {
    if (!(S(0x1B0C + i * 64) >> 30)) return 0; u32 a = S(0x1B00 + i * 64) & 0x03FFFFFF, c = S(0x1B04 + i * 64) >> 8 & 255; bool have = depth_at.count(a) != 0;
    if (c >= 0x2A && c <= 0x31) return have ? 1 : 3; return have && (c == 0x12 || c == 0x1E) && !targets.count(a) ? 2 : 0;
}
static ID3D11ShaderResourceView *texture(const u32 *st, int i, float *scale) {
    u32 b = i * 64, addr = S(0x1B00 + b) & 0x03FFFFFF, f = S(0x1B04 + b), c = f >> 8 & 255, mips = f >> 16 & 15, w = 1u << (f >> 20 & 15), h = 1u << (f >> 24 & 15), faces = f & 4 ? 6 : 1, pitch = S(0x1B10 + b) >> 16;
    bool dxt = c == 0x0C || c == 0x0E || c == 0x0F, lin = c >= 0x10 && c <= 0x13 || c >= 0x1B && c <= 0x20 && c != 0x1A || c == 0x2E || c == 0x30; scale[0] = scale[1] = 1;
    if (lin) { w = S(0x1B1C + b) >> 16; h = S(0x1B1C + b) & 0xFFFF; mips = 1; scale[0] = 1.f / w; scale[1] = 1.f / h; } auto rt = targets.find(addr); if (rt != targets.end() && &rt->second != cur) { if (c == 3 || c == 5 || c == 7 || c == 0x11 || c == 0x1C || c == 0x1E) scale[3] = 1; return rt->second.srv; }
    u32 bpp = c == 0 || c == 1 || c == 0x0B || c == 0x13 || c == 0x19 || c == 0x1B || c == 0x1F ? 1 : c == 6 || c == 7 || c == 0x12 || c == 0x1E ? 4 : 2, blk = c == 0x0C ? 8 : 16; if (!mips) mips = 1; while (mips > 1 && (w >> (mips - 1) | h >> (mips - 1)) == 0) mips--; if (!w || !h || w > 4096 || h > 4096) return 0;
    u32 total = 0; for (u32 m = 0; m < mips; m++) { u32 mw = std::max(1u, w >> m), mh = std::max(1u, h >> m); total += lin ? pitch * mh : dxt ? (mw + 3) / 4 * ((mh + 3) / 4) * blk : mw * mh * bpp; } u32 fs = (total + 127) & ~127u; const u8 *d = VRAM(addr), *pal = VRAM(S(0x1B20 + b) & ~63u); if (addr + fs * faces > 64u << 20) return 0;
    Tex &t = texs[(u64)addr << 32 | (f ^ (lin ? w << 16 ^ h : 0))]; if (t.srv && t.frame == gpu_frame() + 1 && c != 0x0B) return t.srv; t.frame = gpu_frame() + 1; // contents are checked once a frame
    u64 hash = 1469598103934665603ull, step = std::max<u64>(1, total * faces / 8 / 4096); for (u64 k = 0; k + 8 <= total * faces; k += step * 8) hash = (hash ^ *(u64 *)(d + k)) * 1099511628211ull; if (c == 0x0B) for (int k = 0; k < 1024; k += 8) hash = (hash ^ *(u64 *)(pal + k)) * 1099511628211ull;
    if (t.srv && t.hash == hash) return t.srv; if (t.srv) t.srv->Release(); t.hash = hash; g_upl++;  if (!dxt && texel(c, d, pal) == 0xFFFF00FF && bpp == 2) once(fmt("texture format %02x is not decoded", c));
    std::vector<std::vector<u32>> hold; std::vector<D3D11_SUBRESOURCE_DATA> sub; for (u32 q = 0; q < faces; q++) { const u8 *p = d + q * fs; for (u32 m = 0; m < mips; m++) { u32 mw = std::max(1u, w >> m), mh = std::max(1u, h >> m);
        if (dxt) { u32 rp = (mw + 3) / 4 * blk; sub.push_back({p, rp, 0}); p += rp * ((mh + 3) / 4); continue; } std::vector<u32> o(mw * mh); for (u32 y = 0; y < mh; y++) for (u32 x = 0; x < mw; x++) o[y * mw + x] = texel(c, p + (lin ? y * pitch + x * bpp : morton(x, y, mw, mh) * bpp), pal); p += lin ? pitch * mh : mw * mh * bpp; hold.push_back(std::move(o)); sub.push_back({hold.back().data(), mw * 4, 0}); } }
    if (dxt) while (mips > 1 && ((w >> (mips - 1)) == 0 || (h >> (mips - 1)) == 0)) mips--; D3D11_TEXTURE2D_DESC td = {w, h, mips, faces, c == 0x0C ? DXGI_FORMAT_BC1_UNORM : c == 0x0E ? DXGI_FORMAT_BC2_UNORM : dxt ? DXGI_FORMAT_BC3_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, faces == 6 ? (UINT)D3D11_RESOURCE_MISC_TEXTURECUBE : 0u};
    u32 have = (u32)sub.size() / faces; if (have != mips) { std::vector<D3D11_SUBRESOURCE_DATA> s2; for (u32 q = 0; q < faces; q++) for (u32 m = 0; m < mips; m++) s2.push_back(sub[q * have + m]); sub = s2; }
    ID3D11Texture2D *x = 0; t.srv = 0; if (FAILED(dev->CreateTexture2D(&td, sub.data(), &x))) { once(fmt("texture %ux%u format %02x could not be created", w, h, c)); return 0; } dev->CreateShaderResourceView(x, 0, &t.srv); x->Release(); return t.srv;
}
static void shot(ID3D11Texture2D *t, u32 w, u32 h, const char *name);
u32 gpu_frame(); static FILE *g_df; static u32 g_dseq, g_dn; static double g_t[5]; static u32 g_draws, g_verts;
struct Tick { int i; LARGE_INTEGER a; Tick(int i) : i(i) { QueryPerformanceCounter(&a); } ~Tick() { LARGE_INTEGER b; QueryPerformanceCounter(&b); g_t[i] += (double)(b.QuadPart - a.QuadPart); } };
static bool dumping() { static int f = getenv("RT_DUMP") ? atoi(getenv("RT_DUMP")) : -1; static bool when = getenv("RT_WHEN"); bool on = f >= 0 && (!when || g_seen) && (int)gpu_frame() == f + (int)g_seen; if (on && !g_df) g_df = fopen("draws.txt", "w"); if (!on && g_df) { fclose(g_df); g_df = 0; f = -1; } return on; }
static ID3D11RenderTargetView *b_rtv; static ID3D11DepthStencilView *b_dsv; // what is bound now, so unchanged targets are left alone
static void bind_target(const u32 *st) {
    u32 addr = S(0x210) & 0x03FFFFFF, w = S(0x200) >> 16, h = S(0x204) >> 16; if (!w || !h) return; w += S(0x200) & 0xFFFF; h += S(0x204) & 0xFFFF; Target &t = targets[addr];
    if (t.t && (t.w != w || t.h != h)) { t.srv->Release(); t.rtv->Release(); t.t->Release(); t = {}; }
    float sc = scale_of(w, h); if (!t.t) { D3D11_TEXTURE2D_DESC d = {(u32)(w * sc), (u32)(h * sc), 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE}; dev->CreateTexture2D(&d, 0, &t.t); dev->CreateRenderTargetView(t.t, 0, &t.rtv); dev->CreateShaderResourceView(t.t, 0, &t.srv); t.w = w; t.h = h; logf("render: target %08x %ux%u", addr, w, h); }
    if (dumping() && cur && cur != &t) { u32 a = 0; for (auto &q : targets) if (&q.second == cur) a = q.first; shot(cur->t, (u32)(cur->w * scale_of(cur->w, cur->h)), (u32)(cur->h * scale_of(cur->w, cur->h)), fmt("pass_%03u_%08x.bmp", g_dseq++, a).c_str()); fprintf(g_df, "== pass image %u: %08x %ux%u\n", g_dseq - 1, a, cur->w, cur->h); }
    cur = &t; Depth &z = depths[(u64)S(0x214) << 32 | w << 16 | h]; if (!z.t) { z.k = sc; D3D11_TEXTURE2D_DESC d = {(u32)(w * sc), (u32)(h * sc), 1, 1, DXGI_FORMAT_R24G8_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE}; dev->CreateTexture2D(&d, 0, &z.t);
        D3D11_DEPTH_STENCIL_VIEW_DESC dv = {DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_DSV_DIMENSION_TEXTURE2D}; dev->CreateDepthStencilView(z.t, &dv, &z.v); D3D11_SHADER_RESOURCE_VIEW_DESC sd = {DXGI_FORMAT_R24_UNORM_X8_TYPELESS, D3D11_SRV_DIMENSION_TEXTURE2D}; sd.Texture2D.MipLevels = 1; dev->CreateShaderResourceView(z.t, &sd, &z.srv); }
    zaddr = S(0x214) & 0x03FFFFFF; if (zaddr) depth_at[zaddr] = &z; curz = &z;
    if (b_rtv == t.rtv && b_dsv == z.v) return; b_rtv = t.rtv; b_dsv = z.v; ID3D11ShaderResourceView *n[4] = {}; ctx->PSSetShaderResources(0, 4, n); ctx->OMSetRenderTargets(1, &t.rtv, z.v); D3D11_VIEWPORT v = {0, 0, (float)(w * sc), (float)(h * sc), 0, 1}; ctx->RSSetViewports(1, &v);
}
static void color(float *o, u32 v) { o[0] = (v >> 16 & 255) / 255.f; o[1] = (v >> 8 & 255) / 255.f; o[2] = (v & 255) / 255.f; o[3] = (v >> 24) / 255.f; }
void render_clear(const u32 *st) {
    if (!ctx) return; bind_target(st); if (!cur) return; u32 f = S(0x1D94); if (dumping()) fprintf(g_df, "clear %x colour %08x z %08x rect %08x %08x\n", f, S(0x1D90), S(0x1D8C), S(0x1D98), S(0x1D9C)); float c[4]; color(c, S(0x1D90)); if (f & 0xF0) ctx->ClearRenderTargetView(cur->rtv, c);
    if (f & 3) ctx->ClearDepthStencilView(curz->v, (f & 1 ? D3D11_CLEAR_DEPTH : 0) | (f & 2 ? D3D11_CLEAR_STENCIL : 0), (S(0x208) >> 4 & 15) == 1 ? (S(0x1D8C) & 0xFFFF) / 65535.f : (S(0x1D8C) >> 8) / 16777215.f, S(0x1D8C) & 255);
}
static D3D11_BLEND bf(u32 g, bool a) { switch (g) { case 0: return D3D11_BLEND_ZERO; case 1: return D3D11_BLEND_ONE; case 0x300: return a ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR; case 0x301: return a ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR; case 0x302: return D3D11_BLEND_SRC_ALPHA; case 0x303: return D3D11_BLEND_INV_SRC_ALPHA; case 0x304: return D3D11_BLEND_DEST_ALPHA; case 0x305: return D3D11_BLEND_INV_DEST_ALPHA; case 0x306: return a ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR; case 0x307: return a ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR; case 0x308: return D3D11_BLEND_SRC_ALPHA_SAT; case 0x8001: case 0x8003: return D3D11_BLEND_BLEND_FACTOR; case 0x8002: case 0x8004: return D3D11_BLEND_INV_BLEND_FACTOR; } return D3D11_BLEND_ONE; }

static ID3D11GeometryShader *point_gs(bool sprite) {
    static ID3D11GeometryShader *g[2]; if (!g[sprite]) { Str s = "cbuffer C:register(b0){float4 c[192];float4 k[32];}struct O{float4 p:SV_Position;float4 d0:COLOR0;float4 d1:COLOR1;float4 f:FOG;float4 t0:TEXCOORD0;float4 t1:TEXCOORD1;float4 t2:TEXCOORD2;float4 t3:TEXCOORD3;};"
        "[maxvertexcount(4)]void main(point O i[1],inout TriangleStream<O> o){O v=i[0];float2 h=max(v.f.y,1)*.5*k[0].xy*v.p.w,c=v.p.xy;for(int n=0;n<4;n++){float2 u=float2(n&1,n>>1);v.p.xy=c+(u*2-1)*h*float2(1,-1);"; if (sprite) s += "v.t0=v.t1=v.t2=v.t3=float4(u,0,1);"; s += "o.Append(v);}}";
        if (ID3DBlob *b = compile(s, "gs_5_0")) { dev->CreateGeometryShader(b->GetBufferPointer(), b->GetBufferSize(), 0, &g[sprite]); b->Release(); } } return g[sprite];
}
struct VS { ID3D11VertexShader *s; ID3DBlob *code; std::map<u32, ID3D11InputLayout *> l; }; static std::map<Str, VS> vss; static std::map<Str, ID3D11PixelShader *> pss;
void render_draw(const u32 *st, u32 prim, const std::vector<u32> &idx, const std::vector<u32> &inl, const float (*consts)[4], const u32 (*prog)[4], const float (*attr)[4]) {
    if (!ctx) return; Tick k0(0); bind_target(st); if (!cur || !g_set.depth && depth_blur(st, prim)) return; if ((S(0x1E94) & 3) != 2) { once(fmt("fixed-function vertex mode %u skipped", S(0x1E94))); return; }
    struct A { u32 on, type, n, stride, off, size; } at[16]; u32 inls = 0;
    for (int i = 0; i < 16; i++) { u32 f = S(0x1760 + i * 4); A &a = at[i]; a.type = f & 15; a.n = f >> 4 & 15; a.stride = f >> 8; a.on = a.n != 0; a.size = !a.on ? 0 : a.type == 2 ? a.n * 4 : a.type == 1 || a.type == 5 ? (a.n * 2 + 3) & ~3u : 4; a.off = S(0x1720 + i * 4) & 0x03FFFFFF; if (!inl.empty()) { a.off = inls; } inls += a.size; }
    u32 n = inl.empty() ? (u32)idx.size() : inls ? (u32)inl.size() * 4 / inls : 0; if (!n) return; static std::vector<float> v; static std::vector<u32> uniq, ix; static u32 stamp[65536], slot[65536], gen; gen++; uniq.clear(); ix.resize(n);
    for (u32 k = 0; k < n; k++) { u32 e = inl.empty() ? idx[k] : k; if (e < 65536) { if (stamp[e] != gen) { stamp[e] = gen; slot[e] = (u32)uniq.size(); uniq.push_back(k); } ix[k] = slot[e]; } else { ix[k] = (u32)uniq.size(); uniq.push_back(k); } }
    u32 mask = 0, vs = 0, pos[16] = {}; for (int i = 0; i < 16; i++) if (at[i].on) mask |= 1u << i, pos[i] = vs, vs += 4; if (!vs) return; if (v.size() < uniq.size() * vs) v.resize(uniq.size() * vs); auto vat = [&](u32 q, int i) -> const float * { return at[i].on ? &v[q * vs + pos[i]] : attr[i]; };
    for (u32 q = 0; q < uniq.size(); q++) for (int i = 0; i < 16; i++) { u32 k = uniq[q]; const A &a = at[i]; if (!a.on) continue; float *o = &v[q * vs + pos[i]]; o[0] = o[1] = o[2] = 0; o[3] = 1;
        const u8 *p = inl.empty() ? VRAM(a.off + idx[k] * a.stride + S(0x171C)) : (const u8 *)inl.data() + k * inls + a.off; u32 c = std::min(a.n, 4u);
        switch (a.type) { case 0: color(o, *(u32 *)p); break; case 4: for (u32 j = 0; j < c; j++) o[j] = p[j] / 255.f; break; case 1: for (u32 j = 0; j < c; j++) o[j] = std::max(-1.f, ((i16 *)p)[j] / 32767.f); break; case 5: for (u32 j = 0; j < c; j++) o[j] = ((i16 *)p)[j]; break;
        case 6: { i32 x = *(i32 *)p; o[0] = (x << 21 >> 21) / 1023.f; o[1] = (x << 10 >> 21) / 1023.f; o[2] = (x >> 22) / 511.f; break; } default: memcpy(o, p, c * 4); } }
    static std::vector<u32> tri; tri.clear(); auto t3 = [&](u32 a, u32 b, u32 c) { if (c < n) { tri.push_back(a); tri.push_back(b); tri.push_back(c); } }; D3D11_PRIMITIVE_TOPOLOGY top = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    switch (prim) { case 5: for (u32 i = 0; i + 2 < n; i += 3) t3(i, i + 1, i + 2); break; case 6: for (u32 i = 0; i + 2 < n; i++) i & 1 ? t3(i + 1, i, i + 2) : t3(i, i + 1, i + 2); break; case 7: case 10: for (u32 i = 1; i + 1 < n; i++) t3(0, i, i + 1); break;
    case 8: for (u32 i = 0; i + 3 < n; i += 4) t3(i, i + 1, i + 2), t3(i, i + 2, i + 3); break; case 9: for (u32 i = 0; i + 3 < n; i += 2) t3(i, i + 1, i + 3), t3(i, i + 3, i + 2); break;
    case 1: top = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST; for (u32 i = 0; i < n; i++) tri.push_back(i); break; default: top = D3D11_PRIMITIVE_TOPOLOGY_LINELIST; for (u32 i = 0; i + 1 < n; i += prim == 2 ? 2 : 1) tri.push_back(i), tri.push_back(i + 1); if (prim == 3) tri.push_back(n - 1), tri.push_back(0); }
    static int dbg = getenv("RT_DRAWS") ? atoi(getenv("RT_DRAWS")) : 0;
    if (dbg > 0) { dbg--; logf("draw prim %u verts %u start %u tex %08x fmt %08x ctl %08x stages %x blend %x atest %x ztest %x cull %x", prim, n, S(0x1EA0), S(0x1B00), S(0x1B04), S(0x1B0C), S(0x1E60), S(0x304), S(0x300), S(0x30C), S(0x308));
        for (u32 q = 0; q < std::min((u32)uniq.size(), 4u); q++) for (int i = 0; i < 16; i++) if (at[i].on) { const float *o = vat(q, i); logf("  v%u a%d type %u n %u stride %u: %g %g %g %g", q, i, at[i].type, at[i].n, at[i].stride, o[0], o[1], o[2], o[3]); }
        for (int i = 0; i < 192; i++) if (consts[i][0] || consts[i][1] || consts[i][2] || consts[i][3]) logf("  c%d: %g %g %g %g", i, consts[i][0], consts[i][1], consts[i][2], consts[i][3]);
        if (FILE *f = fopen("draw_shaders.txt", "w")) { fputs(vs_source(prog, S(0x1EA0)).c_str(), f); fputs(ps_source(st).c_str(), f); fclose(f); } }
    once(fmt("combiner n=%x ci=%08x co=%08x ai=%08x ao=%08x final=%08x/%08x modes=%x", S(0x1E60), S(0xAC0), S(0x1E40), S(0x260), S(0xAA0), S(0x288), S(0x28C), S(0x1E70)));
    if (dumping()) { fprintf(g_df, "%u prim %u n %u rt %08x z %08x/%x vs %u ps %x/%08x/%08x final %08x/%08x modes %x blend %x %x %x at %x/%x/%x z %x/%x/%x cull %x/%x/%x mask %x clip %08x %08x vp %g %g %g %g", g_dn++, prim, n, S(0x210), S(0x214), S(0x208), S(0x1EA0), S(0x1E60), S(0xAC0), S(0x1E40), S(0x288), S(0x28C), S(0x1E70), S(0x304), S(0x344), S(0x348), S(0x300), S(0x33C), S(0x340), S(0x30C), S(0x354), S(0x35C), S(0x308), S(0x39C), S(0x3A0), S(0x358), S(0x200), S(0x204), consts[58][0], consts[58][1], consts[59][0], consts[59][1]);
        for (int i = 0; i < 4; i++) if (S(0x1B0C + i * 64) >> 30) fprintf(g_df, " | t%d %08x %08x %08x %08x c0 %08x", i, S(0x1B00 + i * 64), S(0x1B04 + i * 64), S(0x1B10 + i * 64), S(0x1B1C + i * 64), S(0x1B0C + i * 64));
        fprintf(g_df, "\n"); for (int i = 0; i < 16; i++) if (at[i].on) fprintf(g_df, "    a%d type %u n %u stride %u: %g %g %g %g\n", i, at[i].type, at[i].n, at[i].stride, v[i * 4], v[i * 4 + 1], v[i * 4 + 2], v[i * 4 + 3]); }
    if (dumping()) { static int want = getenv("RT_DRAW") ? atoi(getenv("RT_DRAW")) : -1; if ((int)g_dn - 1 == want) if (FILE *f = fopen("draw.txt", "w")) {
        fputs(vs_source(prog, S(0x1EA0)).c_str(), f); fputs("\n", f); fputs(ps_source(st).c_str(), f);
        for (int i = 0; i < 192; i++) fprintf(f, "c%d %g %g %g %g\n", i, consts[i][0], consts[i][1], consts[i][2], consts[i][3]);
        for (u32 q = 0; q < std::min((u32)uniq.size(), 6u); q++) for (int i = 0; i < 16; i++) { const float *o = vat(q, i); fprintf(f, "v%u.%d%s %g %g %g %g\n", q, i, at[i].on ? "" : " (constant)", o[0], o[1], o[2], o[3]); }
        for (int q = 0; q < 4; q++) { const float *a = vat(q, 0); float o[3][4]; for (int b = 0; b < 3; b++) for (int j = 0; j < 4; j++) { const float *m = consts[(b == 0 ? 22 : b == 1 ? 32 : 19) + j]; float sc = consts[119][0]; o[b][j] = (a[0] * m[0] + a[1] * m[1] + a[2] * m[2]) * sc + m[3]; } fprintf(f, "clip %g %g %g %g | shadow %g %g %g %g | world %g %g %g\n", o[0][0], o[0][1], o[0][2], o[0][3], o[1][0], o[1][1], o[1][2], o[1][3], o[2][0], o[2][1], o[2][2]); }
        for (u32 r = 0x290; r < 0x2D0; r += 4) fprintf(f, "reg %x = %08x\n", r, S(r)); for (u32 r = 0x9C0; r < 0x9D0; r += 4) fprintf(f, "reg %x = %08x\n", r, S(r)); for (u32 r = 0x1B00; r < 0x1C00; r += 4) { float x; memcpy(&x, &S(r), 4); fprintf(f, "reg %x = %08x %g\n", r, S(r), x); } fclose(f); } }
    g_draws++; g_verts += n;
    // Vertices and indices go through ring buffers. Slot 1 is one fixed vertex holding the values of attributes that have no array.
    if (tri.empty()) return; for (u32 &e : tri) e = ix[e]; u32 bytes = (u32)uniq.size() * vs * 4, ibytes = (u32)tri.size() * 4; static ID3D11Buffer *ring[2]; static u32 at_[2], size_[2]; u32 where[2], want[2] = {bytes + 256, ibytes}; const void *from[2] = {v.data(), tri.data()}; D3D11_MAPPED_SUBRESOURCE m;
    for (int i = 0; i < 2; i++) {
        bool fresh = false; if (size_[i] < want[i] * 2) { if (ring[i]) ring[i]->Release(); size_[i] = std::max(16u << 20, want[i] * 4); D3D11_BUFFER_DESC d = {size_[i], D3D11_USAGE_DYNAMIC, (UINT)(i ? D3D11_BIND_INDEX_BUFFER : D3D11_BIND_VERTEX_BUFFER), D3D11_CPU_ACCESS_WRITE}; dev->CreateBuffer(&d, 0, &ring[i]); fresh = true; }
        if (at_[i] + want[i] > size_[i]) fresh = true; if (fresh) at_[i] = 0; where[i] = at_[i]; if (FAILED(ctx->Map(ring[i], 0, fresh ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0, &m))) return;
        u8 *to = (u8 *)m.pData + at_[i]; if (!i) { memcpy(to, attr, 256); to += 256; } memcpy(to, from[i], i ? ibytes : bytes); ctx->Unmap(ring[i], 0); at_[i] += (want[i] + 255) & ~255u; }
    ctx->IASetIndexBuffer(ring[1], DXGI_FORMAT_R32_UINT, where[1]);
    u32 start = S(0x1EA0), end = start; while (end < 135 && !(prog[end][3] & 1)) end++; Str vk((const char *)prog[start], (end - start + 1) * 16); auto vi = vss.find(vk);
    if (vi == vss.end()) { VS q = {}; if ((q.code = compile(vs_source(prog, start), "vs_5_0"))) dev->CreateVertexShader(q.code->GetBufferPointer(), q.code->GetBufferSize(), 0, &q.s); vi = vss.emplace(vk, q).first; } if (!vi->second.s) return;
    ID3D11InputLayout *&lay = vi->second.l[mask]; if (!lay) { D3D11_INPUT_ELEMENT_DESC e[16]; for (UINT i = 0; i < 16; i++) e[i] = {"ATTR", i, DXGI_FORMAT_R32G32B32A32_FLOAT, at[i].on ? 0u : 1u, at[i].on ? pos[i] * 4 : i * 16, D3D11_INPUT_PER_VERTEX_DATA, 0}; dev->CreateInputLayout(e, 16, vi->second.code->GetBufferPointer(), vi->second.code->GetBufferSize(), &lay); }
    Str pk; float taps = soft_taps(st); pk.append((char *)&taps, 4); pk += (char)last_pass(st); auto add = [&](u32 r) { pk.append((char *)&S(r), 4); }; for (int i = 0; i < 8; i++) { add(0x260 + i * 4); add(0xAC0 + i * 4); add(0xAA0 + i * 4); add(0x1E40 + i * 4); } add(0x288); add(0x28C); add(0x1E60); add(0x1E70); add(0x300); add(0x33C); add(0x1E6C); add(0x1E78); for (int i = 0; i < 4; i++) { pk += (char)(S(0x1B04 + i * 64) & 4 | S(0x1B0C + i * 64) >> 30 | (S(0x1B0C + i * 64) & 4) << 1); pk += (char)(S(0x1B08 + i * 64) & 15); pk += (char)(tex_kind(st, i) << 4 | ((S(0x1B04 + i * 64) >> 8 & 255) >= 0x30 || (S(0x1B04 + i * 64) >> 9 & 127) == 0x16)); }
    auto pi = pss.find(pk); if (pi == pss.end()) { ID3D11PixelShader *q = 0; if (ID3DBlob *b = compile(ps_source(st), "ps_5_0")) { dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), 0, &q); b->Release(); } pi = pss.emplace(pk, q).first; } if (!vi->second.s || !pi->second) return;
    float k[32][4] = {}; k[0][0] = 2.f / cur->w; k[0][1] = 2.f / cur->h; k[0][2] = (S(0x208) >> 4 & 15) == 1 ? 1 / 65535.f : 1 / 16777215.f; k[1][0] = (S(0x340) & 255) / 255.f; u32 fc = S(0x2A8); k[2][0] = (fc & 255) / 255.f; k[2][1] = (fc >> 8 & 255) / 255.f; k[2][2] = (fc >> 16 & 255) / 255.f; k[2][3] = S(0x43C) / 8.f; memcpy(&k[3][0], &S(0x9C0), 8); { u32 fm = S(0x29C); k[3][2] = !(S(0x2A4) & 1) ? 0 : fm == 0x2601 || fm == 0x804 ? 1 : fm == 0x800 || fm == 0x802 ? 2.f : 3.f; }
    for (int i = 0; i < 8; i++) { color(k[8 + i], S(0xA60 + i * 4)); color(k[16 + i], S(0xA80 + i * 4)); } for (int i = 1; i < 4; i++) memcpy(k[26 + i], &S(0x1B28 + i * 64), 16); color(k[24], S(0x1E20)); color(k[25], S(0x1E24)); ID3D11ShaderResourceView *sv[4] = {}; ID3D11SamplerState *ss[4] = {}; static std::map<u32, ID3D11SamplerState *> sams;
    for (int i = 0; i < 4; i++) { if (S(0x1B0C + i * 64) >> 30) { Tick k1(1); int kd = tex_kind(st, i); if (kd) { k[4 + i][0] = 1.f / (S(0x1B1C + i * 64) >> 16); k[4 + i][1] = 1.f / (S(0x1B1C + i * 64) & 0xFFFF); if (kd < 3) { u32 a = S(0x1B00 + i * 64) & 0x03FFFFFF; sv[i] = depth_at[a]->srv; k[4 + i][2] = (float)depth_at[a]->k; if (a == zaddr) ctx->OMSetRenderTargets(1, &cur->rtv, 0), b_rtv = 0; } } else sv[i] = texture(st, i, k[4 + i]); } u32 ad = S(0x1B08 + i * 64), fl = S(0x1B14 + i * 64), key = (ad & 0xF0F) | (fl >> 16 & 15) << 16 | (fl >> 24 & 15) << 24; auto &s = sams[key]; if (!s) { auto am = [](u32 a) { return a == 1 ? D3D11_TEXTURE_ADDRESS_WRAP : a == 2 ? D3D11_TEXTURE_ADDRESS_MIRROR : a == 4 ? D3D11_TEXTURE_ADDRESS_BORDER : D3D11_TEXTURE_ADDRESS_CLAMP; }; u32 mn = fl >> 16 & 15; bool ln = mn == 2 || mn == 4 || mn == 6, mg = (fl >> 24 & 15) != 1; D3D11_SAMPLER_DESC d = {}; d.Filter = (D3D11_FILTER)((ln ? 0x10 : 0) | (mg ? 4 : 0) | (mn >= 5 ? 1 : 0)); d.AddressU = am(ad & 15); d.AddressV = am(ad >> 8 & 15); d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; d.MaxLOD = mn <= 2 ? 0 : 1000.f; d.MaxAnisotropy = 1; if (ln && mg && mn >= 3) { d.Filter = D3D11_FILTER_ANISOTROPIC; d.MaxAnisotropy = 8; } dev->CreateSamplerState(&d, &s); } ss[i] = s; }
    ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m); memcpy(m.pData, consts, 192 * 16); memcpy((u8 *)m.pData + 192 * 16, k, sizeof k); ctx->Unmap(cb, 0);
    static std::map<Str, ID3D11BlendState *> bs; static std::map<Str, ID3D11RasterizerState *> rs; u32 bk[5] = {S(0x304), S(0x344), S(0x348), S(0x350), S(0x358)}; auto &b = bs[Str((char *)bk, 20)];
    if (!b) { D3D11_BLEND_DESC d = {}; auto &r = d.RenderTarget[0]; r.BlendEnable = bk[0] != 0; r.SrcBlend = bf(bk[1], 0); r.DestBlend = bf(bk[2], 0); r.SrcBlendAlpha = bf(bk[1], 1); r.DestBlendAlpha = bf(bk[2], 1); r.BlendOp = r.BlendOpAlpha = bk[3] == 0x800A ? D3D11_BLEND_OP_SUBTRACT : bk[3] == 0x800B ? D3D11_BLEND_OP_REV_SUBTRACT : bk[3] == 0x8007 ? D3D11_BLEND_OP_MIN : bk[3] == 0x8008 ? D3D11_BLEND_OP_MAX : D3D11_BLEND_OP_ADD; r.RenderTargetWriteMask = (bk[4] >> 16 & 1) | (bk[4] >> 8 & 1) << 1 | (bk[4] & 1) << 2 | (bk[4] >> 24 & 1) << 3; dev->CreateBlendState(&d, &b); }
    static std::map<Str, ID3D11DepthStencilState *> dss; u32 zk[10] = {S(0x30C) & 1, S(0x35C) & 1, S(0x354) & 7, S(0x32C) & 1, S(0x360) & 255, S(0x364) & 7, S(0x36C) & 255, S(0x370), S(0x374), S(0x378)}; if (!zk[3]) memset(zk + 4, 0, 24);
    auto &z = dss[Str((char *)zk, 40)]; if (!z) { auto op = [](u32 o) { switch (o) { case 0: return D3D11_STENCIL_OP_ZERO; case 0x1E01: return D3D11_STENCIL_OP_REPLACE; case 0x1E02: return D3D11_STENCIL_OP_INCR_SAT; case 0x1E03: return D3D11_STENCIL_OP_DECR_SAT; case 0x150A: return D3D11_STENCIL_OP_INVERT; case 0x8507: return D3D11_STENCIL_OP_INCR; case 0x8508: return D3D11_STENCIL_OP_DECR; } return D3D11_STENCIL_OP_KEEP; };
        D3D11_DEPTH_STENCIL_DESC d = {}; d.DepthEnable = zk[0]; d.DepthWriteMask = zk[1] ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO; d.DepthFunc = (D3D11_COMPARISON_FUNC)(zk[2] + 1); d.StencilEnable = zk[3]; d.StencilWriteMask = (UINT8)zk[4]; d.StencilReadMask = (UINT8)zk[6];
        D3D11_DEPTH_STENCILOP_DESC o = {op(zk[7]), op(zk[8]), op(zk[9]), (D3D11_COMPARISON_FUNC)(zk[5] + 1)}; d.FrontFace = d.BackFace = o; dev->CreateDepthStencilState(&d, &z); }
    u32 rk[5] = {S(0x308) & 1, S(0x39C) & 3, S(0x3A0) & 1, 0, 0}; if (S(0x338) & 1) { rk[3] = S(0x384); rk[4] = S(0x388); }
    rk[3] |= 0; auto &ra = rs[Str((char *)rk, 20) + (char)(S(0x208) >> 4 & 15)]; if (!ra) { D3D11_RASTERIZER_DESC d = {}; float fa, bi; memcpy(&fa, &rk[3], 4); memcpy(&bi, &rk[4], 4); d.FillMode = D3D11_FILL_SOLID; d.CullMode = !rk[0] ? D3D11_CULL_NONE : rk[1] == 0 ? D3D11_CULL_FRONT : D3D11_CULL_BACK; d.FrontCounterClockwise = rk[2];
        d.SlopeScaledDepthBias = fa; d.DepthBias = (INT)(bi * ((S(0x208) >> 4 & 15) == 1 ? 256 : 1)); logf("render: raster state cull %u/%u bias %g/%g", rk[0], rk[1], fa, bi); dev->CreateRasterizerState(&d, &ra); }
    float bc[4]; color(bc, S(0x34C)); UINT strides[2] = {vs * 4, 0}, offs[2] = {where[0] + 256, where[0]}; ID3D11Buffer *vbs[2] = {ring[0], ring[0]}; ctx->OMSetBlendState(b, bc, ~0u); ctx->OMSetDepthStencilState(z, S(0x368) & 255); ctx->RSSetState(ra); ctx->IASetPrimitiveTopology(top); ctx->IASetInputLayout(lay); ctx->IASetVertexBuffers(0, 2, vbs, strides, offs); ctx->VSSetShader(vi->second.s, 0, 0); ctx->PSSetShader(pi->second, 0, 0); ctx->VSSetConstantBuffers(0, 1, &cb); ctx->PSSetConstantBuffers(0, 1, &cb); ctx->PSSetShaderResources(0, 4, sv); ctx->PSSetSamplers(0, 4, ss); if (prim == 1) { ctx->GSSetShader(point_gs(S(0x31C) & 1), 0, 0); ctx->GSSetConstantBuffers(0, 1, &cb); ctx->RSSetState(0); } ctx->DrawIndexed((UINT)tri.size(), 0, 0); if (prim == 1) ctx->GSSetShader(0, 0, 0);
    if (dumping()) { static int step = getenv("RT_STEP") ? atoi(getenv("RT_STEP")) : 0; if (step && g_dn % step == 0) shot(cur->t, (u32)(cur->w * scale_of(cur->w, cur->h)), (u32)(cur->h * scale_of(cur->w, cur->h)), fmt("pass_s%04u.bmp", g_dn).c_str()); }
}
static void shot(ID3D11Texture2D *t, u32 w, u32 h, const char *name) {
    D3D11_TEXTURE2D_DESC d; t->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0; ID3D11Texture2D *s; dev->CreateTexture2D(&d, 0, &s); ctx->CopyResource(s, t); D3D11_MAPPED_SUBRESOURCE m; if (FAILED(ctx->Map(s, 0, D3D11_MAP_READ, 0, &m))) return;
    BITMAPFILEHEADER f = {0x4D42, 54 + w * h * 4, 0, 0, 54}; BITMAPINFOHEADER i = {40, (LONG)w, -(LONG)h, 1, 32}; if (FILE *o = fopen(name, "wb")) { fwrite(&f, 14, 1, o); fwrite(&i, 40, 1, o); for (u32 y = 0; y < h; y++) fwrite((u8 *)m.pData + y * m.RowPitch, 4, w, o); fclose(o); } ctx->Unmap(s, 0); s->Release();
}
static u8 g_gamma[768]; static bool g_gammaset;
extern "C" void hle_SetGammaRamp(Ctx *c) {
    const u8 *r = (const u8 *)P(ARG(0)); if (!g_gammaset || memcmp(g_gamma, r, 768)) { static int n; if (n++ < 6) logf("render: gamma table, red 64/128/192/255 -> %u/%u/%u/%u", r[64], r[128], r[192], r[255]); memcpy(g_gamma, r, 768); g_gammaset = true; } c->esp.d += 8;
}
std::string kernel_busy(); static bool slow_reset; static double g_pms; // time spent handing over the previous frame
static void slow_frame(u32 frame) { // say why, whenever a frame takes visibly longer than the usual 33 ms
    static double last, d0, t0; static u32 u0; if (slow_reset) slow_reset = false, d0 = t0 = 0, u0 = 0; std::string who = kernel_busy(); double t = now_ms(); LARGE_INTEGER f; QueryPerformanceFrequency(&f); double k = 1000.0 / f.QuadPart, d = g_t[0] * k, x = g_t[1] * k;
    if (last && t - last > 42) logf("render: slow frame %u: %.0f ms, of which drawing %.0f (textures %.0f, %u new), shaders %.0f (%u compiled, %u cached), handover %.0f; busy:%s", frame, t - last, d - d0, x - t0, g_upl - u0, g_cms, g_cn, g_chit, g_pms, who.c_str());
    last = t; d0 = d; t0 = x; u0 = g_upl; g_cms = 0; g_cn = g_chit = 0;
}
// The resolution setting changed: remake the full-size targets, keeping what they show, and drop their depth buffers.
static void rescale(float to, ID3D11VertexShader *v, ID3D11SamplerState *sm) {
    static ID3D11PixelShader *p; if (!p) { ID3DBlob *b = compile("Texture2D x;SamplerState s;float4 main(float4 p:SV_Position,float2 t:T):SV_Target{return x.Sample(s,t);}", "ps_5_0"); dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), 0, &p); }
    ID3D11ShaderResourceView *none = 0; ctx->OMSetRenderTargets(0, 0, 0); ctx->PSSetShader(p, 0, 0); g_scale = to;
    for (auto &q : targets) { Target &t = q.second, n = t; float k = scale_of(t.w, t.h); if (!t.t || !scalable(t.w, t.h)) continue;
        D3D11_TEXTURE2D_DESC d; t.t->GetDesc(&d); d.Width = (u32)(t.w * k); d.Height = (u32)(t.h * k); if (FAILED(dev->CreateTexture2D(&d, 0, &n.t))) die(0, "not enough graphics memory for %ux%u", d.Width, d.Height); dev->CreateRenderTargetView(n.t, 0, &n.rtv); dev->CreateShaderResourceView(n.t, 0, &n.srv);
        D3D11_VIEWPORT vp = {0, 0, (float)d.Width, (float)d.Height, 0, 1}; ctx->RSSetViewports(1, &vp); ctx->OMSetRenderTargets(1, &n.rtv, 0); ctx->PSSetShaderResources(0, 1, &t.srv); ctx->Draw(3, 0); ctx->PSSetShaderResources(0, 1, &none); ctx->OMSetRenderTargets(0, 0, 0);
        t.srv->Release(); t.rtv->Release(); t.t->Release(); t = n; }
    for (auto i = depths.begin(); i != depths.end();) { u32 w = i->first >> 16 & 0xFFFF, h = i->first & 0xFFFF; Depth &z = i->second; if (!z.t || scale_of(w, h) == z.k) { ++i; continue; }
        for (auto a = depth_at.begin(); a != depth_at.end();) a->second == &z ? a = depth_at.erase(a) : ++a; if (curz == &z) curz = 0; z.srv->Release(); z.v->Release(); z.t->Release(); i = depths.erase(i); }
    b_rtv = 0; b_dsv = 0; logf("render: scene now %ux%u", (u32)(640 * g_scale), (u32)(480 * g_scale));
}
void render_present(u32 frame) {
    if (!ctx || !cur) return; slow_frame(frame); if (frame % 60 == 0) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); double k = 1000.0 / f.QuadPart / 60; logf("render: per frame: %u draws, %u vertices, %u texture uploads, draw %.1f ms of which textures %.1f ms", g_draws / 60, g_verts / 60, g_upl / 60, g_t[0] * k, g_t[1] * k); g_draws = g_verts = g_upl = 0; g_t[0] = g_t[1] = 0; slow_reset = true; }
    static ID3D11VertexShader *v; static ID3D11PixelShader *p; static ID3D11SamplerState *sm; b_rtv = 0; // the window becomes the bound target
    screen_mode(); RECT cr; if (GetClientRect(g_wnd, &cr) && cr.right > 0 && cr.bottom > 0 && ((u32)cr.right != g_ow || (u32)cr.bottom != g_oh)) resize_buffers();
    if (!v) { ID3DBlob *a = compile("struct O{float4 p:SV_Position;float2 t:T;};O main(uint i:SV_VertexID){O o;o.t=float2(i<<1&2,i&2);o.p=float4(o.t*float2(2,-2)+float2(-1,1),0,1);return o;}", "vs_5_0"), *b = compile("cbuffer G:register(b0){float4 g[257];}Texture2D x;SamplerState s;\n"
        "float3 o(float2 t){int3 i=(int3)(saturate(x.Sample(s,t).rgb)*255+.5);return float3(g[i.r].r,g[i.g].g,g[i.b].b);}\n"
        "float4 main(float4 p:SV_Position,float2 t:T):SV_Target{\n"
        " if(g[256].x==0)return float4(o(t),1);\n"
        " float2 z=g[256].yz,q=t*2-1,u=t;                                                                                    // flat glass\n"
        " float3 c=o(u)*.5+(o(u-float2(.0011,0))+o(u+float2(.0011,0)))*.25;                                                      // soft beam\n"
        " float l=dot(c,float3(.3,.59,.11)),a=.5*(1-.45*l)*saturate(z.y/480-1);c*=1-a*(.5+.5*cos(6.2831853*u.y*240));               // 240 scan lines\n"
        " float3 m=.84;int k=(int)p.x%3;if(k==0)m.r=1.12;else if(k==1)m.g=1.12;else m.b=1.12;c*=m*(1.24+.4*a);                    // phosphor stripes\n"
        " float2 w=q*q;return float4(c*(1-.22*(w.x*w.x+w.y*w.y)),1);}", "ps_5_0"); dev->CreateVertexShader(a->GetBufferPointer(), a->GetBufferSize(), 0, &v); dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), 0, &p);
        D3D11_SAMPLER_DESC d = {D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP}; dev->CreateSamplerState(&d, &sm); }
    if (!g_bb) { ID3D11Texture2D *t; chain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&t); dev->CreateRenderTargetView(t, 0, &g_bb); t->Release(); }
    static ID3D11Buffer *gb; if (!gb) { D3D11_BUFFER_DESC d = {4096 + 16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE}; dev->CreateBuffer(&d, 0, &gb); }
    D3D11_MAPPED_SUBRESOURCE gm; ctx->Map(gb, 0, D3D11_MAP_WRITE_DISCARD, 0, &gm); for (int i = 0; i < 256; i++) for (int j = 0; j < 3; j++) ((float *)gm.pData)[i * 4 + j] = g_gammaset ? g_gamma[j * 256 + i] / 255.f : i / 255.f; float *gp = (float *)gm.pData + 1024; gp[0] = g_set.crt; gp[1] = std::min((float)g_ow, g_oh * 4 / 3.f); gp[2] = gp[1] * 3 / 4; gp[3] = 0; ctx->Unmap(gb, 0); ctx->PSSetConstantBuffers(0, 1, &gb);
    ID3D11ShaderResourceView *n = 0; ctx->OMSetRenderTargets(1, &g_bb, 0); float black[4] = {0, 0, 0, 1}, pw = std::min((float)g_ow, g_oh * 4 / 3.f), ph = pw * 3 / 4; ctx->ClearRenderTargetView(g_bb, black); D3D11_VIEWPORT vp = {(g_ow - pw) / 2, (g_oh - ph) / 2, pw, ph, 0, 1}; ctx->RSSetViewports(1, &vp); ctx->RSSetState(0); ctx->OMSetBlendState(0, 0, ~0u); ctx->OMSetDepthStencilState(0, 0); ctx->IASetInputLayout(0); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); ctx->VSSetShader(v, 0, 0); ctx->PSSetShader(p, 0, 0); ctx->PSSetShaderResources(0, 1, &cur->srv); ctx->PSSetSamplers(0, 1, &sm); ctx->Draw(3, 0); ctx->PSSetShaderResources(0, 1, &n);
    static u32 every = getenv("RT_SHOT") ? atoi(getenv("RT_SHOT")) : 0; static bool when = getenv("RT_WHEN"); if (every && frame && frame % every == 0 && (!when || g_seen && frame < g_seen + 200)) { ID3D11Texture2D *t; chain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&t); shot(t, g_ow, g_oh, fmt("shot_%05u.bmp", frame).c_str()); t->Release(); }
    static FILE *tf = getenv("RT_TIMES") ? fopen("times.txt", "w") : 0; if (tf) fprintf(tf, "P %u %.3f\n", frame, now_ms()); // testing: when each picture is handed over, and shown
    double p0 = now_ms(); chain->Present(g_set.vsync ? 1 : 0, !g_set.vsync && g_tear && !g_excl ? DXGI_PRESENT_ALLOW_TEARING : 0); g_pms = now_ms() - p0; if (tf) fprintf(tf, "Q %u %.3f\n", frame, now_ms()); if (g_set.scale != g_scale) rescale(g_set.scale, v, sm);
}
