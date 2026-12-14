/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
/*
 * gpu_test.c - unit test for the GPU's command and status side
 * (src/gpu/gpu.c, gpu_commands.c), driven through GP0/GP1 exactly as software
 * drives it, against psx-spx graphicsprocessingunitgpu.md. Nothing here
 * rasterises: the renderer is a set of recording stubs, and only the CPU copy
 * of VRAM (which fill, copy, upload and readback act on) is checked by value.
 *   :102-117   GP0(02h) fill: 24->15 bit colour, mask bit 0, ignores GP0(E6h)
 *   :139-151   polygon command lengths; :223-252 lines; :265-300 rectangles
 *   :355-364   the textured polygon's tpage attribute updates GPUSTAT.0-8
 *   :376-404   GP0(E1h): bits 0-10 -> GPUSTAT.0-10, bit 11 -> GPUSTAT.15;
 *              depth 3 "is same as setting 2 (15bit)"
 *   :405-415   GP0(E2h) texture window fields
 *   :436-447   GP0(E3h)/(E4h) drawing area; :449-455 GP0(E5h) 11-bit signed
 *   :462-477   GP0(E6h) -> GPUSTAT.11-12; mask applies to CPU->VRAM and
 *              VRAM->VRAM, not to fill
 *   :487-563   transfers: A0h/C0h/80h decoded from the top three bits,
 *              copy-size masking, fill masking and rounding, edge wrapping
 *   :567-575   GP0(1Fh) raises IRQ1 / GPUSTAT.24; GP1(02h) acknowledges
 *   :607-625   GP1(00h) reset; "GP1.read becomes 14802000h"
 *   :639-647   GP1(03h) -> GPUSTAT.23; :649-661 GP1(04h) -> GPUSTAT.29-30
 *   :743-757   GP1(08h) -> GPUSTAT.14,16-22
 *   :766-799   GP1(10h) register reads (v2 GPU), mirrors, latch semantics
 *   :854-890   GPUSTAT bit by bit, bit 13 "always 1 when GP1(08h).5=0",
 *              bit 25 per DMA direction, bit 27 during a VRAM->CPU read
 */
#include "../src/utils/platform.c"   /* first: it sets the POSIX feature macro */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "log.h"

LogLevel current_log_level = LOG_LEVEL_SILENT;
void log_print(LogCategory category, LogLevel level, const char* format, ...) {
    (void)category; (void)level; (void)format;
}
void lua_debug_notify(const char* event_name) { (void)event_name; }

#include "../src/gpu/vram.c"
#include "../src/gpu/gpu_helpers.c"
#include "../src/gpu/gpu.c"
#include "../src/gpu/gpu_commands.c"

/* --- stubs ------------------------------------------------------------- */

static int g_irq_gpu_level = 0, g_irq_gpu_rises = 0;
void interconnect_set_irq_line(Interconnect* inter, uint32_t irq_line, bool state) {
    (void)inter;
    if (irq_line != IRQ_GPU) return;
    if (state && !g_irq_gpu_level) g_irq_gpu_rises++;
    g_irq_gpu_level = state ? 1 : 0;
}
void frame_events_record(FrameEventType type, uint32_t detail) { (void)type; (void)detail; }
void timers_set_gate(Timers* timers, int timer_index, bool state) {
    (void)timers; (void)timer_index; (void)state;
}

/* The renderer records what it was told and draws nothing. */
static struct {
    int tris, quads, lines, uploads, readbacks;
    RendererPosition last_pos[4];
    uint16_t area[4];
    int16_t  offset[2];
    uint8_t  texwin[4];
    bool mask_set, mask_test, blank;
} R;

