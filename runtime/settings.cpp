// Display settings: remembered in settings.ini, and changed from menus drawn by the game's own menu code and font.
#include "rt.h"
Settings g_set; std::vector<unsigned char> title_blocks(const char *, int, int, int);
static const float SCALE[] = {1, 1.5f, 2, 2.5f, 3, 4, 5, 6}; static const char *SCALES = "1x|1.5x|2x|2.5x|3x|4x|5x|6x";
static int scale_index() { int b = 0; for (int i = 0; i < 8; i++) if (fabsf(SCALE[i] - g_set.scale) < fabsf(SCALE[b] - g_set.scale)) b = i; return b; }
static void save() {
    FILE *f = fopen("settings.ini", "w"); if (!f) { logf("settings could not be saved"); return; }
    fprintf(f, "fps=%u\nvsync=%u\nresolution=%g\ncrt=%u\ndepthblur=%u\nglow=%u\nsoftfocus=%u\nscreen=%d\n", g_set.sixty ? 60 : 30, g_set.vsync, g_set.scale, g_set.crt, g_set.depth, g_set.glow, g_set.soft, g_set.screen); fclose(f);
}
void settings_init() { // the saved values, then anything given on the command line for this run
    if (FILE *f = fopen("settings.ini", "r")) {
        char l[128], k[64]; float v; while (fgets(l, sizeof l, f)) if (sscanf(l, " %63[a-z] = %f", k, &v) == 2) {
            std::string n = k; if (n == "fps") g_set.sixty = v != 30; else if (n == "vsync") g_set.vsync = v != 0; else if (n == "resolution") g_set.scale = v; else if (n == "crt") g_set.crt = v != 0; else if (n == "depthblur") g_set.depth = v != 0; else if (n == "glow") g_set.glow = v != 0; else if (n == "softfocus") g_set.soft = v != 0; else if (n == "screen") g_set.screen = v == 1 ? 1 : v == 2 ? 2 : 0; }
        fclose(f);
    }
    if (const char *e = getenv("RT_FPS")) g_set.sixty = atoi(e) != 30;
    if (const char *e = getenv("RT_SCALE")) g_set.scale = (float)atof(e);
    if (const char *e = getenv("RT_SCREEN")) g_set.screen = atoi(e) % 3;
    if (!(g_set.scale >= 1)) g_set.scale = 1; if (g_set.scale > 6) g_set.scale = 6;
    logf("settings: %d pictures a second in missions, vsync %s, resolution %gx, CRT filter %s", g_set.sixty ? 60 : 30, g_set.vsync ? "on" : "off", g_set.scale, g_set.crt ? "on" : "off");
}

