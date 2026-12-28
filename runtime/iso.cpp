// Reads the game's files from the user's own disc image, or from a folder holding the same files.
#include "rt.h"
#include <map>
#include <vector>
#include <algorithm>
#include <mutex>
#include <filesystem>
struct Ent { u32 sector, size; bool dir; };
static HANDLE g_iso = INVALID_HANDLE_VALUE; static u64 g_base; static std::map<std::string, Ent> g_ents;
// In a folder, a file's number is the upper half of its offset. Files are opened when first read and stay open.
struct Loose { std::wstring path; HANDLE h; }; static std::vector<Loose> g_loose; static std::mutex g_loose_m;
static HANDLE loose(u64 off) {
    std::lock_guard<std::mutex> l(g_loose_m); u32 i = (u32)(off >> 32); if (i >= g_loose.size()) return INVALID_HANDLE_VALUE;
    Loose &f = g_loose[i]; if (f.h == INVALID_HANDLE_VALUE) { f.h = CreateFileW(f.path.c_str(), GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0); if (f.h == INVALID_HANDLE_VALUE) logf("cannot open game file %u: error %lu", i, GetLastError()); } return f.h;
}
u32 iso_read(u64 off, void *dst, u32 n) {
    HANDLE g_iso = ::g_iso; if (!g_loose.empty()) { g_iso = loose(off); off &= 0xFFFFFFFF; if (g_iso == INVALID_HANDLE_VALUE) return 0; }
    OVERLAPPED o = {}; o.Offset = (DWORD)off; o.OffsetHigh = (DWORD)(off >> 32); DWORD got = 0;
    ReadFile(g_iso, dst, n, &got, &o); return got;
}
static std::string lower(std::string s) { std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return (char)tolower(ch); }); return s; }
static void walk(u32 sector, u32 size, const std::string &path, int depth) {
    if (depth > 16 || size > (16u << 20)) return;
    std::vector<u8> d(size); if (iso_read(g_base + (u64)sector * 2048, d.data(), size) != size) return;
    std::vector<bool> seen(size); std::vector<u32> st{0};
    while (!st.empty()) {
        u32 o = st.back(); st.pop_back(); if (o + 14 > size || seen[o]) continue; seen[o] = true;
        u16 l, r; u32 sec, sz; memcpy(&l, &d[o], 2); memcpy(&r, &d[o + 2], 2); memcpy(&sec, &d[o + 4], 4); memcpy(&sz, &d[o + 8], 4);
        u8 at = d[o + 12], nl = d[o + 13]; if (l == 0xFFFF || o + 14 + nl > size) continue;
        std::string n = path + lower(std::string((char *)&d[o + 14], nl));
        if (l) st.push_back(l * 4u); if (r && r != 0xFFFF) st.push_back(r * 4u);
        g_ents[n] = {sec, sz, (at & 0x10) != 0};
        if (at & 0x10 && sz) walk(sec, sz, n + "\\", depth + 1);
    }
}
static bool open_folder(const std::wstring &root) {
    namespace fs = std::filesystem; std::error_code e; g_ents[""] = {0, 0, true}; g_loose.push_back({root, INVALID_HANDLE_VALUE});
    for (fs::recursive_directory_iterator i(root, e), end; !e && i != end; i.increment(e)) {
        std::string n; for (wchar_t ch : i->path().wstring().substr(root.size() + 1)) n += (char)ch;
        std::error_code e2; bool d = i->is_directory(e2); g_ents[lower(n)] = {(u32)g_loose.size(), d ? 0 : (u32)i->file_size(e2), d}; g_loose.push_back({i->path().wstring(), INVALID_HANDLE_VALUE});
    }
    logf("game folder: %u entries", (u32)g_ents.size() - 1); return !e && g_ents.size() > 1;
}
bool iso_open(const wchar_t *p) {
    DWORD a = GetFileAttributesW(p); if (a != INVALID_FILE_ATTRIBUTES && a & FILE_ATTRIBUTE_DIRECTORY) { std::wstring r = p; while (r.size() > 1 && (r.back() == L'\\' || r.back() == L'/')) r.pop_back(); return open_folder(r); }
    g_iso = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0); if (g_iso == INVALID_HANDLE_VALUE) return false;
    for (u64 b : {0ull, 0x18300000ull, 0x0FD90000ull, 0x02080000ull}) {
        u8 s[2048]; if (iso_read(b + 0x10000, s, 2048) == 2048 && !memcmp(s, "MICROSOFT*XBOX*MEDIA", 20)) {
            u32 r[2]; memcpy(r, s + 20, 8); g_base = b; g_ents[""] = {r[0], r[1], true}; walk(r[0], r[1], "", 0); return true; }
    }
    return false;
}
bool iso_find(const std::string &path, u64 *off, u32 *size, bool *dir) {
    std::string k = lower(path); while (!k.empty() && k.back() == '\\') k.pop_back(); while (!k.empty() && k[0] == '\\') k.erase(0, 1);
    auto i = g_ents.find(k); if (i == g_ents.end()) return false;
    *off = g_loose.empty() ? g_base + (u64)i->second.sector * 2048 : (u64)i->second.sector << 32; *size = i->second.size; *dir = i->second.dir; return true;
}