bool renderer_read_vram_rect(Renderer* r, uint16_t* vram, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
    (void)r; (void)vram; (void)x; (void)y; (void)w; (void)h;
    R.readbacks++;
    return true;   /* the CPU copy already holds everything: nothing is drawn */
}
void renderer_push_triangle(Renderer* r, RendererPosition pos[3], RendererColor col[3],
                            RendererTexCoord tex[3], uint16_t clut, uint16_t tpage) {
    (void)r; (void)col; (void)tex; (void)clut; (void)tpage;
    R.tris++; memcpy(R.last_pos, pos, 3 * sizeof *pos);
}
void renderer_push_quad(Renderer* r, RendererPosition pos[4], RendererColor col[4],
                        RendererTexCoord tex[4], uint16_t clut, uint16_t tpage) {
    (void)r; (void)col; (void)tex; (void)clut; (void)tpage;
    R.quads++; memcpy(R.last_pos, pos, 4 * sizeof *pos);
}
void renderer_push_line(Renderer* r, RendererPosition pos[2], RendererColor col[2]) {
    (void)r; (void)col; R.lines++; memcpy(R.last_pos, pos, 2 * sizeof *pos);
}
void renderer_upload_vram_rect(Renderer* r, const uint16_t* d, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
    (void)r; (void)d; (void)x; (void)y; (void)w; (void)h; R.uploads++;
}
void renderer_set_texture_mode(Renderer* r, bool e) { (void)r; (void)e; }
void renderer_set_raw_texture_mode(Renderer* r, bool e) { (void)r; (void)e; }
void renderer_set_screen_scale(Renderer* r, uint16_t w, uint16_t h) { (void)r; (void)w; (void)h; }
void renderer_set_texture_window(Renderer* r, uint8_t mx, uint8_t my, uint8_t ox, uint8_t oy) {
    (void)r; R.texwin[0] = mx; R.texwin[1] = my; R.texwin[2] = ox; R.texwin[3] = oy;
}
void renderer_set_draw_offset(Renderer* r, int16_t x, int16_t y) { (void)r; R.offset[0] = x; R.offset[1] = y; }
void renderer_set_drawing_area(Renderer* r, uint16_t l, uint16_t t, uint16_t rt, uint16_t b) {
    (void)r; R.area[0] = l; R.area[1] = t; R.area[2] = rt; R.area[3] = b;
}
void renderer_set_semi_trans_mode(Renderer* r, bool e, uint8_t m) { (void)r; (void)e; (void)m; }
void renderer_set_dither_mode(Renderer* r, bool e) { (void)r; (void)e; }
void renderer_set_mask_mode(Renderer* r, bool e) { (void)r; R.mask_set = e; }
void renderer_set_mask_test(Renderer* r, bool e) { (void)r; R.mask_test = e; }
void renderer_set_display_region(Renderer* r, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
    (void)r; (void)x; (void)y; (void)w; (void)h;
}
void renderer_set_display_depth24(Renderer* r, bool d) { (void)r; (void)d; }
void renderer_set_display_blank(Renderer* r, bool b) { (void)r; R.blank = b; }

/* --- harness ----------------------------------------------------------- */

static int g_checks = 0, g_fail = 0;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static Gpu g_gpu;
static Interconnect* const g_inter = (Interconnect*)&g_gpu;   /* any non-NULL: only passed through */

static void fresh(void) {
    memset(&g_gpu, 0, sizeof g_gpu);
    memset(&R, 0, sizeof R);
    g_irq_gpu_level = 0; g_irq_gpu_rises = 0;
    gpu_init(&g_gpu, g_inter);
}
static uint32_t gstat(void) { return gpu_read_status(&g_gpu); }
static void gp0(uint32_t w) { gpu_gp0(&g_gpu, w); }
static void gp1(uint32_t w) { gpu_gp1(&g_gpu, w); }
static uint16_t px(unsigned x, unsigned y) { return ((uint16_t*)(void*)g_gpu.vram.data)[y * VRAM_WIDTH + x]; }
static void set_px(unsigned x, unsigned y, uint16_t v) { ((uint16_t*)(void*)g_gpu.vram.data)[y * VRAM_WIDTH + x] = v; }
static uint32_t info(uint32_t index) { gp1(0x10000000u | index); return gpu_read_data(&g_gpu); }

/* --- reset and GP1 ----------------------------------------------------- */

static void test_reset(void) {
    fresh();
    /* :623 "Accordingly, GP1.read becomes 14802000h." */
    CHECK(gstat() == 0x14802000u, "post-init GPUSTAT %08x, want 14802000", gstat());

    /* Dirty everything GP1(00h) is documented to reset (:609-622), then reset. */
    gp0(0xE1000FFFu); gp0(0xE2012345u); gp0(0xE5012345u); gp0(0xE6000003u);
    gp1(0x03000000u); gp1(0x04000002u); gp1(0x0800003Fu); gp0(0x1F000000u);
    set_px(5, 5, 0x1234);
    gp1(0x00000000u);
    CHECK(gstat() == 0x14802000u, "GPUSTAT after GP1(00h) %08x, want 14802000", gstat());
    CHECK(g_irq_gpu_level == 0, "GP1(00h) leaves the IRQ1 line raised (:611 ack irq)");
    CHECK(g_gpu.texture_window_x_mask == 0 && g_gpu.texture_window_y_offset == 0,
          "GP1(00h) keeps the GP0(E2h) texture window");
    CHECK(g_gpu.drawing_x_offset == 0 && g_gpu.drawing_y_offset == 0,
          "GP1(00h) keeps the GP0(E5h) offset");
    CHECK(R.blank, "GP1(00h) must blank the display (:612 display off)");
    CHECK(px(5, 5) == 0x1234, "GP1(00h) must not clear VRAM");
}

