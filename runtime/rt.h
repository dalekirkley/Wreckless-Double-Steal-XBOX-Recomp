#pragma once
#include "cpu.h"
#include <windows.h>
#include <string>
#include <vector>
#include <algorithm>
#include <stdarg.h>
#include <math.h>
struct Settings { bool sixty = false, vsync = false, crt = true, depth = true, glow = true, soft = true; float scale = 1; int screen = 1; /* 0 window, 1 borderless, 2 exclusive */ }; extern Settings g_set; void settings_init(); void settings_screen(int); void quit_game();
void logf(const char *fmt, ...);
[[noreturn]] void die(Ctx *c, const char *fmt, ...);
bool iso_open(const wchar_t *path);
bool iso_find(const std::string &path, u64 *offset, u32 *size, bool *dir);
u32 iso_read(u64 offset, void *dst, u32 n);
void kernel_init(u32 thunk_va, u32 image_end);
bool kernel_call(Ctx *c, u32 va);
u32 kernel_start_thread(u32 start, u32 a1, u32 a2, u32 stack, u32 tls, bool suspended);
u32 mem_contig(u32 size, u32 align, u32 low = 0, u32 high = ~0u);
#define ARG(n) M32(c->esp.d + 4 + 4 * (n))
void gpu_init();
void gpu_interrupt(u32 obj);           // the driver connected its interrupt routine
void kernel_isr();                     // run it on the interrupt thread
void dump(Ctx *c);
void kernel_dump_threads();
void gpu_dump();
void audio_init();
void render_init();
void render_clear(const u32 *st);
void render_draw(const u32 *st, u32 prim, const std::vector<u32> &idx, const std::vector<u32> &inl, const float (*consts)[4], const u32 (*prog)[4], const float (*attr)[4]);
void render_present(u32 frame);
void render_count(bool on); void render_count_clear(); void render_report(u32 addr); void render_reports();
void kernel_each_thread(void (*f)(HANDLE));
void render_state_program(const u32 (*prog)[4], u32 start, float (*c)[4], const float *v0);
void audio_write(u32 a, u32 v);
void kernel_audio_isr();
