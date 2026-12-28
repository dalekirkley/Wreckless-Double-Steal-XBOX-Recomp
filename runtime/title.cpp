// Draws a line of text in the style of the title screen's menu: bold italic, yellow to orange, blue edge, black shadow.
// The game has these lines only as pictures, so a new line has to be drawn to match them.
#include <windows.h>
#include <vector>
#include <algorithm>
#include <math.h>
#include <string.h>
typedef unsigned char u8;
// w x h pixels of r, g, b, a. The letters are 17 tall from row 24, centred across.
std::vector<u8> title_text(const char *s, int w, int h) {
    const int Q = 8; int W = w * Q, H = h * Q; BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB}}; void *bits = 0; HDC dc = CreateCompatibleDC(0); HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, 0, 0); std::vector<u8> out(w * h * 4); if (!bm) { DeleteDC(dc); return out; }
    HGDIOBJ b0 = SelectObject(dc, bm); HFONT f = CreateFontW(-(int)(23.5f * Q), 0, 0, 0, FW_BOLD, TRUE, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Arial"); HGDIOBJ f0 = SelectObject(dc, f);
    memset(bits, 0, W * H * 4); SetBkMode(dc, TRANSPARENT); SetTextColor(dc, 0xFFFFFF); SetTextAlign(dc, TA_BASELINE | TA_LEFT); TextOutA(dc, Q * 20, 41 * Q, s, (int)strlen(s)); GdiFlush();
    std::vector<float> big(W * H); int l = W, r = 0; for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if ((big[y * W + x] = ((u8 *)bits)[(y * W + x) * 4 + 1] / 255.f) > .5f) l = std::min(l, x), r = std::max(r, x);
    SelectObject(dc, f0); SelectObject(dc, b0); DeleteObject(f); DeleteObject(bm); DeleteDC(dc); int shift = (l + r) / 2 - W / 2;
    // how much of each pixel is letter, edge and shadow, from the distance to the nearest letter
    std::vector<float> fill(w * h), edge(w * h), lower(w * h), dark(w * h); std::vector<int> in;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { float a = 0; for (int j = 0; j < Q; j++) for (int i = 0; i < Q; i++) { int X = x * Q + i + shift; if (X >= 0 && X < W) a += big[(y * Q + j) * W + X]; } fill[y * w + x] = a / (Q * Q); }
    auto grow = [&](std::vector<float> &o, float R, float dx, float dy) { int n = (int)ceil(R) + 3; for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { float m = 0; for (int j = -n; j <= n; j++) for (int i = -n; i <= n; i++) { int X = x + i, Y = y + j; if (X < 0 || Y < 0 || X >= w || Y >= h) continue; float d = hypotf(i + dx, j + dy), k = std::clamp(R + .5f - d, 0.f, 1.f); m = std::max(m, fill[Y * w + X] * k); } o[y * w + x] = m; } };
    grow(edge, 2.1f, 0, 0); grow(lower, 2, 1, 1); grow(dark, 1.8f, 2, 2);
    static const float C[][4] = {{23, 255, 222, 0}, {28, 255, 206, 0}, {33, 255, 180, 2}, {37, 255, 137, 0}, {41, 255, 112, 0}}, B[][4] = {{21, 14, 44, 140}, {25, 22, 60, 176}, {33, 20, 52, 180}, {39, 18, 54, 190}, {41, 10, 38, 134}, {44, 8, 34, 125}};
    auto at = [](const float (*t)[4], int n, float y, float *c) { int i = 0; while (i < n - 2 && y > t[i + 1][0]) i++; float k = std::clamp((y - t[i][0]) / (t[i + 1][0] - t[i][0]), 0.f, 1.f); for (int j = 0; j < 3; j++) c[j] = t[i][j + 1] + (t[i + 1][j + 1] - t[i][j + 1]) * k; };
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        float c[3], b[3], F = fill[y * w + x], E = std::max({F, edge[y * w + x], lower[y * w + x]}), a = E + (1 - E) * dark[y * w + x] * .75f; at(C, 5, (float)y, c); at(B, 6, (float)y, b); u8 *o = &out[(y * w + x) * 4];
        for (int j = 0; j < 3; j++) o[j] = a > 0 ? (u8)((c[j] * F + b[j] * (E - F)) / a + .5f) : 0; o[3] = (u8)(a * 255 + .5f);
    }
    return out;
}
// The same as 4x4 blocks of the game's compressed kind (DXT5), for a part of its picture at 1/2^mip size. w and h are multiples of 4.
static void block(const u8 *p, int stride, u8 *o) {
    int hi = 0, lo = 255; for (int i = 0; i < 16; i++) { int a = p[i / 4 * stride + i % 4 * 4 + 3]; hi = std::max(hi, a); lo = std::min(lo, a); } memset(o, 0, 16); if (!hi) return; if (hi == lo) lo = hi - 1;
    o[0] = (u8)hi; o[1] = (u8)lo; unsigned long long bits = 0; auto px = [&](int i) { return p + i / 4 * stride + i % 4 * 4; };
    for (int i = 0; i < 16; i++) { int k = ((hi - px(i)[3]) * 7 + (hi - lo) / 2) / (hi - lo); bits |= (unsigned long long)(k == 0 ? 0 : k == 7 ? 1 : k + 1) << 3 * i; } memcpy(o + 2, &bits, 6);
    unsigned best = ~0u; auto pack = [](const u8 *c) { return (c[0] >> 3) << 11 | (c[1] >> 2) << 5 | c[2] >> 3; };
    for (int a = 0; a < 16; a++) for (int b = a; b < 16; b++) { // the two of its colours that suit the rest best
        int A = pack(px(a)), B = pack(px(b)), C[4][3]; if (!px(a)[3] || !px(b)[3]) continue; if (A < B) std::swap(A, B); int V[2] = {A, B}; for (int k = 0; k < 2; k++) C[k][0] = (V[k] >> 11) * 255 / 31, C[k][1] = (V[k] >> 5 & 63) * 255 / 63, C[k][2] = (V[k] & 31) * 255 / 31;
        for (int j = 0; j < 3; j++) C[2][j] = (2 * C[0][j] + C[1][j]) / 3, C[3][j] = (C[0][j] + 2 * C[1][j]) / 3; unsigned e = 0, sel = 0;
        for (int i = 0; i < 16; i++) { unsigned m = ~0u, w = 0; for (int k = 0; k < 4; k++) { unsigned d = 0; for (int j = 0; j < 3; j++) { int q = C[k][j] - px(i)[j]; d += q * q; } if (d < m) m = d, w = k; } sel |= w << 2 * i; e += m / 16 * px(i)[3] / 16; }
        if (e < best) { best = e; memcpy(o + 8, V, 2); memcpy(o + 10, V + 1, 2); memcpy(o + 12, &sel, 4); }
    }
}
std::vector<u8> title_blocks(const char *s, int w, int h, int mip) {
    std::vector<u8> t = title_text(s, w - 2, h), p(w * h * 4); for (int y = 0; y < h; y++) memcpy(&p[y * w * 4], &t[y * (w - 2) * 4], (w - 2) * 4); // two empty columns, as in the game's
    for (; mip--; w /= 2, h /= 2) { std::vector<u8> n(w / 2 * (h / 2) * 4); for (int y = 0; y < h / 2; y++) for (int x = 0; x < w / 2; x++) { int c[3] = {}, a = 0; for (int k = 0; k < 4; k++) { u8 *q = &p[((y * 2 + k / 2) * w + x * 2 + k % 2) * 4]; a += q[3]; for (int j = 0; j < 3; j++) c[j] += q[j] * q[3]; } u8 *o = &n[(y * (w / 2) + x) * 4]; for (int j = 0; j < 3; j++) o[j] = a ? (u8)(c[j] / a) : 0; o[3] = (u8)(a / 4); } p = n; }
    std::vector<u8> o(w * h); for (int y = 0; y < h; y += 4) for (int x = 0; x < w; x += 4) block(&p[(y * w + x) * 4], w * 4, &o[y * w + x * 4]); return o;
}