static void test_gp1_basic(void) {
    fresh();
    /* GP1(03h) bit 0 -> GPUSTAT.23 (:639-643) */
    gp1(0x03000000u);
    CHECK(!(gstat() & (1u << 23)) && !R.blank, "GP1(03h)=0 must enable the display");
    gp1(0x03000001u);
    CHECK((gstat() & (1u << 23)) && R.blank, "GP1(03h)=1 must disable the display");

    /* GP1(04h) bits 0-1 -> GPUSTAT.29-30, and bit 25 per direction (:649-661, :880-884) */
    gp1(0x04000000u);
    CHECK(((gstat() >> 29) & 3) == 0 && !(gstat() & (1u << 25)), "GP1(04h)=0: DMD 0 and DREQ 0");
    gp1(0x04000001u);
    CHECK(((gstat() >> 29) & 3) == 1, "GP1(04h)=1: DMD %u", (gstat() >> 29) & 3);
    CHECK(gstat() & (1u << 25), "DMD 1: DREQ = FIFO not full = 1 for an idle GPU");
    gp1(0x04000002u);
    CHECK(((gstat() >> 29) & 3) == 2 && ((gstat() >> 25) & 1) == ((gstat() >> 28) & 1),
          "DMD 2: DREQ must equal GPUSTAT.28");
    gp1(0x04000003u);
    CHECK(((gstat() >> 29) & 3) == 3 && !(gstat() & (1u << 25)) && !(gstat() & (1u << 27)),
          "DMD 3 with no VRAM->CPU read pending: DREQ and bit 27 must be 0");

    /* GP1(40h..FFh) mirror GP1(00h..3Fh) */
    gp1(0x43000000u);
    CHECK(!(gstat() & (1u << 23)), "GP1(43h) must act as GP1(03h)");
    gp1(0xC3000001u);
    CHECK(gstat() & (1u << 23), "GP1(C3h) must act as GP1(03h)");
}

static void test_gp1_display_mode(void) {
    fresh();
    struct { uint32_t v, want; } t[] = {
        /* bits 0-1 HDS -> 17-18, 2 VDS -> 19, 3 NPB -> 20, 4 LBS -> 21,
         * 5 IRS -> 22, 6 HDS2 -> 16 (:745-752, :902-908) */
        { 0x01, 1u << 17 }, { 0x02, 2u << 17 }, { 0x03, 3u << 17 },
        { 0x04, 1u << 19 }, { 0x08, 1u << 20 }, { 0x10, 1u << 21 },
        { 0x20, 1u << 22 }, { 0x40, 1u << 16 },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        gp1(0x08000000u | t[i].v);
        CHECK((gstat() & 0x007F0000u) == t[i].want, "GP1(08h)=%02x: GPUSTAT.16-22 %06x, want %06x",
              t[i].v, gstat() & 0x007F0000u, t[i].want);
    }
    /* :897 "Interlace Field (or, always 1 when GP1(08h).5=0)" */
    gp1(0x08000000u);
    g_gpu.field = Bottom;
    CHECK(gstat() & (1u << 13), "GPUSTAT.13 must read 1 with interlace off, whatever the field");
    gp1(0x08000020u);
    CHECK(!(gstat() & (1u << 13)), "GPUSTAT.13 must follow the field with interlace on");
    /* display depth and mode bits do not touch the drawing bits */
    CHECK((gstat() & 0x7FFu) == 0, "GP1(08h) changed GPUSTAT.0-10");
}