// The game's menu entries: name[32], id, type, value, count, choices, then links that the game fills in.
// Types: 0 opens a submenu, 5 picks from "a|b|c", 7 goes back. These tables use memory between the game's image and 0x200000.
enum { ENTRY = 0x44, PAUSE = 0x1FE000, PAUSE_SUB = 0x1FE200, FRONT = 0x1FE480, TEXT = 0x1FE700, WIDGET = 0x1FE800, PAD = 0x1FEB00, ID = 0x50, N = 9 };
extern "C" { void f_0001F4B0(Ctx *); void f_0001F4E0(Ctx *); void f_0001F860(Ctx *); void f_0001FA90(Ctx *); void f_0001FAD0(Ctx *); void f_0001FE70(Ctx *); void f_0001FFC0(Ctx *); void f_00020B20(Ctx *); void f_000CC920(Ctx *); void f_000CCF30(Ctx *); void f_000CCF80(Ctx *); void f_000CCFC0(Ctx *); void f_000E1DE0(Ctx *); void f_000CCB50(Ctx *); void f_0002C480(Ctx *); void f_000E1C40(Ctx *); void f_000E4310(Ctx *); }
static u32 call(Ctx *c, GuestFn f, u32 self, std::initializer_list<u32> args = {}) { // call a game function without disturbing the caller's registers
    Ctx k = *c; k.esp.d -= 64; for (auto a = args.end(); a != args.begin();) { k.esp.d -= 4; M32(k.esp.d) = *--a; } k.esp.d -= 4; M32(k.esp.d) = 0; k.ecx.d = self; f(&k); return k.eax.d;
}
void settings_screen(int s) { g_set.screen = s; save(); }
static u32 text(u32 at, const char *s) { strcpy((char *)P(at), s); return at; }
static void entry(u32 a, const char *name, u32 id, u32 type, u32 value = 0, u32 choices = 0) { memset(P(a), 0, ENTRY); text(a, name); M32(a + 0x20) = id; M32(a + 0x24) = type; M32(a + 0x28) = value; M32(a + 0x30) = choices; }
static void settings_table(u32 t) {
    entry(t, "Screen", ID + 8, 5, g_set.screen, text(TEXT + 128, "Window|Borderless|Exclusive")); t += ENTRY;
    entry(t, "Frame rate", ID + 1, 5, g_set.sixty, text(TEXT, "30|60")); entry(t + ENTRY, "VSync", ID + 2, 5, g_set.vsync, text(TEXT + 16, "Off|On"));
    entry(t + ENTRY * 2, "Resolution", ID + 3, 5, scale_index(), text(TEXT + 32, SCALES)); entry(t + ENTRY * 3, "CRT filter", ID + 4, 5, g_set.crt, TEXT + 16); 
    entry(t + ENTRY * 4, "Depth blur", ID + 5, 5, g_set.depth, TEXT + 16); entry(t + ENTRY * 5, "Glow", ID + 6, 5, g_set.glow, TEXT + 16); entry(t + ENTRY * 6, "Soft focus", ID + 7, 5, g_set.soft, TEXT + 16); entry(t + ENTRY * 7, "Return", ID + 9, 7);
}
static bool ours(u32 e) { return e >= PAUSE_SUB && e < PAUSE_SUB + N * ENTRY || e >= FRONT && e < FRONT + N * ENTRY; }
extern "C" {
// The pause menu is being built: use a copy of its table with "Display" added before "Return"
void rt_pause_table(Ctx *c) { u32 n = c->ecx.d; memcpy(P(PAUSE), P(0x156580), (n - 1) * ENTRY); entry(PAUSE + (n - 1) * ENTRY, "Display", ID, 0); memcpy(P(PAUSE + n * ENTRY), P(0x156580 + (n - 1) * ENTRY), ENTRY); c->ecx.d = n + 1; }
void rt_pause_sub(Ctx *c) { settings_table(PAUSE_SUB); call(c, f_000CCF30, c->esi.d, {N, PAUSE_SUB, ID}); }
// A menu is about to list its entries: give the settings a wider box and their own title
void rt_menu_list(Ctx *c) {
    u32 m = c->ecx.d, at = M32(m + 0x1BC); bool settings = ours(at); if (!settings && (at < PAUSE || at >= PAUSE_SUB)) return;
    text(m + 0x1C1, settings ? "DISPLAY" : "PAUSE"); call(c, f_0001FFC0, m, {settings ? 0x118u : 0xB4u, settings ? 0x15Bu : 0xF0u, 0});
}
// A menu reports a changed or chosen entry. Returns 1 if it was one of the settings.
int rt_menu_option(Ctx *c) {
    u32 e = ARG(0), id = M32(e + 0x20), v = M32(e + 0x28); bool front = !ARG(2); if (M32(e + 0x24) == 7 || id < ID || id > ID + N) return front; Settings was = g_set; // no mission in the front end
    if (id == ID + 1) g_set.sixty = v != 0; if (id == ID + 2) g_set.vsync = v != 0; if (id == ID + 3) g_set.scale = SCALE[v & 7]; if (id == ID + 4) g_set.crt = v != 0; if (id == ID + 5) g_set.depth = v != 0; if (id == ID + 6) g_set.glow = v != 0; if (id == ID + 7) g_set.soft = v != 0; if (id == ID + 8) g_set.screen = v % 3;
    if (memcmp(&was, &g_set, sizeof was)) { save(); logf("settings: %d fps, vsync %d, resolution %gx, CRT %d, depth blur %d, glow %d, soft focus %d, screen %d", g_set.sixty ? 60 : 30, g_set.vsync, g_set.scale, g_set.crt, g_set.depth, g_set.glow, g_set.soft, g_set.screen); }
    c->eax.b.l = 1; return 1;
}
// Left and right change a setting at once, and so does A, instead of the game's way of A, then up or down, then A.
static bool step(Ctx *c, u32 m, u32 e, int by) {
    if (!ours(e) || M32(e + 0x24) != 5) return false; int n = M32(e + 0x2C), v = M32(e + 0x28) + by; M32(e + 0x28) = (v + n) % n;
    call(c, f_000CCB50, m); call(c, f_0002C480, 0, {e, 1, 0}); return true;
}
void rt_menu_pad(Ctx *c) { // left and right normally jump to the first and last entries, so the menu gets a copy of the pad without them
    u32 m = c->ecx.d, e = M32(m + 0x1BC), pad = ARG(0), b = M16(pad + 0x48); if (!ours(e)) return;
    if (M32(e + 0x20) == ID + 8 && M32(e + 0x28) != (u32)g_set.screen) { M32(e + 0x28) = g_set.screen; call(c, f_000CCB50, m); } // F11 also changes it
    if (b & 12) step(c, m, e, b & 4 ? -1 : 1); memcpy(P(PAD + 0x100), P(pad), 0xE8); M16(PAD + 0x100) &= ~12; ARG(0) = PAD + 0x100;
}
int rt_menu_enter(Ctx *c) { return step(c, c->ecx.d, M32(ARG(0) + 0x98), 1); } // going back also comes here, with an entry of its own
// The same menu in the front end. The Back button opens it. While it is open the screens behind see an idle pad.
static bool g_open, g_hold;
void rt_front_input(Ctx *c) {
    u32 pad = c->eax.d; if (!pad) return;
    if (g_open) { if (!(call(c, f_000CCFC0, WIDGET, {pad}) & 0xFF)) { call(c, f_0001FAD0, WIDGET); g_open = false; } }
    else if (g_hold) g_hold = call(c, f_000E1DE0, 0, {pad}) != 0; // until the button that closed it is let go
    else if (M16(pad + 0x48) & 0x20) {
        g_open = g_hold = true; settings_table(FRONT); memset(P(WIDGET), 0, 0x20C); call(c, f_000CC920, WIDGET); call(c, f_0001F4B0, WIDGET); call(c, f_0001FA90, WIDGET, {0xFF808080, 1});
        call(c, f_0001F4E0, WIDGET, {0xB4, 0x40}); call(c, f_0001F860, WIDGET, {0}); call(c, f_000CCF30, WIDGET, {N, FRONT, 0}); call(c, f_000CCF80, WIDGET, {0x2C480, 0});
    }
    if (!g_open && !g_hold) return;
    memset(P(PAD), 0, 0xE8); memcpy(P(PAD + 0x4A), P(pad + 0x4A), 0xE8 - 0x4A); memset(P(PAD + 0x4C), 0, 0x20); c->eax.d = PAD;
}
// The title screen gets a fourth line, "Quit to desktop". Its other three (items of the game's own layout) move closer together,
// to 25 pixels apart. The picture of "Load replay" is 2 pixels lower in its frame than the others.
// The game cuts these lines out of one 1024x512 picture. The new one goes into an empty part of it, in memory, and is drawn like
// the rest: while the layout is being drawn, its list has a copy of the last item with a place in the picture of its own.
enum { LINE = 0x1FED00, LINE_DEF = LINE + 0x40, LINE_SET = LINE + 0x60, LINE_CUTS = LINE + 0xA0, LINE_LIST = LINE + 0x130 };
static bool g_quit; static u32 g_shown, g_list; // the layout with the extra item in its list
static u32 title(u32 l) { // the layout's list of items, if it is the title screen's
    if (!l || M32(M32(l + 4) + 4) != 4) return 0; u32 it = M32(l + 8), n = M32(M32(M32(it + 4) + 4)); return n && !strcmp((char *)P(n), "Newgame") ? it : 0;
}
static void pick(Ctx *c, u32 item, u32 on) { call(c, g_dispatch[M32(M32(item) + 0x1C) - CODE_LO], item, {on}); }
void rt_title_place(Ctx *c) {
    u32 l = c->ecx.d, it = title(l); if (!it) { g_quit = false; return; } if (M32(l + 0x14) != 3) g_quit = false;
    for (int i = 1; i < 4; i++) { float y = 147.f + 25 * i - (i == 3 ? 2 : 0); memcpy(P(M32(it + i * 4) + 0x10), &y, 4); }
    u32 s = M32(it + 12), set = M32(s + 8); if (M32(l + 0x14) == 3 && !g_quit && !M8(s + 0x1A)) pick(c, s, 1);
    static std::vector<unsigned char> art[3]; if (art[0].empty()) for (int m = 0; m < 3; m++) art[m] = title_blocks("QUIT TO DESKTOP", 352, 64, m);
    u32 at = set + 0x200; for (int m = 0; m < 3; m++) { u32 row = (1024 >> m) * 4, len = (352 >> m) * 4; for (u32 y = 0, n = 16 >> m; y < n; y++) if (memcmp(P(at + (n * 4 + y) * row), &art[m][y * len], len)) memcpy(P(at + (n * 4 + y) * row), &art[m][y * len], len); at += row * (128 >> m); }
    memcpy(P(LINE), P(s), 0x30); memcpy(P(LINE_DEF), P(M32(s + 4)), 0x20); memcpy(P(LINE_SET), P(set), 0x40); memcpy(P(LINE_CUTS), P(M32(set + 0xC)), 5 * 24); memcpy(P(LINE_CUTS + 5 * 24), P(LINE_CUTS + 4 * 24), 24);
    M32(LINE_CUTS + 5 * 24 + 4) = 0x08000000; M32(LINE_CUTS + 5 * 24 + 8) = 0x0A000578; M32(LINE_SET + 0xC) = LINE_CUTS; M16(LINE_DEF + 6) = 5; M32(LINE + 4) = LINE_DEF; M32(LINE + 8) = LINE_SET; M8(LINE + 0x1A) = g_quit; float y = 247; memcpy(P(LINE + 0x10), &y, 4);
    memcpy(P(LINE_LIST), P(it), 16); M32(LINE_LIST + 16) = LINE; g_list = it; g_shown = l; M32(l + 8) = LINE_LIST; M32(M32(l + 4) + 4) = 5;
}
void rt_title_done(Ctx *c) { if (g_shown) { M32(g_shown + 8) = g_list; M32(M32(g_shown + 4) + 4) = 4; g_shown = 0; } }
int rt_title_key(Ctx *c) { // 11-14: up, down, left, right. Returns 1 if the game should not see it.
    u32 l = c->ecx.d, k = ARG(0), it = title(l); if (!it || !M8(l + 0x10) || k < 11 || k > 14) return 0; bool down = k == 12 || k == 14;
    if (!g_quit && !(down && M32(l + 0x14) == 3)) return 0;
    if (g_quit != down) { g_quit = down; pick(c, M32(it + 12), !down); call(c, f_000E4310, 0x1CE150, {3, 0, 0xFF, 0}); }
    return 1;
}
void rt_title_accept(Ctx *c) { if (g_quit && title(M32(c->esi.d + 0xC))) quit_game(); }
void rt_front_draw(Ctx *c, int main) { // just before the front end shows a picture. The main menu (screen 2) and Options (13) also get a hint.
    static u32 last = ~0u; u32 st = main ? M32(c->esi.d + 0x20) : 0; if (st != last && getenv("RT_POS")) logf("front end screen %x", st); last = st;
    if (!g_open && st != 2 && st != 0xD) return; call(c, f_0001FE70, 0); if (g_open) { call(c, f_00020B20, WIDGET); return; }
    float x = 232, y = 440; u32 xy[2]; memcpy(xy, &x, 4); memcpy(xy + 1, &y, 4); call(c, f_000E1C40, M32(0x16D7BC), {xy[0], xy[1], 0xFFE0E0E0, text(TEXT + 96, "BACK: DISPLAY"), 0});
}
}