static void test_gp1_info(void) {
    fresh();
    gp0(0xE2000000u | (3u << 0) | (5u << 5) | (7u << 10) | (9u << 15));
    gp0(0xE3000000u | 17u | (33u << 10));
    gp0(0xE4000000u | 300u | (200u << 10));
    gp0(0xE5000000u | (0x7FFu & (uint32_t)-5) | ((0x7FFu & 100u) << 11));

    /* :785-791, v2 column */
    CHECK(info(2) == (3u | 5u << 5 | 7u << 10 | 9u << 15), "index 2 texture window %08x", info(2));
    CHECK(info(3) == (17u | 33u << 10), "index 3 draw area TL %08x", info(3));
    CHECK(info(4) == (300u | 200u << 10), "index 4 draw area BR %08x", info(4));
    CHECK(info(5) == ((0x7FFu & (uint32_t)-5) | (100u << 11)), "index 5 draw offset %08x", info(5));
    CHECK(info(7) == 2, "index 7 GPU version %u, want 2 (v2)", info(7));
    CHECK(info(8) == 0, "index 8 must return 00000000h");

    /* "Returns Nothing (old value in GP0.read remains unchanged)" for 0,1,6,9-F */
    (void)info(4);
    const uint32_t keep = gpu_read_data(&g_gpu);
    static const uint32_t nothing[] = { 0, 1, 6, 9, 0xA, 0xF };
    for (unsigned i = 0; i < sizeof nothing / sizeof nothing[0]; i++)
        CHECK(info(nothing[i]) == keep, "index %u must leave the latch, got %08x", nothing[i], info(nothing[i]));
    /* "10h-FFFFFFh = Mirrors of 00h..0Fh" */
    CHECK(info(0x12) == info(2) && info(0xFFFFF7) == 2, "indices above 0Fh must mirror 00h..0Fh");
    /* GP1(11h..1Fh) mirror GP1(10h) */
    gp1(0x1F000007u);
    CHECK(gpu_read_data(&g_gpu) == 2, "GP1(1Fh) must act as GP1(10h)");
    /* "the same/latched value can be read multiple times, but, the latch isn't
     * automatically updated when changing GP0 registers" */
    (void)info(3);
    gp0(0xE3000000u | 1u);
    CHECK(gpu_read_data(&g_gpu) == (17u | 33u << 10) && gpu_read_data(&g_gpu) == (17u | 33u << 10),
          "latch must hold its value across reads and GP0 writes");
}

/* --- GP0 attributes ---------------------------------------------------- */

static void test_e1_e6(void) {
    fresh();
    /* E1 bits 0-10 -> GPUSTAT 0-10 (:378-385, :856-866) */
    for (uint32_t b = 0; b <= 10; b++) {
        gp0(0xE1000000u | (1u << b));
        uint32_t want = 1u << b;
        CHECK((gstat() & 0x87FFu) == want, "E1 bit %u -> GPUSTAT %04x, want %04x", b, gstat() & 0x87FFu, want);
    }
    /* bit 11 -> GPUSTAT.15 (:386, :899) */
    gp0(0xE1000800u);
    CHECK((gstat() & 0x87FFu) == 0x8000u, "E1 bit 11 must land in GPUSTAT.15, got %04x", gstat() & 0x87FFu);
    gp0(0xE1000000u);
    /* :396 "Texture page colors setting 3 (reserved) is same as setting 2" */
    gp0(0xE1000080u);           /* 8 bit */
    gp0(0xE1000180u);           /* reserved */
    CHECK(g_gpu.texture_depth == T15Bit, "E1 depth 3 must behave as 15 bit, texture_depth=%d",
          (int)g_gpu.texture_depth);
    /* E1 leaves GP1-owned bits alone */
    gp1(0x03000000u);
    gp0(0xE10007FFu);
    CHECK(!(gstat() & (1u << 23)), "GP0(E1h) touched GPUSTAT.23");

    /* E2 (:407-414) reaches the renderer field by field */
    gp0(0xE2000000u | 0x1Fu | (0x01u << 5) | (0x10u << 10) | (0x0Au << 15));
    CHECK(R.texwin[0] == 0x1F && R.texwin[1] == 0x01 && R.texwin[2] == 0x10 && R.texwin[3] == 0x0A,
          "E2 fields %02x %02x %02x %02x", R.texwin[0], R.texwin[1], R.texwin[2], R.texwin[3]);

    /* E3/E4 (:438-445) */
    gp0(0xE3000000u | 1023u | (511u << 10));
    gp0(0xE4000000u | 64u | (32u << 10));
    CHECK(R.area[0] == 1023 && R.area[1] == 511 && R.area[2] == 64 && R.area[3] == 32,
          "E3/E4 area %u,%u %u,%u", R.area[0], R.area[1], R.area[2], R.area[3]);

    /* E5: 11-bit signed X and Y (:451-453) */
    gp0(0xE5000000u | 0x400u | (0x3FFu << 11));
    CHECK(R.offset[0] == -1024 && R.offset[1] == 1023, "E5 (-1024,1023) gave (%d,%d)", R.offset[0], R.offset[1]);
    gp0(0xE5000000u | 0x7FFu | (0x7FFu << 11));
    CHECK(R.offset[0] == -1 && R.offset[1] == -1, "E5 (-1,-1) gave (%d,%d)", R.offset[0], R.offset[1]);

    /* E6 -> GPUSTAT.11-12 (:464-465, :867-868) */
    gp0(0xE6000001u);
    CHECK(((gstat() >> 11) & 3) == 1 && R.mask_set && !R.mask_test, "E6=1");
    gp0(0xE6000002u);
    CHECK(((gstat() >> 11) & 3) == 2 && !R.mask_set && R.mask_test, "E6=2");
    gp0(0xE6000003u);
    CHECK(((gstat() >> 11) & 3) == 3, "E6=3");
}

static void test_irq(void) {
    fresh();
    /* GP0(1Fh) -> GPUSTAT.24 and IRQ1 (:567-571, :875) */
    gp0(0x1F000000u);
    CHECK((gstat() & (1u << 24)) && g_irq_gpu_level && g_irq_gpu_rises == 1, "GP0(1Fh) must raise IRQ1");
    gp0(0x1F000000u);
    CHECK(g_irq_gpu_rises == 1, "a second GP0(1Fh) before the ack must not make a new edge");
    gp1(0x02000000u);
    CHECK(!(gstat() & (1u << 24)) && !g_irq_gpu_level, "GP1(02h) must clear GPUSTAT.24 and the line");
    gp0(0x1F000000u);
    CHECK(g_irq_gpu_rises == 2, "after the ack the next GP0(1Fh) must make a new edge");
}

/* Every render command must consume exactly its documented number of words:
 * a wrong count either eats the next command or runs its parameters as
 * commands. Each one is followed by GP0(E6h)=3, which must land. */
static void test_command_lengths(void) {
    static const struct { uint8_t op; int words; } t[] = {
        { 0x20, 4 }, { 0x22, 4 }, { 0x24, 7 }, { 0x25, 7 }, { 0x26, 7 }, { 0x27, 7 },
        { 0x28, 5 }, { 0x2A, 5 }, { 0x2C, 9 }, { 0x2D, 9 }, { 0x2E, 9 }, { 0x2F, 9 },
        { 0x30, 6 }, { 0x32, 6 }, { 0x34, 9 }, { 0x36, 9 }, { 0x38, 8 }, { 0x3A, 8 },
        { 0x3C, 12 }, { 0x3E, 12 },
        { 0x40, 3 }, { 0x42, 3 }, { 0x50, 4 }, { 0x52, 4 },
        /* undecoded line bits 24/26 (:226-229) */
        { 0x44, 3 }, { 0x41, 3 }, { 0x55, 4 },
        { 0x60, 3 }, { 0x62, 3 }, { 0x64, 4 }, { 0x65, 4 }, { 0x66, 4 }, { 0x67, 4 },
        { 0x68, 2 }, { 0x6A, 2 }, { 0x6C, 3 }, { 0x6D, 3 }, { 0x70, 2 }, { 0x74, 3 },
        { 0x78, 2 }, { 0x7C, 3 }, { 0x7F, 3 },
        { 0x02, 3 }, { 0x80, 4 }, { 0x9F, 4 },
        /* NOP mirrors take one word (:581-597) */
        { 0x00, 1 }, { 0x04, 1 }, { 0x1E, 1 }, { 0xE0, 1 }, { 0xE7, 1 }, { 0xEF, 1 },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        fresh();
        gp0((uint32_t)t[i].op << 24);
        for (int k = 1; k < t[i].words; k++) gp0(0x00010001u);   /* 1x1 sizes, tiny coords */
        gp0(0xE6000003u);
        CHECK(((gstat() >> 11) & 3) == 3, "GP0(%02Xh) did not take exactly %d words", t[i].op, t[i].words);
    }
    /* Polylines run until a word matching 5xxx5xxxh (:238-247) */
    fresh();
    gp0(0x48000000u); gp0(0x00000000u); gp0(0x00100010u); gp0(0x00200010u);
    gp0(0x55555555u);
    gp0(0xE6000003u);
    CHECK(((gstat() >> 11) & 3) == 3 && R.lines == 2, "mono polyline: %d segments, E6 %s",
          R.lines, ((gstat() >> 11) & 3) == 3 ? "applied" : "lost");
    fresh();
    gp0(0x58000000u); gp0(0x00000000u); gp0(0x00FF0000u); gp0(0x00100010u);
    gp0(0x0000FF00u); gp0(0x00200010u);
    gp0(0x50005000u);
    gp0(0xE6000003u);
    CHECK(((gstat() >> 11) & 3) == 3 && R.lines == 2, "shaded polyline: %d segments", R.lines);
}

static void test_tpage_attribute(void) {
    fresh();
    gp0(0xE1000600u);   /* dither + draw-to-display, only settable here (:389-392) */
    /* Textured quad 2Ch: colour, then (vertex, clut|uv) (vertex, tpage|uv) ... */
    const uint32_t tpage = 0x5u | (1u << 4) | (2u << 5) | (1u << 7);   /* x=5 y=1 abr=2 8bit */
    gp0(0x2C808080u);
    gp0(0x00000000u); gp0(0x00000000u);
    gp0(0x00000010u); gp0(tpage << 16);
    gp0(0x00100000u); gp0(0x00000000u);
    gp0(0x00100010u); gp0(0x00000000u);
    CHECK(R.quads == 1, "textured quad not pushed");
    CHECK((gstat() & 0x1FFu) == tpage, "tpage attribute -> GPUSTAT.0-8 %03x, want %03x", gstat() & 0x1FFu, tpage);
    CHECK((gstat() & 0x600u) == 0x600u, "tpage attribute must not touch GPUSTAT.9-10");
    /* rectangles have no tpage attribute: they use GP0(E1h) (:390-392) */
    gp0(0xE1000000u);
    gp0(0x64808080u); gp0(0x00000000u); gp0(0x7FFF0000u | tpage); gp0(0x00100010u);
    CHECK((gstat() & 0x1FFu) == 0, "a textured rectangle changed the texture page");
}

/* --- VRAM transfers ---------------------------------------------------- */

static void test_fill(void) {
    fresh();
    /* :109-113: 24 -> 15 bit by dropping the low 3 bits, mask bit 0 */
    gp0(0xE6000003u);          /* :114-115 fill ignores both mask settings */
    set_px(16, 2, 0x8000);     /* protected pixel */
    gp0(0x02000000u | 0xF8u | (0x80u << 8) | (0x0Fu << 16));
    gp0((2u << 16) | 16u);
    gp0((1u << 16) | 16u);
    const uint16_t want = (uint16_t)(0x1F | (0x10 << 5) | (0x01 << 10));
    CHECK(px(16, 2) == want && px(31, 2) == want, "fill colour %04x / %04x, want %04x", px(16, 2), px(31, 2), want);
    CHECK(px(32, 2) == 0 && px(16, 3) == 0, "fill went past its rectangle");

    /* :526-529 Xpos AND 3F0h, Xsiz rounded up to 16 */
    fresh();
    gp0(0x02FFFFFFu); gp0((10u << 16) | 0x2Fu); gp0((1u << 16) | 0x11u);
    CHECK(px(0x20, 10) == 0x7FFF && px(0x3F, 10) == 0x7FFF && px(0x40, 10) == 0 && px(0x1F, 10) == 0,
          "fill X masking/rounding: x=20h..3Fh expected");
    /* Ysiz=512 masks to 0: no fill (:535-537); Xsiz=400h is 0 (:532) */
    fresh();
    gp0(0x02FFFFFFu); gp0(0); gp0((512u << 16) | 16u);
    CHECK(px(0, 0) == 0, "Ysiz=512 must not fill");
    gp0(0x02FFFFFFu); gp0(0); gp0((1u << 16) | 0x400u);
    CHECK(px(0, 0) == 0, "Xsiz=400h must not fill");
    gp0(0x02FFFFFFu); gp0(0); gp0((1u << 16) | 0x3F1u);
    CHECK(px(0, 0) == 0x7FFF && px(1023, 0) == 0x7FFF, "Xsiz=3F1h must fill 400h halfwords");
    /* wrap with no carry (:559-563); absolute coordinates, no offset (:549-551) */
    fresh();
    gp0(0xE5000000u | 100u | (100u << 11));
    gp0(0x02FFFFFFu); gp0((511u << 16) | 1008u); gp0((2u << 16) | 32u);
    CHECK(px(1008, 511) == 0x7FFF && px(1023, 511) == 0x7FFF && px(0, 511) == 0x7FFF &&
          px(15, 511) == 0x7FFF && px(1008, 0) == 0x7FFF && px(15, 0) == 0x7FFF,
          "fill must wrap in X and Y");
    CHECK(px(16, 511) == 0 && px(1007, 511) == 0 && px(1108 & 1023, 100) == 0, "fill wrapped too far or used the offset");
}

static void test_upload_readback(void) {
    fresh();
    /* A0h..BFh all decode as CPU->VRAM (:489-491) */
    gp0(0xB3000000u); gp0((7u << 16) | 1021u); gp0((2u << 16) | 5u);
    /* 10 halfwords = 5 words, row-major, wrapping at column 1023 */
    for (uint32_t i = 0; i < 5; i++) gp0((0x1000u + 2 * i) | ((0x1001u + 2 * i) << 16));
    CHECK(px(1021, 7) == 0x1000 && px(1023, 7) == 0x1002 && px(0, 7) == 0x1003 && px(1, 7) == 0x1004,
          "upload row 0 / X wrap: %04x %04x %04x %04x", px(1021, 7), px(1023, 7), px(0, 7), px(1, 7));
    CHECK(px(1021, 8) == 0x1005 && px(1, 8) == 0x1009, "upload row 1");
    CHECK(R.uploads >= 1, "a completed upload must reach the renderer");
    gp0(0xE6000003u);
    CHECK(((gstat() >> 11) & 3) == 3, "after the upload GP0 must be back in command mode");

    /* C0h..DFh read back the same rectangle (:513-522); bit 27 while pending */
    gp0(0xC0000000u | 0x1234u); gp0((7u << 16) | 1021u); gp0((2u << 16) | 5u);
    CHECK(gstat() & (1u << 27), "GPUSTAT.27 must be set while a VRAM->CPU read is pending");
    gp1(0x04000003u);
    CHECK(gstat() & (1u << 25), "DMD 3: DREQ must follow GPUSTAT.27");
    uint32_t w0 = gpu_read_data(&g_gpu), w1 = gpu_read_data(&g_gpu), w2 = gpu_read_data(&g_gpu),
             w3 = gpu_read_data(&g_gpu), w4 = gpu_read_data(&g_gpu);
    CHECK(w0 == 0x10011000u && w1 == 0x10031002u && w2 == 0x10051004u && w3 == 0x10071006u && w4 == 0x10091008u,
          "readback %08x %08x %08x %08x %08x", w0, w1, w2, w3, w4);
    CHECK(!(gstat() & (1u << 27)), "GPUSTAT.27 must clear once every word is read");
    CHECK(gpu_read_data(&g_gpu) == w4, "GPUREAD keeps its last word after the transfer");

    /* odd pixel count: the last word carries one pixel plus padding (:509-511, :520-522) */
    gp0(0xC0000000u); gp0((7u << 16) | 1021u); gp0((1u << 16) | 3u);
    (void)gpu_read_data(&g_gpu);
    CHECK((gpu_read_data(&g_gpu) & 0xFFFF) == 0x1002 && !(gstat() & (1u << 27)),
          "3-pixel read must take exactly 2 words");

    /* Mask applies to CPU->VRAM (:474-476) */
    fresh();
    set_px(0, 0, 0x8001);
    gp0(0xE6000002u);
    gp0(0xA0000000u); gp0(0); gp0((1u << 16) | 2u); gp0(0x22221111u);
    CHECK(px(0, 0) == 0x8001 && px(1, 0) == 0x2222, "E6.1: upload must skip masked pixels (%04x %04x)", px(0, 0), px(1, 0));
    gp0(0xE6000001u);
    gp0(0xA0000000u); gp0(0); gp0((1u << 16) | 2u); gp0(0x00030004u);
    CHECK(px(0, 0) == 0x8004 && px(1, 0) == 0x8003, "E6.0: upload must set bit 15 (%04x %04x)", px(0, 0), px(1, 0));

    /* GP1(01h) abandons an upload in progress; the next word is a command */
    fresh();
    gp0(0xA0000000u); gp0(0); gp0((4u << 16) | 4u); gp0(0x00010001u);
    gp1(0x01000000u);
    gp0(0xE6000003u);
    CHECK(((gstat() >> 11) & 3) == 3 && px(0, 0) == 1, "GP1(01h) must abort the upload and keep what arrived");
}

static void test_copy(void) {
    fresh();
    for (unsigned i = 0; i < 4; i++) set_px(10 + i, 20, (uint16_t)(0x100 + i));
    /* 80h..9Fh decode as VRAM->VRAM (:489-491, :493-499) */
    gp0(0x9A000000u); gp0((20u << 16) | 10u); gp0((21u << 16) | 12u); gp0((1u << 16) | 4u);
    CHECK(px(12, 21) == 0x100 && px(15, 21) == 0x103, "copy result %04x..%04x", px(12, 21), px(15, 21));
    /* overlapping copy to the right must not smear */
    gp0(0x80000000u); gp0((20u << 16) | 10u); gp0((20u << 16) | 11u); gp0((1u << 16) | 4u);
    CHECK(px(11, 20) == 0x100 && px(12, 20) == 0x101 && px(14, 20) == 0x103,
          "overlapping copy smeared: %04x %04x %04x", px(11, 20), px(12, 20), px(14, 20));
    /* mask: E6.0 sets bit 15, E6.1 protects the destination (:499) */
    fresh();
    set_px(0, 0, 0x0005); set_px(1, 0, 0x8000);
    gp0(0xE6000003u);
    gp0(0x80000000u); gp0(0); gp0(1u); gp0((1u << 16) | 1u);
    CHECK(px(1, 0) == 0x8000, "E6.1: copy must not overwrite a masked pixel");
    set_px(1, 0, 0);
    gp0(0x80000000u); gp0(0); gp0(1u); gp0((1u << 16) | 1u);
    CHECK(px(1, 0) == 0x8005, "E6.0: copy must set bit 15, got %04x", px(1, 0));
    /* Size masking: Xsiz=((Xsiz-1) AND 3FFh)+1 (:541-547): 401h -> 1 */
    fresh();
    set_px(0, 0, 0x0042); set_px(1, 0, 0x0043);
    gp0(0x80000000u); gp0(0); gp0(100u << 16); gp0((1u << 16) | 0x401u);
    CHECK(px(0, 100) == 0x0042 && px(1, 100) == 0, "copy width 401h must copy 1 halfword");
    /* wrap with no carry (:559-563) */
    fresh();
    set_px(1023, 511, 0x0777); set_px(0, 511, 0x0778); set_px(1023, 0, 0x0779);
    gp0(0x80000000u); gp0((511u << 16) | 1023u); gp0((300u << 16) | 500u); gp0((2u << 16) | 2u);
    CHECK(px(500, 300) == 0x0777 && px(501, 300) == 0x0778 && px(500, 301) == 0x0779,
          "copy source wrap: %04x %04x %04x", px(500, 300), px(501, 300), px(500, 301));
}

/* Drawing offset applies to vertices (:449-455). */
static void test_vertices(void) {
    fresh();
    gp0(0xE5000000u | 10u | (20u << 11));
    gp0(0x20FFFFFFu); gp0(0x00010001u); gp0(0x00050001u); gp0(0x00010005u);
    CHECK(R.tris == 1, "mono triangle not pushed");
    CHECK(R.last_pos[0].x == 1 && R.last_pos[0].y == 1 && R.offset[0] == 10 && R.offset[1] == 20,
          "vertex (%d,%d) offset (%d,%d)", R.last_pos[0].x, R.last_pos[0].y, R.offset[0], R.offset[1]);
    /* :329-332 vertices are signed 11-bit: -1 is FFFFh in the low half */
    gp0(0x20FFFFFFu); gp0(0xFFFFFFFFu); gp0(0x00050001u); gp0(0x00010005u);
    CHECK(R.last_pos[0].x == -1 && R.last_pos[0].y == -1, "negative vertex read as (%d,%d)",
          R.last_pos[0].x, R.last_pos[0].y);
}

int main(void) {
    test_reset();
    test_gp1_basic();
    test_gp1_display_mode();
    test_gp1_info();
    test_e1_e6();
    test_irq();
    test_command_lengths();
    test_tpage_attribute();
    test_fill();
    test_upload_readback();
    test_copy();
    test_vertices();
    printf("gpu_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
