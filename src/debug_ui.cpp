/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#ifndef ZS1_NO_GL
#include "imgui_impl_opengl3.h"
#endif
#include "imgui_internal.h"
#include "debug_ui.h"
#include "log.h"
#include "android_host.h"
#include "android_ui.h"
#include <vector>
#include <string>
#include <mutex>
#include <atomic>
#include <map>
#include <deque>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cfloat>
#include <ctime>
#include <algorithm>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
#include "cpu.h"
#include "interconnect.h"
#include "renderer.h"
#include "gpu_backend.h"
#include "debugger.h"
#include "spu.h"
#include "lua_debug.h"
#include "frame_events.h"
#include "controller.h"
#include "host_info.h"
#include "mdec.h"
#include "savestate.h"
#include "platform.h"
#include "bios.h"
}

static bool g_disasm_follow_pc = true;
static bool g_step_pending     = false;
static bool g_show_controller_mapping = false;

extern "C" const char* disassemble_mips(uint32_t instruction, uint32_t pc);

// ---------------------------------------------------------------------------
// Visual identity — the design tokens from docs/ui/ui_direction.html.
// The two accents ENCODE the data path: cyan is the video chain
// (CD → MDEC → DMA → VRAM), rose is the audio chain (XA → SPU → device).
// Severity (ok/warn/crit) is separate and reserved — never decoration.
// ---------------------------------------------------------------------------

#define COL(r,g,b)  ImVec4((r)/255.0f, (g)/255.0f, (b)/255.0f, 1.0f)
#define COLA(r,g,b,a) ImVec4((r)/255.0f, (g)/255.0f, (b)/255.0f, (a))

static ImVec4 ZS_GROUND    = COL(0x0A, 0x0D, 0x14);   // Deep Obsidian
static ImVec4 ZS_PANEL     = COL(0x13, 0x19, 0x26);   // Sleek Translucent Slate
static ImVec4 ZS_PANEL2    = COL(0x1A, 0x23, 0x34);   // Cyber Slate
static ImVec4 ZS_LINE      = COL(0x28, 0x36, 0x4F);   // High-contrast neon slate border
static ImVec4 ZS_LINE_SOFT = COL(0x1E, 0x28, 0x3C);
static ImVec4 ZS_TEXT      = COL(0xF1, 0xF5, 0xF9);   // Ultra-crisp White
static ImVec4 ZS_MUTED     = COL(0x94, 0xA3, 0xB8);   // Cool slate gray
static ImVec4 ZS_FAINT     = COL(0x64, 0x74, 0x8B);
static ImVec4 ZS_DATA      = COL(0x00, 0xF0, 0xFF);   // Neon Cyan
static ImVec4 ZS_AUDIO     = COL(0xFF, 0x2E, 0x7E);   // Neon Rose
/* Severity and the colour of text on an accent fill belong to the theme too: the
 * values that read on a dark ground (amber #F59E0B) fail on a white one (2.1:1). */
static ImVec4 ZS_OK        = COL(0x10, 0xB9, 0x81);   // Emerald Green
static ImVec4 ZS_WARN      = COL(0xF5, 0x9E, 0x0B);   // Amber Gold
static ImVec4 ZS_CRIT      = COL(0xEF, 0x44, 0x44);   // Vibrant Red
static ImVec4 ZS_ON_ACCENT = COL(0x0A, 0x0D, 0x14);   // text drawn on a ZS_DATA fill
static bool   g_theme_light = false;
static ImVec4 ZS_RAIL_BG   = COL(0x0F, 0x14, 0x20);
static ImVec4 ZS_DOCK_BG   = COL(0x0D, 0x11, 0x1C);
static ImVec4 ZS_MODE_ON   = COL(0x1E, 0x2A, 0x3E);

/* Which of the two shells owns the window this frame. Declared up here because
 * debug_ui_init picks it from ZS1_UI before the shell's own code appears. */
enum ZsShell { SHELL_GAMEPLAY = 0, SHELL_DEBUG = 1 };
static int g_shell = SHELL_GAMEPLAY;

/* Which backend the UI was brought up against. Decides which ImGui renderer
 * half this file owns and which one the graphics backend owns. */
static int s_gfx_backend = GFX_BACKEND_GL33;

/* Faces and the display scale, set once in debug_ui_init. The panels reach for
 * these rather than Fonts[0]: a "monospace" log window that pushes the
 * proportional face is not monospaced, which is what the log dock did. */
static ImFont* g_font_ui   = nullptr;
static ImFont* g_font_mono = nullptr;
static ImFont* g_font_h1   = nullptr;
static float   g_ui_scale  = 1.0f;

/* The UI profile (android_ui.h), read at init and refreshed every frame for the
 * safe area. On a touch screen (`g_touch`, the Android app) the interface
 * follows Material 3 as a Pixel draws it: the Pixel theme, tonal surfaces with
 * no outlines, fully rounded buttons, 48 dp targets, lists that scroll by
 * dragging, no keyboard hints, the content kept out of the camera cutout and
 * the system bars, and one workspace panel at a time. The desktop's profile is
 * all zeros and none of it applies there. */
static bool        g_touch = false;
static float       g_safe[4] = { 0.0f, 0.0f, 0.0f, 0.0f };   /* left, top, right, bottom, fractions */
static const char* g_default_theme = nullptr;

static void ui_profile_refresh(void) {
    UiProfile p;
    android_ui_profile(&p);
    g_touch = p.touch;
    for (int i = 0; i < 4; i++) g_safe[i] = p.safe[i];
    g_default_theme = p.default_theme;
}

/* The part of the main viewport the safe area leaves, in screen units. */
static void safe_work_rect(ImVec2* p0, ImVec2* p1) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    *p0 = ImVec2(vp->WorkPos.x + vp->WorkSize.x * g_safe[0], vp->WorkPos.y + vp->WorkSize.y * g_safe[1]);
    *p1 = ImVec2(vp->WorkPos.x + vp->WorkSize.x * (1.0f - g_safe[2]),
                 vp->WorkPos.y + vp->WorkSize.y * (1.0f - g_safe[3]));
}

/* --- themes ---------------------------------------------------------------
 *
 * A theme is the thirteen neutral and accent tokens above, plus the three
 * severity colours (ok, warn, crit) and the colour of text drawn on an accent
 * fill. Severity is in the theme because the values that read on a dark ground
 * (amber #F59E0B) do not read on a white one. The four PlayStation-logo hues are
 * not part of it: they identify the view modes. The ImGui style colours are
 * derived from the tokens (zs_mix), so a theme is a handful of numbers, not a
 * second style sheet. */
struct ZsTheme {
    const char* name;
    const char* blurb;
    ImVec4 ground, panel, panel2, line, line_soft, text, muted, faint, data, audio, rail_bg, dock_bg, mode_on;
    ImVec4 ok, warn, crit, on_accent;
    bool   light;
};

static const ZsTheme g_themes[] = {
    { "Ambient", "graphite with a soft blue accent - the default",
      COL(0x0B,0x0D,0x12), COL(0x13,0x16,0x1D), COL(0x1A,0x1E,0x28), COL(0x2A,0x30,0x3E), COL(0x1D,0x21,0x2B),
      COL(0xEE,0xF1,0xF6), COL(0xA3,0xAC,0xBD), COL(0x87,0x91,0xA5), COL(0x7C,0x9D,0xFF), COL(0xFF,0x7B,0xC0),
      COL(0x0F,0x12,0x18), COL(0x0E,0x10,0x16), COL(0x22,0x28,0x36),
      COL(0x3D,0xD5,0x98), COL(0xF5,0xB5,0x44), COL(0xFF,0x6B,0x7A), COL(0x0B,0x0D,0x12), false },
    { "Ambient Light", "the same system on a pale ground",
      COL(0xF2,0xF3,0xF7), COL(0xFF,0xFF,0xFF), COL(0xF6,0xF7,0xFA), COL(0xD3,0xD7,0xE0), COL(0xE4,0xE7,0xEE),
      COL(0x12,0x15,0x1D), COL(0x4F,0x58,0x6B), COL(0x6B,0x74,0x88), COL(0x2F,0x5B,0xFF), COL(0xD6,0x33,0x8A),
      COL(0xFF,0xFF,0xFF), COL(0xEC,0xEE,0xF3), COL(0xE4,0xE9,0xFB),
      COL(0x0B,0x8F,0x63), COL(0xA8,0x66,0x0A), COL(0xC4,0x2B,0x3D), COL(0xFF,0xFF,0xFF), true },
    { "Neon", "cyan and rose on obsidian - the original",
      COL(0x0A,0x0D,0x14), COL(0x13,0x19,0x26), COL(0x1A,0x23,0x34), COL(0x28,0x36,0x4F), COL(0x1E,0x28,0x3C),
      COL(0xF1,0xF5,0xF9), COL(0x94,0xA3,0xB8), COL(0x64,0x74,0x8B), COL(0x00,0xF0,0xFF), COL(0xFF,0x2E,0x7E),
      COL(0x0F,0x14,0x20), COL(0x0D,0x11,0x1C), COL(0x1E,0x2A,0x3E),
      COL(0x10,0xB9,0x81), COL(0xF5,0x9E,0x0B), COL(0xEF,0x44,0x44), COL(0x0A,0x0D,0x14), false },
    { "Amber", "the Sony boot diamond: warm gold on brown-black",
      COL(0x0E,0x0A,0x07), COL(0x1B,0x14,0x0E), COL(0x26,0x1C,0x13), COL(0x4A,0x36,0x20), COL(0x33,0x25,0x16),
      COL(0xF7,0xEC,0xDC), COL(0xB3,0x9A,0x7A), COL(0x7D,0x68,0x50), COL(0xFF,0xB0,0x20), COL(0xFF,0x5A,0x3C),
      COL(0x14,0x0F,0x0A), COL(0x11,0x0C,0x08), COL(0x2C,0x20,0x14),
      COL(0x10,0xB9,0x81), COL(0xF5,0x9E,0x0B), COL(0xEF,0x44,0x44), COL(0x0A,0x0D,0x14), false },
    { "Terminal", "phosphor green, for long debugging sessions",
      COL(0x06,0x0C,0x08), COL(0x0D,0x17,0x11), COL(0x13,0x21,0x18), COL(0x24,0x40,0x2F), COL(0x19,0x2D,0x21),
      COL(0xE4,0xF6,0xE9), COL(0x8F,0xB5,0x9B), COL(0x5E,0x7F,0x6B), COL(0x39,0xFF,0x88), COL(0xFF,0xB4,0x54),
      COL(0x0A,0x12,0x0D), COL(0x08,0x0F,0x0B), COL(0x1A,0x2E,0x22),
      COL(0x10,0xB9,0x81), COL(0xF5,0x9E,0x0B), COL(0xEF,0x44,0x44), COL(0x0A,0x0D,0x14), false },
    { "Violet", "soft indigo with a lilac accent",
      COL(0x0C,0x0A,0x14), COL(0x16,0x13,0x25), COL(0x1F,0x1A,0x33), COL(0x3A,0x31,0x59), COL(0x28,0x22,0x40),
      COL(0xF1,0xEE,0xFA), COL(0xA5,0x9D,0xC4), COL(0x71,0x69,0x8F), COL(0xB7,0x9C,0xFF), COL(0xFF,0x6F,0xB5),
      COL(0x11,0x0E,0x1C), COL(0x0E,0x0C,0x18), COL(0x26,0x20,0x3D),
      COL(0x10,0xB9,0x81), COL(0xF5,0x9E,0x0B), COL(0xEF,0x44,0x44), COL(0x0A,0x0D,0x14), false },
    { "Graphite", "neutral grey, almost no colour of its own",
      COL(0x0B,0x0B,0x0D), COL(0x17,0x17,0x1B), COL(0x20,0x20,0x26), COL(0x38,0x38,0x42), COL(0x27,0x27,0x2F),
      COL(0xF2,0xF2,0xF4), COL(0xA0,0xA0,0xAC), COL(0x6E,0x6E,0x7A), COL(0x7D,0xD3,0xFC), COL(0xF4,0x72,0xB6),
      COL(0x12,0x12,0x16), COL(0x0F,0x0F,0x12), COL(0x2A,0x2A,0x32),
      COL(0x10,0xB9,0x81), COL(0xF5,0x9E,0x0B), COL(0xEF,0x44,0x44), COL(0x0A,0x0D,0x14), false },
    /* Material 3's dark and light baselines in the Google blue a Pixel uses
     * (surface, the surface containers, outline and outline-variant,
     * on-surface and on-surface-variant, primary, tertiary, error). The
     * default on Android; selectable everywhere. */
    { "Pixel", "Material You, dark - the Android default",
      COL(0x13,0x13,0x14), COL(0x1E,0x1F,0x20), COL(0x28,0x2A,0x2C), COL(0x44,0x47,0x46), COL(0x33,0x35,0x37),
      COL(0xE3,0xE3,0xE3), COL(0xC4,0xC7,0xC5), COL(0x8E,0x91,0x8F), COL(0xA8,0xC7,0xFA), COL(0xF7,0xB6,0xD2),
      COL(0x1B,0x1C,0x1D), COL(0x0E,0x0E,0x0F), COL(0x00,0x4A,0x77),
      COL(0x6D,0xD5,0x8C), COL(0xFD,0xD6,0x63), COL(0xF2,0xB8,0xB5), COL(0x06,0x2E,0x6F), false },
    { "Pixel Light", "Material You, light",
      COL(0xF8,0xFA,0xFD), COL(0xFF,0xFF,0xFF), COL(0xE9,0xEE,0xF6), COL(0xC4,0xC7,0xC5), COL(0xDD,0xE3,0xEA),
      COL(0x1F,0x1F,0x1F), COL(0x44,0x47,0x46), COL(0x74,0x77,0x75), COL(0x0B,0x57,0xD0), COL(0xA8,0x32,0x6F),
      COL(0xFF,0xFF,0xFF), COL(0xF0,0xF4,0xF9), COL(0xC2,0xE7,0xFF),
      COL(0x14,0x6C,0x2E), COL(0x99,0x5F,0x00), COL(0xB3,0x26,0x1E), COL(0xFF,0xFF,0xFF), true },
};
static const int ZS_THEME_COUNT = (int)(sizeof(g_themes) / sizeof(g_themes[0]));
static int g_theme = 0;

static ImVec4 zs_mix(const ImVec4& a, const ImVec4& b, float t, float alpha = 1.0f) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, alpha);
}

static void apply_theme_colors();

/* Where the choice is kept between runs: a one-word file next to imgui.ini,
 * which is also written to the working directory. ZS1_THEME overrides it. */
static const char* const ZS_THEME_FILE = "zs1_theme.txt";

static void theme_save(void) {
    FILE* f = fopen(ZS_THEME_FILE, "w");
    if (!f) return;
    fprintf(f, "%s\n", g_themes[g_theme].name);
    fclose(f);
}

static int theme_find(const char* name) {
    if (!name || !name[0]) return -1;
    for (int i = 0; i < ZS_THEME_COUNT; i++)
        if (strcasecmp(name, g_themes[i].name) == 0) return i;
    char* end = nullptr;
    long v = strtol(name, &end, 10);
    if (end && *end == '\0' && v >= 0 && v < ZS_THEME_COUNT) return (int)v;
    return -1;
}

static void theme_set(int idx, bool persist) {
    if (idx < 0 || idx >= ZS_THEME_COUNT) return;
    g_theme = idx;
    const ZsTheme& t = g_themes[idx];
    ZS_GROUND = t.ground; ZS_PANEL = t.panel; ZS_PANEL2 = t.panel2; ZS_LINE = t.line;
    ZS_LINE_SOFT = t.line_soft; ZS_TEXT = t.text; ZS_MUTED = t.muted; ZS_FAINT = t.faint;
    ZS_DATA = t.data; ZS_AUDIO = t.audio; ZS_RAIL_BG = t.rail_bg; ZS_DOCK_BG = t.dock_bg;
    ZS_MODE_ON = t.mode_on;
    ZS_OK = t.ok; ZS_WARN = t.warn; ZS_CRIT = t.crit; ZS_ON_ACCENT = t.on_accent;
    g_theme_light = t.light;
    if (ImGui::GetCurrentContext()) apply_theme_colors();
    if (persist) theme_save();
}

static void theme_load_initial(void) {
    int idx = -1;
    if (const char* e = getenv("ZS1_THEME")) idx = theme_find(e);
    if (idx < 0) {
        char buf[64] = {0};
        if (FILE* f = fopen(ZS_THEME_FILE, "r")) {
            if (fgets(buf, sizeof(buf), f)) buf[strcspn(buf, "\r\n")] = '\0';
            fclose(f);
            idx = theme_find(buf);
        }
    }
    if (idx < 0 && g_default_theme) idx = theme_find(g_default_theme);   /* the profile's, e.g. Pixel */
    theme_set(idx < 0 ? 0 : idx, false);
}

static void apply_zonistation_style() {
    ImGuiStyle& s = ImGui::GetStyle();
    ImGui::StyleColorsDark(&s);

    /* Soft shapes: panels 12, controls 9, tabs and scrollbars fully rounded. The
     * radii are the only thing here a theme does not change. */
    s.WindowRounding    = 12.0f;
    s.ChildRounding     = 12.0f;
    s.FrameRounding     = 9.0f;
    s.PopupRounding     = 12.0f;
    s.GrabRounding      = 8.0f;
    s.TabRounding       = 10.0f;
    s.ScrollbarRounding = 12.0f;
    s.WindowBorderSize  = 1.0f;
    s.ChildBorderSize   = 1.0f;
    s.FrameBorderSize   = 1.0f;
    s.TabBorderSize     = 1.0f;
    s.WindowPadding     = ImVec2(12, 12);
    s.FramePadding      = ImVec2(11, 6);
    s.ItemSpacing       = ImVec2(10, 8);
    s.ItemInnerSpacing  = ImVec2(7, 5);
    s.CellPadding       = ImVec2(8, 4);
    s.GrabMinSize       = 10.0f;
    s.ScrollbarSize     = 12.0f;
    s.WindowMenuButtonPosition = ImGuiDir_None;
    s.DockingSeparatorSize = 8.0f;   /* the gap between two panels: they read as separate cards */

    if (g_touch) {
        /* Material 3's shape scale and a 48 dp target: extra-large (28) for
         * sheets and dialogs, large (16) for cards, full rounding for 40 dp
         * buttons, which FramePadding gives with a 16 dp face, plus the 4 dp
         * TouchExtraPadding on each side. Tonal surfaces carry the hierarchy,
         * so there are no outlines. A thin scrollbar is only a position
         * indicator: lists are scrolled by dragging (touch_drag_scroll). */
        s.WindowRounding    = 28.0f;
        s.ChildRounding     = 16.0f;
        s.FrameRounding     = 20.0f;
        s.PopupRounding     = 28.0f;
        s.GrabRounding      = 12.0f;
        s.TabRounding       = 20.0f;
        s.ScrollbarRounding = 4.0f;
        s.WindowBorderSize  = 0.0f;
        s.ChildBorderSize   = 0.0f;
        s.FrameBorderSize   = 0.0f;
        s.TabBorderSize     = 0.0f;
        s.PopupBorderSize   = 0.0f;
        s.WindowPadding     = ImVec2(16, 16);
        s.FramePadding      = ImVec2(16, 12);
        s.ItemSpacing       = ImVec2(12, 12);
        s.ItemInnerSpacing  = ImVec2(10, 8);
        s.CellPadding       = ImVec2(10, 8);
        s.GrabMinSize       = 24.0f;
        s.ScrollbarSize     = 6.0f;
        s.TouchExtraPadding = ImVec2(4, 4);
    }

    apply_theme_colors();
}

/* Everything colour-related in ImGui's style, derived from the theme's tokens.
 * Kept apart from the sizes so a theme can change at runtime without undoing
 * the display scale that ScaleAllSizes applied after startup. */
static void apply_theme_colors() {
    ImGuiStyle& s = ImGui::GetStyle();
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text]                 = ZS_TEXT;
    c[ImGuiCol_TextDisabled]         = ZS_FAINT;
    c[ImGuiCol_WindowBg]             = ZS_PANEL;
    c[ImGuiCol_ChildBg]              = zs_mix(ZS_GROUND, ZS_PANEL, 0.90f, 0.95f);
    c[ImGuiCol_PopupBg]              = ZS_PANEL2;
    c[ImGuiCol_Border]               = ZS_LINE;
    c[ImGuiCol_BorderShadow]         = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg]              = zs_mix(ZS_GROUND, ZS_PANEL, 0.70f);
    c[ImGuiCol_FrameBgHovered]       = zs_mix(ZS_PANEL2, ZS_LINE, 0.70f);
    c[ImGuiCol_FrameBgActive]        = ZS_LINE;
    c[ImGuiCol_TitleBg]              = ZS_GROUND;
    c[ImGuiCol_TitleBgActive]        = zs_mix(ZS_PANEL2, ZS_LINE, 0.30f);
    c[ImGuiCol_TitleBgCollapsed]     = ZS_GROUND;
    c[ImGuiCol_MenuBarBg]            = ZS_PANEL;
    c[ImGuiCol_ScrollbarBg]          = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab]        = ZS_LINE;
    c[ImGuiCol_ScrollbarGrabHovered] = ZS_MUTED;
    c[ImGuiCol_ScrollbarGrabActive]  = ZS_DATA;
    c[ImGuiCol_CheckMark]            = ZS_DATA;
    c[ImGuiCol_SliderGrab]           = ZS_DATA;
    c[ImGuiCol_SliderGrabActive]     = ZS_DATA;
    c[ImGuiCol_Button]               = zs_mix(ZS_PANEL2, ZS_LINE, 0.50f);
    c[ImGuiCol_ButtonHovered]        = zs_mix(ZS_LINE, ZS_MUTED, 0.15f);
    c[ImGuiCol_ButtonActive]         = ZS_LINE;
    c[ImGuiCol_Header]               = zs_mix(ZS_PANEL2, ZS_LINE, 0.55f);
    c[ImGuiCol_HeaderHovered]        = zs_mix(ZS_LINE, ZS_MUTED, 0.20f);
    c[ImGuiCol_HeaderActive]         = ZS_LINE;
    c[ImGuiCol_Separator]            = ZS_LINE;
    c[ImGuiCol_SeparatorHovered]     = ZS_DATA;
    c[ImGuiCol_SeparatorActive]      = ZS_DATA;
    c[ImGuiCol_ResizeGrip]           = ZS_LINE;
    c[ImGuiCol_ResizeGripHovered]    = ZS_MUTED;
    c[ImGuiCol_ResizeGripActive]     = ZS_DATA;
    c[ImGuiCol_Tab]                  = zs_mix(ZS_GROUND, ZS_PANEL, 0.90f);
    c[ImGuiCol_TabHovered]           = zs_mix(ZS_LINE, ZS_MUTED, 0.10f);
    c[ImGuiCol_TabActive]            = zs_mix(ZS_PANEL2, ZS_LINE, 0.60f);
    c[ImGuiCol_TabUnfocused]         = zs_mix(ZS_GROUND, ZS_PANEL, 0.50f);
    c[ImGuiCol_TabUnfocusedActive]   = zs_mix(ZS_PANEL, ZS_PANEL2, 0.70f);
    c[ImGuiCol_DockingPreview]       = ImVec4(ZS_DATA.x, ZS_DATA.y, ZS_DATA.z, 0.35f);
    c[ImGuiCol_DockingEmptyBg]       = ZS_GROUND;
    c[ImGuiCol_TableHeaderBg]        = zs_mix(ZS_PANEL, ZS_PANEL2, 0.50f);
    c[ImGuiCol_TableBorderStrong]    = ZS_LINE;
    c[ImGuiCol_TableBorderLight]     = ZS_LINE_SOFT;
    c[ImGuiCol_TableRowBg]           = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt]        = ImVec4(ZS_TEXT.x, ZS_TEXT.y, ZS_TEXT.z, 0.035f);
    c[ImGuiCol_NavHighlight]         = ZS_DATA;
}

// A tight uppercase letter-spaced micro-label: identity carried by density, no
// shipped webfont needed. Letter-spaced only while that fits the room it has: in a
// narrow panel (a 1280-wide workspace) "VRAM: CPU VS GPU" and "VIEW MODES" were cut
// mid-word, so it falls back to plain capitals, and clips as the last resort.
static void micro_label(const char* text) {
    char up[256], plain[128];
    size_t len = strlen(text), n = 0, pn = 0;
    for (const char* p = text; *p && n < sizeof(up) - 2 && pn < sizeof(plain) - 1; ++p) {
        char ch = *p;
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
        up[n++] = ch;
        plain[pn++] = ch;
        if (p[1]) up[n++] = ' ';
    }
    up[n] = '\0'; plain[pn] = '\0';
    if (g_font_h1) ImGui::PushFont(g_font_h1);
    const float avail = ImGui::GetContentRegionAvail().x;
    const bool spaced = len <= 30 && ImGui::CalcTextSize(up).x <= avail;
    ImGui::PushStyleColor(ImGuiCol_Text, ZS_FAINT);
    ImGui::TextUnformatted(spaced ? up : plain);
    ImGui::PopStyleColor();
    if (g_font_h1) ImGui::PopFont();
}

/* Begin() for one of the workspace's panels. Each sits alone in its dock node, so it
 * is a card and has no tab: NoTabBar also takes away the small dock-menu triangle
 * that AutoHideTabBar leaves in the corner. The log windows do not use this; they
 * share a node and keep their tabs. */
static ImGuiID     g_touch_btn_id = 0;        /* a button a drag may start on and turn into a scroll */
static const char* g_touch_focus = nullptr;   /* the panel whose tab a phone layout rebuild selects */
static int         g_touch_focus_n = 0;       /* for this many frames: the tab bar does not exist on the first */
/* The phone's debug screens (draw_touch_debug) show one panel at a time in a fixed
 * rectangle: every panel window is placed there, undocked, with no title bar. */
static bool   g_td_forced = false;
static ImVec2 g_td_pos, g_td_size;
static void td_place_next_window(void) {
    ImGui::SetNextWindowPos(g_td_pos);
    ImGui::SetNextWindowSize(g_td_size);
}
static const ImGuiWindowFlags k_td_flags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar |
    ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
static bool ws_begin(const char* name, bool* open = nullptr, ImGuiWindowFlags flags = 0) {
    if (g_td_forced) {
        td_place_next_window();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 20.0f * g_ui_scale);
        const bool vis = ImGui::Begin(name, nullptr, flags | k_td_flags);
        ImGui::PopStyleVar();
        return vis;
    }
    if (g_touch && g_touch_focus && g_touch_focus_n > 0 && !strcmp(g_touch_focus, name)) {
        ImGui::SetNextWindowFocus();
        g_touch_focus_n--;
    }
    /* On a phone the mode's panels share one node and the tabs are how one
     * moves between them (rebuild_layout), so they keep their tab bar. */
    if (!g_touch) {
        ImGuiWindowClass card_class;
        card_class.DockNodeFlagsOverrideSet = ImGuiDockNodeFlags_NoTabBar;
        ImGui::SetNextWindowClass(&card_class);
    }
    /* A phone has no way to open a panel again once its tab is closed (the mode
     * decides which panels exist), so a touch panel has no close button. */
    return ImGui::Begin(name, g_touch ? nullptr : open, flags);
}

// ---------------------------------------------------------------------------
// Resolution-Independent Vector Icon Primitives (OpenGL ImDrawList)
// Render sharp 2D vector icons directly in the OpenGL pipeline
// ---------------------------------------------------------------------------

static void draw_icon_play(ImDrawList* dl, ImVec2 p, float size, ImU32 col) {
    ImVec2 a = ImVec2(p.x, p.y);
    ImVec2 b = ImVec2(p.x + size, p.y + size * 0.5f);
    ImVec2 c = ImVec2(p.x, p.y + size);
    dl->AddTriangleFilled(a, b, c, col);
}

static void draw_icon_pause(ImDrawList* dl, ImVec2 p, float size, ImU32 col) {
    float w = size * 0.35f;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + size), col, 1.0f);
    dl->AddRectFilled(ImVec2(p.x + size - w, p.y), ImVec2(p.x + size, p.y + size), col, 1.0f);
}

static void draw_icon_step(ImDrawList* dl, ImVec2 p, float size, ImU32 col) {
    float w = size * 0.6f;
    draw_icon_play(dl, p, w, col);
    dl->AddRectFilled(ImVec2(p.x + w + 2.0f, p.y), ImVec2(p.x + size, p.y + size), col, 1.0f);
}

static void draw_icon_gamepad(ImDrawList* dl, ImVec2 p, float size, ImU32 col) {
    float h = size * 0.65f;
    dl->AddRect(p, ImVec2(p.x + size, p.y + h), col, 3.0f, 0, 1.5f);
    float r = size * 0.08f;
    dl->AddCircleFilled(ImVec2(p.x + size * 0.25f, p.y + h * 0.5f), r, col);
    dl->AddCircleFilled(ImVec2(p.x + size * 0.75f, p.y + h * 0.5f), r, col);
}

static void draw_ps_triangle(ImDrawList* dl, ImVec2 center, float radius, ImU32 col, float thickness) {
    ImVec2 a = ImVec2(center.x, center.y - radius);
    ImVec2 b = ImVec2(center.x + radius * 0.866f, center.y + radius * 0.5f);
    ImVec2 c = ImVec2(center.x - radius * 0.866f, center.y + radius * 0.5f);
    dl->AddTriangle(a, b, c, col, thickness);
}

static void draw_ps_square(ImDrawList* dl, ImVec2 center, float radius, ImU32 col, float thickness) {
    float r = radius * 0.7f;
    dl->AddRect(ImVec2(center.x - r, center.y - r), ImVec2(center.x + r, center.y + r), col, 0.0f, 0, thickness);
}

static void draw_ps_cross(ImDrawList* dl, ImVec2 center, float radius, ImU32 col, float thickness) {
    float r = radius * 0.65f;
    dl->AddLine(ImVec2(center.x - r, center.y - r), ImVec2(center.x + r, center.y + r), col, thickness);
    dl->AddLine(ImVec2(center.x - r, center.y + r), ImVec2(center.x + r, center.y - r), col, thickness);
}

static void draw_ps_circle(ImDrawList* dl, ImVec2 center, float radius, ImU32 col, float thickness) {
    dl->AddCircle(center, radius * 0.65f, col, 16, thickness);
}

static void draw_ps_chip(ImDrawList* dl, ImVec2 center, float radius, ImU32 col, float thickness) {
    float r = radius * 0.6f;
    dl->AddRect(ImVec2(center.x - r, center.y - r), ImVec2(center.x + r, center.y + r), col, 2.0f, 0, thickness);
    dl->AddLine(ImVec2(center.x - r * 0.5f, center.y - r - 2.0f), ImVec2(center.x - r * 0.5f, center.y - r), col, thickness);
    dl->AddLine(ImVec2(center.x + r * 0.5f, center.y - r - 2.0f), ImVec2(center.x + r * 0.5f, center.y - r), col, thickness);
    dl->AddLine(ImVec2(center.x - r * 0.5f, center.y + r), ImVec2(center.x - r * 0.5f, center.y + r + 2.0f), col, thickness);
    dl->AddLine(ImVec2(center.x + r * 0.5f, center.y + r), ImVec2(center.x + r * 0.5f, center.y + r + 2.0f), col, thickness);
}

static void draw_ps_terminal(ImDrawList* dl, ImVec2 center, float radius, ImU32 col, float thickness) {
    float r = radius * 0.55f;
    dl->AddLine(ImVec2(center.x - r, center.y - r), ImVec2(center.x, center.y), col, thickness);
    dl->AddLine(ImVec2(center.x, center.y), ImVec2(center.x - r, center.y + r), col, thickness);
    dl->AddLine(ImVec2(center.x + 2.0f, center.y + r), ImVec2(center.x + r + 2.0f, center.y + r), col, thickness);
}

// --- Panel icons -----------------------------------------------------------
// Drawn rather than fonted: an icon font would be another file to ship and
// another licence line in THIRD-PARTY.md for nine glyphs. All of them take the
// same (centre, radius) shape as the PS symbols above so they are
// interchangeable in a header.

static void draw_icon_disc(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    dl->AddCircle(c, r, col, 20, th);
    dl->AddCircle(c, r * 0.28f, col, 12, th);
}

static void draw_icon_cpu(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    float a = r * 0.62f;
    dl->AddRect(ImVec2(c.x - a, c.y - a), ImVec2(c.x + a, c.y + a), col, 1.5f, 0, th);
    dl->AddRect(ImVec2(c.x - a * 0.4f, c.y - a * 0.4f), ImVec2(c.x + a * 0.4f, c.y + a * 0.4f), col, 0.0f, 0, th);
    for (int i = -1; i <= 1; i++) {
        float o = a * 0.55f * (float)i;
        dl->AddLine(ImVec2(c.x + o, c.y - a - r * 0.3f), ImVec2(c.x + o, c.y - a), col, th);
        dl->AddLine(ImVec2(c.x + o, c.y + a), ImVec2(c.x + o, c.y + a + r * 0.3f), col, th);
        dl->AddLine(ImVec2(c.x - a - r * 0.3f, c.y + o), ImVec2(c.x - a, c.y + o), col, th);
        dl->AddLine(ImVec2(c.x + a, c.y + o), ImVec2(c.x + a + r * 0.3f, c.y + o), col, th);
    }
}

static void draw_icon_gpu(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    float w = r * 0.95f, h = r * 0.62f;
    dl->AddRect(ImVec2(c.x - w, c.y - h), ImVec2(c.x + w, c.y + h), col, 1.5f, 0, th);
    dl->AddCircle(ImVec2(c.x - w * 0.35f, c.y), h * 0.55f, col, 12, th);
    dl->AddLine(ImVec2(c.x + w * 0.2f, c.y - h * 0.4f), ImVec2(c.x + w * 0.7f, c.y - h * 0.4f), col, th);
    dl->AddLine(ImVec2(c.x + w * 0.2f, c.y + h * 0.15f), ImVec2(c.x + w * 0.7f, c.y + h * 0.15f), col, th);
}

static void draw_icon_wave(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    ImVec2 pts[9];
    for (int i = 0; i < 9; i++) {
        float x = c.x - r + (2.0f * r) * (float)i / 8.0f;
        float y = c.y - sinf((float)i * 0.9f) * r * 0.62f;
        pts[i] = ImVec2(x, y);
    }
    dl->AddPolyline(pts, 9, col, 0, th);
}

static void draw_icon_ram(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    float w = r * 0.95f, h = r * 0.55f;
    dl->AddRect(ImVec2(c.x - w, c.y - h), ImVec2(c.x + w, c.y + h), col, 1.0f, 0, th);
    for (int i = -2; i <= 2; i++)
        dl->AddLine(ImVec2(c.x + w * 0.33f * (float)i, c.y - h * 0.45f),
                    ImVec2(c.x + w * 0.33f * (float)i, c.y + h * 0.45f), col, th);
}

static void draw_icon_threads(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    for (int i = 0; i < 3; i++) {
        float y = c.y - r * 0.55f + r * 0.55f * (float)i;
        float w = r * (0.95f - 0.22f * (float)i);
        dl->AddLine(ImVec2(c.x - r, y), ImVec2(c.x - r + 2.0f * w, y), col, th * 1.4f);
    }
}

static void draw_icon_pin(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    dl->AddCircle(ImVec2(c.x, c.y - r * 0.25f), r * 0.5f, col, 14, th);
    dl->AddLine(ImVec2(c.x, c.y + r * 0.25f), ImVec2(c.x, c.y + r), col, th);
}

static void draw_icon_screen(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    float w = r * 0.9f, h = r * 0.68f;
    dl->AddRect(ImVec2(c.x - w, c.y - h), ImVec2(c.x + w, c.y + h * 0.55f), col, 1.5f, 0, th);
    dl->AddLine(ImVec2(c.x - r * 0.45f, c.y + r), ImVec2(c.x + r * 0.45f, c.y + r), col, th);
    dl->AddLine(ImVec2(c.x, c.y + h * 0.55f), ImVec2(c.x, c.y + r), col, th);
}

static void draw_icon_clock(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    dl->AddCircle(c, r * 0.85f, col, 18, th);
    dl->AddLine(c, ImVec2(c.x, c.y - r * 0.5f), col, th);
    dl->AddLine(c, ImVec2(c.x + r * 0.42f, c.y), col, th);
}

static void draw_icon_flow(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r * 0.5f, c.y), col, th);
    dl->AddLine(ImVec2(c.x + r * 0.5f, c.y), ImVec2(c.x, c.y - r * 0.5f), col, th);
    dl->AddLine(ImVec2(c.x + r * 0.5f, c.y), ImVec2(c.x, c.y + r * 0.5f), col, th);
}

static void draw_icon_pad(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    float w = r * 0.95f, h = r * 0.55f;
    dl->AddRect(ImVec2(c.x - w, c.y - h), ImVec2(c.x + w, c.y + h), col, h, 0, th);
    dl->AddLine(ImVec2(c.x - w * 0.55f, c.y), ImVec2(c.x - w * 0.15f, c.y), col, th);
    dl->AddLine(ImVec2(c.x - w * 0.35f, c.y - h * 0.45f), ImVec2(c.x - w * 0.35f, c.y + h * 0.45f), col, th);
    dl->AddCircleFilled(ImVec2(c.x + w * 0.35f, c.y - h * 0.2f), th * 0.9f, col);
    dl->AddCircleFilled(ImVec2(c.x + w * 0.6f,  c.y + h * 0.2f), th * 0.9f, col);
}

typedef void (*ZsIconFn)(ImDrawList*, ImVec2, float, ImU32, float);

// ---------------------------------------------------------------------------
// Machine bar identity + live vitals (set from the main loop each frame)
// ---------------------------------------------------------------------------

static char   g_bios_name[64] = "n/a";
static char   g_disc_name[96] = "n/a";
static double g_vit_frame_ms  = 0.0;   /* raw, this loop iteration */
static double g_vit_frame_ema = 0.0;   /* smoothed, what the panels show */
static double g_vit_budget_ms = 0.0;
static int    g_vit_aq        = 0;
static int    g_vit_aq_target = 2048;
static double g_vit_drift     = 0.0;

/* The last ZS_FT_SAMPLES raw loop times, oldest at g_ft_head, for the gameplay
 * HUD's frame-time graph. Raw on purpose: the smoothed figure hides exactly
 * the hitches a graph is there to show. */
#define ZS_FT_SAMPLES 120
static float g_ft[ZS_FT_SAMPLES];
static int   g_ft_head = 0;

/* Fields the machine actually presented per real second.
 *
 * The rate was being read as 1000 / frame_ms of a single loop iteration, and
 * that number is not a frame rate: with an audio device open the pacing loop
 * waits in SDL_Delay(1) steps until the SPU ring drains, so one iteration lands
 * at 16 ms and the next at 24 ms around the same 20 ms mean. The instantaneous
 * reciprocal then swings between 42 and 62 while the machine is keeping perfect
 * PAL time — which is what "60 fps on a PAL BIOS" was.
 *
 * Counting VBlanks over half a second answers the question that was actually
 * being asked: how many fields reached the screen in the last real second. */
static double field_rate_hz(Interconnect* inter) {
    static uint32_t prev_fields = 0;
    static double   prev_t      = 0.0;
    static double   rate        = 0.0;
    static bool     init        = false;
    if (!inter) return 0.0;

    double t = ImGui::GetTime();
    uint32_t f = inter->field_count;
    if (!init) { prev_fields = f; prev_t = t; init = true; return 0.0; }
    double dt = t - prev_t;
    if (dt >= 0.5) {
        rate = (double)(uint32_t)(f - prev_fields) / dt;
        prev_fields = f;
        prev_t = t;
    }
    return rate;
}

/* The machine's own nominal refresh, from the CRTC's current video mode. */
static double nominal_hz(Interconnect* inter) {
    if (!inter) return 0.0;
    uint32_t cpf = gpu_cycles_per_frame(&inter->gpu);
    return cpf ? (double)PSX_SYSCLK_HZ / (double)cpf : 0.0;
}

extern "C" void debug_ui_set_machine_info(const char* bios_name, const char* disc_name) {
    snprintf(g_bios_name, sizeof(g_bios_name), "%s", bios_name ? bios_name : "n/a");
    snprintf(g_disc_name, sizeof(g_disc_name), "%s", disc_name ? disc_name : "n/a");
}

extern "C" void debug_ui_set_vitals(double frame_ms, double budget_ms,
                                    int audio_queue, int audio_target, double drift_pct) {
    g_vit_frame_ms  = frame_ms;
    g_ft[g_ft_head] = (float)frame_ms;
    g_ft_head = (g_ft_head + 1) % ZS_FT_SAMPLES;
    /* Smoothed for display: the pacing wait quantises a single iteration to the
     * millisecond, so the raw value is unreadable even when the mean is right. */
    g_vit_frame_ema = (g_vit_frame_ema <= 0.0) ? frame_ms : g_vit_frame_ema * 0.9 + frame_ms * 0.1;
    g_vit_budget_ms = budget_ms;
    g_vit_aq        = audio_queue;
    g_vit_aq_target = audio_target > 0 ? audio_target : 2048;
    g_vit_drift     = drift_pct;
} static void card_header(const char* title, ImVec4 dot); /* fwd */

// ---------------------------------------------------------------------------
// View modes — the mode rail replaces the scattered floating windows
// ---------------------------------------------------------------------------

static const ImVec4 ZS_PS_GREEN  = COL(0x00, 0xA8, 0x96); // PS Logo Teal/Green
static const ImVec4 ZS_PS_BLUE   = COL(0x29, 0x79, 0xFF); // PS Logo Royal Blue
static const ImVec4 ZS_PS_RED    = COL(0xE5, 0x25, 0x21); // PS Logo Red
static const ImVec4 ZS_PS_PINK   = COL(0xFF, 0x2D, 0x55); // PS Circle Magenta
static const ImVec4 ZS_PS_YELLOW = COL(0xFA, 0xBC, 0x05); // PS Logo Gold/Yellow
static const ImVec4 ZS_SONY_AMBER = COL(0xE8, 0x60, 0x00); // Sony Computer Entertainment Diamond Orange

enum ViewMode {
    MODE_PIPELINE = 0, MODE_DISPLAY, MODE_FRAME, MODE_CODE,
    MODE_MEMORY, MODE_AUDIO, MODE_VRAM, MODE_HOST, MODE_SCRIPT, MODE_COUNT
};

struct ModeDef { const char* name; const char* key; bool audio; const char* symbol; ImVec4 symbol_col; };
static const ModeDef g_modes[MODE_COUNT] = {
    { "Pipeline", "F1", false, "TRI", ZS_PS_GREEN },
    { "Display",  "F2", false, "SQR", ZS_PS_BLUE  },
    { "Frame",    "F3", false, "CRS", ZS_PS_RED   },
    { "Code",     "F4", false, "CIR", ZS_PS_PINK  },
    { "Memory",   "F5", false, "SQR", ZS_PS_BLUE  },
    { "Audio",    "F6", true,  "CIR", ZS_PS_PINK  },
    { "VRAM",     "F7", false, "TRI", ZS_PS_GREEN },
    { "Host HW",  "F8", false, "SYS", ZS_PS_YELLOW},
    { "Script",   "F9", false, "CMD", COL(0xF1, 0xF5, 0xF9) },
};

static int  g_mode        = MODE_PIPELINE;
static bool g_layout_dirty = true;   // rebuild dock layout on next frame

// ---------------------------------------------------------------------------
// Log subsystem
// ---------------------------------------------------------------------------

struct LogEntry {
    int level;
    std::string message;
};

/* Lines kept per category. Entries beyond this are dropped oldest-first. */
#define LOG_RING_CAP 5000u

/* One category's window and its backlog.
 *
 * The backlog is a ring, not a vector that gets trimmed. It used to be
 * `buffer.push_back(...)` followed by `buffer.erase(buffer.begin())` once past
 * the cap, and erasing at the front of a vector shifts every remaining element
 * — 4999 std::string moves per line, forever, once the cap is reached. Log
 * ingestion was therefore O(n) per line rather than O(1), and a DEBUG run emits
 * ~1.4M lines. That is the likely reason the debug interface could not hold real
 * time while the emulation core could with the panels closed.
 *
 * Entries are addressed by a monotonic sequence number rather than a position,
 * so the filtered view below can keep referring to them as the ring wraps:
 * seq/CAP gives the slot, first_seq..next_seq is what is still live.
 *
 * `shown` is the filtered view, maintained incrementally. Rebuilding it meant
 * testing every held line against the level and the text filter on every frame,
 * for every open window — and all seventeen windows open at startup, so ~85000
 * string tests per frame that ImGuiListClipper does not save, because it only
 * skips the drawing. Now only lines that arrived since the last frame are
 * tested, and the whole list is rebuilt only when the filter or level changes. */
struct LogComponent {
    const char* name;
    LogCategory category;
    bool is_open;
    bool auto_scroll;
    bool monospace;
    int  display_level;          /* min level shown in ImGui (default INFO) */
    std::vector<LogEntry> ring;  /* LOG_RING_CAP slots, indexed by seq % CAP */
    uint64_t first_seq;          /* oldest live entry */
    uint64_t next_seq;           /* sequence the next entry will take */
    ImGuiTextFilter filter;
    FILE* file;                  /* always-open file in logs/<Name>.log */
    uint32_t writes_since_flush;
    std::deque<uint64_t> shown;  /* seqs passing level+filter, ascending */
    uint64_t shown_scanned;      /* next_seq as of the last incremental scan */
    int shown_level;             /* level the view was built for */
    std::string shown_filter;    /* filter text the view was built for */
};

static inline LogEntry& log_at(LogComponent& c, uint64_t seq) {
    return c.ring[(size_t)(seq % LOG_RING_CAP)];
}
static inline const LogEntry& log_at(const LogComponent& c, uint64_t seq) {
    return c.ring[(size_t)(seq % LOG_RING_CAP)];
}

/* Indexed by LogCategory, not keyed by it.
 *
 * This was a std::map<LogCategory, LogComponent>, so every log line paid a
 * red-black tree descent to reach a slot addressed by a dense enum of 0..16.
 * An array is one index, contiguous, and the sink runs on every line at every
 * level. Order must follow the enum in log.h; the ordering is asserted at
 * startup rather than trusted. */
static std::vector<LogComponent> make_log_components() {
    static const char* const names[LOG_CAT_COUNT] = {
        "System", "CPU", "IRQ", "DMA", "GPU", "CDROM", "Timer", "BIOS",
        "Interconnect", "Renderer", "Event", "GTE", "VRAM", "RAM", "Debug",
        "MDEC", "SPU"
    };
    std::vector<LogComponent> v(LOG_CAT_COUNT);
    for (int i = 0; i < LOG_CAT_COUNT; i++) {
        LogComponent& c = v[(size_t)i];
        c.name          = names[i];
        c.category      = (LogCategory)i;
        c.is_open       = true;
        c.auto_scroll   = true;
        c.monospace     = true;
        c.display_level = LOG_LEVEL_DEBUG;
        c.ring.resize(LOG_RING_CAP);
        c.first_seq     = 0;
        c.next_seq      = 0;
        c.file          = nullptr;
        c.writes_since_flush = 0;
        c.shown_scanned = 0;
        c.shown_level   = -1;        /* forces the first build */
    }
    return v;
}

static std::vector<LogComponent> g_log_components = make_log_components();

static std::mutex g_log_mutex;

static const char* level_name(int level);  /* fwd */

/* Counted at the sink, for the log strip: how many errors and warnings there have
 * been, and the last of either. The per-category windows keep the lines. */
static uint32_t g_log_errors = 0, g_log_warns = 0;
static char     g_log_last[200] = {0};
static int      g_log_last_level = 0, g_log_last_cat = 0;
static bool     g_log_dock_open = false;      /* the tabbed log dock along the bottom */
static bool     g_log_auto_opened = false;

static void log_dock_set(bool open) {
    g_log_dock_open = open;
    for (auto& c : g_log_components) c.is_open = open;
    g_layout_dirty = true;
}

static void log_sink_callback(int category, int level, const char* msg, void* udata) {
    (void)udata;
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (category < 0 || category >= LOG_CAT_COUNT) return;
    if (level == LOG_LEVEL_ERROR || level == LOG_LEVEL_WARN) {
        if (level == LOG_LEVEL_ERROR) g_log_errors++; else g_log_warns++;
        snprintf(g_log_last, sizeof(g_log_last), "%s", msg);
        g_log_last_level = level;
        g_log_last_cat = category;
    }
    LogComponent& comp = g_log_components[(size_t)category];

    /* O(1): overwrite the slot the sequence maps to and let the oldest fall off
     * the back of the window. No element ever moves. */
    LogEntry& slot = log_at(comp, comp.next_seq);
    slot.level = level;
    slot.message = msg;
    comp.next_seq++;
    if (comp.next_seq - comp.first_seq > LOG_RING_CAP)
        comp.first_seq = comp.next_seq - LOG_RING_CAP;

    /* No flush here. The file is fully buffered (see debug_ui_init) and
     * debug_ui_flush_logs() empties every buffer once per field, so a burst of
     * DEBUG lines costs one write() per 64 KB instead of one per line. The
     * file used to be line-buffered, which made every emitted line a syscall
     * on the emulation thread. writes_since_flush only tells the per-field
     * flush which files have anything to write. */
    if (comp.file) {
        fprintf(comp.file, "[%s] %s\n", level_name(level), msg);
        comp.writes_since_flush++;
    }
}

/* Called once per field from the host loop (main.c), after the frame has been
 * submitted: the logs on disk are at most one field behind the machine, which
 * is the granularity anyone reading them can use, and the crash handlers in
 * main.c flush whatever is still buffered on the way out. Takes the same lock
 * the sink does, so a line the GPU thread is writing is never cut in half. */
extern "C" void debug_ui_flush_logs(void) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    for (auto& comp : g_log_components) {
        if (comp.file && comp.writes_since_flush) {
            fflush(comp.file);
            comp.writes_since_flush = 0;
        }
    }
}

// ---------------------------------------------------------------------------
// Window visibility flags
// ---------------------------------------------------------------------------

static bool g_show_display     = true;
static bool g_show_disasm      = true;
static bool g_show_registers   = true;
static bool g_show_breakpoints = false;
static bool g_show_spu         = false;
static bool g_show_vram_viewer = true;
static bool g_show_lua_console = false;

// ---------------------------------------------------------------------------
// Disasm state
// ---------------------------------------------------------------------------

static uint32_t g_disasm_view_addr    = 0xBFC00000;
static char     g_goto_addr_buf[12]   = "";
static bool     g_scroll_to_pc        = false;

// Step edge: set by UI, consumed once by main loop via debug_ui_step_requested()

extern "C" bool debug_ui_step_requested(void) {
    bool v = g_step_pending;
    g_step_pending = false;
    return v;
}

// ---------------------------------------------------------------------------
// MIPS register names
// ---------------------------------------------------------------------------

static const char* s_gpr_names[32] = {
    "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3",
    "t0",   "t1", "t2", "t3", "t4", "t5", "t6", "t7",
    "s0",   "s1", "s2", "s3", "s4", "s5", "s6", "s7",
    "t8",   "t9", "k0", "k1", "gp", "sp", "fp", "ra"
};

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static bool dbg_has_bp(Debugger* dbg, uint32_t addr) {
    for (uint32_t i = 0; i < dbg->breakpoint_count; i++)
        if (dbg->breakpoints[i] == addr) return true;
    return false;
}

static bool dbg_bp_enabled(Debugger* dbg, uint32_t addr) {
    for (uint32_t i = 0; i < dbg->breakpoint_count; i++)
        if (dbg->breakpoints[i] == addr) return dbg->bp_enabled[i];
    return false;
}

static void dbg_toggle_bp(Debugger* dbg, uint32_t addr) {
    for (uint32_t i = 0; i < dbg->breakpoint_count; i++) {
        if (dbg->breakpoints[i] == addr) {
            dbg->bp_enabled[i] = !dbg->bp_enabled[i];
            return;
        }
    }
    debugger_add_breakpoint(dbg, addr);
}

// ---------------------------------------------------------------------------
// Log export
// ---------------------------------------------------------------------------

static const char* level_name(int level) {
    switch (level) {
        case LOG_LEVEL_ERROR: return "ERROR";
        case LOG_LEVEL_WARN:  return "WARN ";
        case LOG_LEVEL_INFO:  return "INFO ";
        case LOG_LEVEL_DEBUG: return "DEBUG";
        case LOG_LEVEL_TRACE: return "TRACE";
        default:              return "?????";
    }
}

/* Snapshot the visible ring buffer to its OWN file.
 *
 * This used to write `logs/<Name>.log` — the exact path debug_ui_init() keeps
 * open for the whole session and streams every line into. One name, two
 * independent FILE objects: the snapshot opened it with "w" and truncated it
 * while the streaming handle carried on writing at its old offset, so the file
 * ended up as a block of NULs followed by interleaved text, and the snapshot
 * itself was overwritten by the next streamed line. The streamed file is the
 * log; the snapshot is a separate artefact and now says so in its name.
 *
 * The handle is flushed first, so the two files line up at the moment of the
 * snapshot instead of the streamed one trailing by up to a field's lines. */
static void export_component_log(LogComponent& comp) {
    zs_mkdir("logs");
    char path[160];
    snprintf(path, sizeof(path), "logs/%s.snapshot.log", comp.name);
    FILE* f = fopen(path, "w");
    if (!f) return;
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (comp.file) { fflush(comp.file); comp.writes_since_flush = 0; }
    for (uint64_t s = comp.first_seq; s < comp.next_seq; s++) {
        const LogEntry& e = log_at(comp, s);
        fprintf(f, "[%s] %s\n", level_name(e.level), e.message.c_str());
    }
    fclose(f);
}

static void export_all_logs() {
    for (auto& comp : g_log_components)
        export_component_log(comp);
}

// Log window
// ---------------------------------------------------------------------------

static void draw_component_log_window(LogComponent& comp) {
    if (!comp.is_open) return;

    ImGui::SetNextWindowSize(ImVec2(500, 300), ImGuiCond_FirstUseEver);
    /* On touch the log dock opens and closes whole, from the strip: no per-tab close. */
    if (g_td_forced) {
        td_place_next_window();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 20.0f * g_ui_scale);
        const bool vis = ImGui::Begin(comp.name, nullptr, k_td_flags);
        ImGui::PopStyleVar();
        if (!vis) { ImGui::End(); return; }
    } else if (!ImGui::Begin(comp.name, g_touch ? nullptr : &comp.is_open)) { ImGui::End(); return; }

    if (ImGui::Button("Clear")) {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        comp.first_seq = comp.next_seq;   /* drop the backlog without touching the ring */
        comp.shown.clear();
        comp.shown_scanned = comp.next_seq;
    }
    ImGui::SameLine();
    if (ImGui::Button("Flush")) {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        if (comp.file) { fflush(comp.file); comp.writes_since_flush = 0; }
    }
    ImGui::SameLine();
    if (ImGui::Button("Snapshot")) export_component_log(comp);
    ImGui::SameLine();
    ImGui::Checkbox("Auto-scroll", &comp.auto_scroll);
    ImGui::SameLine();
    ImGui::Checkbox("Mono", &comp.monospace);
    ImGui::SameLine();
    bool copy = ImGui::Button("Copy");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80.0f);
    const char* lvl_items[] = { "Silent", "Error", "Warn", "Info", "Debug", "Trace" };
    ImGui::Combo("UI Lvl", &comp.display_level, lvl_items, IM_ARRAYSIZE(lvl_items));
    ImGui::SameLine();
    comp.filter.Draw("Filter", -100.0f);

    ImGui::Separator();
    ImGui::BeginChild("scrolling", ImVec2(0, 0), false, ImGuiWindowFlags_HorizontalScrollbar);

    if (comp.monospace && g_font_mono) ImGui::PushFont(g_font_mono);
    if (copy) ImGui::LogToClipboard();

    {
        std::lock_guard<std::mutex> lock(g_log_mutex);

        /* Maintain the filtered view instead of rebuilding it.
         *
         * The old code tested every held line against the level and the text
         * filter on every frame and allocated a fresh index vector — for each of
         * the seventeen windows, all of which are open by default. The clipper
         * below skips the *drawing* of off-screen lines but not that scan.
         * Now a change of filter or level rebuilds, and otherwise only the lines
         * that arrived since the last frame are examined. */
        const char* ftext = comp.filter.InputBuf;
        if (comp.shown_level != comp.display_level || comp.shown_filter != ftext) {
            comp.shown_level  = comp.display_level;
            comp.shown_filter = ftext;
            comp.shown.clear();
            comp.shown_scanned = comp.first_seq;
        }
        /* Lines that fell out of the ring since last frame. */
        if (comp.shown_scanned < comp.first_seq) comp.shown_scanned = comp.first_seq;
        while (!comp.shown.empty() && comp.shown.front() < comp.first_seq)
            comp.shown.pop_front();

        for (uint64_t s = comp.shown_scanned; s < comp.next_seq; s++) {
            const LogEntry& e = log_at(comp, s);
            if (e.level > comp.display_level) continue;
            if (!comp.filter.PassFilter(e.message.c_str())) continue;
            comp.shown.push_back(s);
        }
        comp.shown_scanned = comp.next_seq;

        ImGuiListClipper clipper;
        clipper.Begin((int)comp.shown.size());
        while (clipper.Step()) {
            for (int n = clipper.DisplayStart; n < clipper.DisplayEnd; n++) {
                const auto& e = log_at(comp, comp.shown[(size_t)n]);
                ImVec4 col = {1,1,1,1};
                if      (e.level == LOG_LEVEL_ERROR) col = {1.0f, 0.4f, 0.4f, 1.0f};
                else if (e.level == LOG_LEVEL_WARN)  col = {1.0f, 0.8f, 0.4f, 1.0f};
                else if (e.level == LOG_LEVEL_DEBUG) col = {0.4f, 0.8f, 1.0f, 1.0f};
                else if (e.level == LOG_LEVEL_TRACE) col = {0.6f, 0.6f, 0.6f, 1.0f};
                ImGui::PushStyleColor(ImGuiCol_Text, col);
                ImGui::TextUnformatted(e.message.c_str());
                ImGui::PopStyleColor();
            }
        }
        clipper.End();
    }

    if (copy) ImGui::LogFinish();
    if (comp.monospace && g_font_mono) ImGui::PopFont();
    if (comp.auto_scroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
        ImGui::SetScrollHereY(1.0f);

    ImGui::EndChild();
    ImGui::End();
}

// ---------------------------------------------------------------------------
// CPU Registers window
// ---------------------------------------------------------------------------

static void draw_registers_window(Cpu* cpu) {
    if (!g_show_registers) return;

    ImGui::SetNextWindowSize(ImVec2(280, 540), ImGuiCond_FirstUseEver);
    if (!ws_begin("CPU Registers", &g_show_registers)) { ImGui::End(); return; }

    if (!cpu) { ImGui::TextDisabled("No CPU instance."); ImGui::End(); return; }

    card_header("MIPS R3000A CPU State", ZS_PS_YELLOW);

    // PC / COP0 Special Registers
    if (ImGui::BeginTable("cop0regs", 2, ImGuiTableFlags_SizingStretchProp)) {
        auto reg_kv = [](const char* name, uint32_t val, ImVec4 col) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED); ImGui::TextUnformatted(name); ImGui::PopStyleColor();
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, col); ImGui::Text("%08X", val); ImGui::PopStyleColor();
        };
        reg_kv("PC  Program Counter", cpu->current_pc, ZS_WARN);
        reg_kv("SR  Status Register", cpu->sr, ZS_TEXT);
        reg_kv("Cause Exception", cpu->cause, ZS_CRIT);
        reg_kv("EPC Exception PC", cpu->epc, ZS_DATA);
        reg_kv("HI  Mult High", cpu->hi, ZS_TEXT);
        reg_kv("LO  Mult Low", cpu->lo, ZS_TEXT);
        ImGui::EndTable();
    }

    ImGui::Dummy(ImVec2(0, 6));
    card_header("32 General Purpose Registers", ZS_DATA);

    // GPR table: 2 columns
    if (ImGui::BeginTable("gpr", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        for (int i = 0; i < 32; i++) {
            ImGui::TableNextColumn();
            uint32_t val = cpu->regs[i];
            if (val != 0)
                ImGui::TextColored(ZS_DATA, "$%-4s %08X", s_gpr_names[i], val);
            else
                ImGui::TextDisabled("$%-4s %08X", s_gpr_names[i], val);
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

// ---------------------------------------------------------------------------
// Breakpoints window (PCSX-Redux style)
// ---------------------------------------------------------------------------

static char g_add_bp_buf[12] = "";

static void draw_breakpoints_window(Interconnect* inter) {
    if (!g_show_breakpoints) return;

    ImGui::SetNextWindowSize(ImVec2(380, 280), ImGuiCond_FirstUseEver);
    if (!ws_begin("Breakpoints", &g_show_breakpoints)) { ImGui::End(); return; }

    Debugger* dbg = &inter->debugger;

    if (dbg->breakpoint_count > 0) {
        static ImGuiTableFlags tflags =
            ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersOuter |
            ImGuiTableFlags_BordersV | ImGuiTableFlags_RowBg;

        if (ImGui::BeginTable("bptable", 4, tflags)) {
            ImGui::TableSetupColumn("#",      ImGuiTableColumnFlags_WidthFixed, 24.0f);
            ImGui::TableSetupColumn("Address",ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("Active", ImGuiTableColumnFlags_WidthFixed, 48.0f);
            ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();

            int to_remove = -1;
            for (uint32_t i = 0; i < dbg->breakpoint_count; i++) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::Text("%d", (int)i);

                ImGui::TableNextColumn();
                // Clicking the address jumps disasm there
                char label[32];
                snprintf(label, sizeof(label), "%08X##bp%d", dbg->breakpoints[i], (int)i);
                if (ImGui::Button(label)) {
                    g_disasm_view_addr = dbg->breakpoints[i];
                    g_disasm_follow_pc = false;
                    g_show_disasm = true;
                }

                ImGui::TableNextColumn();
                ImGui::PushID((int)i);
                ImGui::Checkbox("##en", &dbg->bp_enabled[i]);
                ImGui::PopID();

                ImGui::TableNextColumn();
                ImGui::PushID((int)(i + 1000));
                if (ImGui::SmallButton("Delete")) to_remove = (int)i;
                ImGui::PopID();
            }
            ImGui::EndTable();

            if (to_remove >= 0)
                debugger_remove_breakpoint(dbg, dbg->breakpoints[to_remove]);
        }
    } else {
        ImGui::TextDisabled("No breakpoints.");
    }

    ImGui::Separator();
    ImGui::Text("Add:"); ImGui::SameLine();
    ImGui::SetNextItemWidth(110.0f);
    ImGui::InputText("##bpaddr", g_add_bp_buf, sizeof(g_add_bp_buf),
                     ImGuiInputTextFlags_CharsHexadecimal);
    ImGui::SameLine();
    if (ImGui::Button("Add BP")) {
        char* end;
        uint32_t addr = (uint32_t)strtoul(g_add_bp_buf, &end, 16);
        if (end != g_add_bp_buf && *end == '\0')
            debugger_add_breakpoint(dbg, addr);
    }
    ImGui::End();
}

// ---------------------------------------------------------------------------
// Disassembly window
// ---------------------------------------------------------------------------

static void draw_disasm_window(Cpu* cpu, Interconnect* inter) {
    if (!g_show_disasm) return;

    ImGui::SetNextWindowSize(ImVec2(480, 560), ImGuiCond_FirstUseEver);
    if (!ws_begin("Disassembly", &g_show_disasm)) { ImGui::End(); return; }

    if (!cpu || !inter) { ImGui::TextDisabled("Not initialized"); ImGui::End(); return; }

    Debugger* dbg = &inter->debugger;

    // --- Toolbar ---
    bool paused = dbg->paused;

    if (!paused) {
        if (ImGui::Button("Pause")) dbg->paused = true;
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.2f, 0.6f, 0.2f, 1.0f));
        if (ImGui::Button(" Run  ")) { dbg->paused = false; g_disasm_follow_pc = true; }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button("Step")) { g_step_pending = true; }
        ImGui::SameLine();
        if (ImGui::Button("Go to PC")) {
            g_disasm_view_addr = cpu->current_pc;
            g_scroll_to_pc = true;
        }
    }

    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, ZS_WARN);
    ImGui::Text("  PC: %08X", cpu->current_pc);
    ImGui::PopStyleColor();

    ImGui::SameLine(0, 20);
    ImGui::Checkbox("Follow PC", &g_disasm_follow_pc);

    ImGui::Separator();

    // Tab bar: Live Disasm | Exec Trace
    if (ImGui::BeginTabBar("##disasm_tabs")) {

    if (ImGui::BeginTabItem("Live Disasm")) {

    // Auto-follow PC when running
    if (!dbg->paused && g_disasm_follow_pc)
        g_disasm_view_addr = (cpu->current_pc > 32 * 4) ? (cpu->current_pc - 32 * 4) : 0;

    // Disasm list — show 128 instructions starting from g_disasm_view_addr
    const int ROWS = 128;
    const float footer_h = ImGui::GetFrameHeightWithSpacing() + 8.0f;
    ImGui::BeginChild("##disasmlist", ImVec2(0.0f, -footer_h), false,
                      ImGuiWindowFlags_HorizontalScrollbar);

    ImGuiListClipper clipper;
    clipper.Begin(ROWS);

    // Scroll to PC row when requested
    if (g_scroll_to_pc || (!dbg->paused && g_disasm_follow_pc)) {
        uint32_t pc_row = (cpu->current_pc >= g_disasm_view_addr)
                          ? (cpu->current_pc - g_disasm_view_addr) / 4 : 0;
        if (pc_row < (uint32_t)ROWS) {
            float row_height = ImGui::GetTextLineHeightWithSpacing();
            ImGui::SetScrollY(pc_row * row_height - ImGui::GetWindowHeight() * 0.4f);
        }
        g_scroll_to_pc = false;
    }

    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++) {
            uint32_t addr = g_disasm_view_addr + (uint32_t)(row * 4);
            uint32_t raw  = interconnect_load32(inter, addr);
            const char* dis = disassemble_mips(raw, addr);

            bool is_pc = (addr == cpu->current_pc);
            bool has_bp = dbg_has_bp(dbg, addr);
            bool bp_en  = has_bp && dbg_bp_enabled(dbg, addr);

            // Row highlight: draw background rect directly into window draw list
            if (is_pc) {
                ImVec2 rmin = ImGui::GetCursorScreenPos();
                rmin.x = ImGui::GetWindowPos().x + ImGui::GetScrollX();
                ImVec2 rmax = { rmin.x + ImGui::GetWindowWidth(),
                                rmin.y + ImGui::GetTextLineHeightWithSpacing() };
                ImGui::GetWindowDrawList()->AddRectFilled(rmin, rmax, ImGui::GetColorU32(ImVec4(ZS_WARN.x, ZS_WARN.y, ZS_WARN.z, 0.22f)));
            } else if (has_bp && bp_en) {
                ImVec2 rmin = ImGui::GetCursorScreenPos();
                rmin.x = ImGui::GetWindowPos().x + ImGui::GetScrollX();
                ImVec2 rmax = { rmin.x + ImGui::GetWindowWidth(),
                                rmin.y + ImGui::GetTextLineHeightWithSpacing() };
                ImGui::GetWindowDrawList()->AddRectFilled(rmin, rmax, ImGui::GetColorU32(ImVec4(ZS_CRIT.x, ZS_CRIT.y, ZS_CRIT.z, 0.20f)));
            }

            // BP marker (clickable dot)
            ImGui::PushID(row);
            if (has_bp) {
                ImVec4 dot_col = bp_en ? ImVec4(1.0f,0.25f,0.25f,1.0f)
                                       : ImVec4(0.5f,0.25f,0.25f,1.0f);
                ImGui::PushStyleColor(ImGuiCol_Text, dot_col);
                if (ImGui::SmallButton("●")) dbg_toggle_bp(dbg, addr);
                ImGui::PopStyleColor();
            } else {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.3f,0.3f,0.3f,1.0f));
                if (ImGui::SmallButton("·")) debugger_add_breakpoint(dbg, addr);
                ImGui::PopStyleColor();
            }
            ImGui::PopID();

            ImGui::SameLine();

            // Arrow + address + disasm
            if (is_pc) {
                ImGui::PushStyleColor(ImGuiCol_Text, g_theme_light ? ZS_TEXT : ZS_WARN);
                ImGui::Text("▶ %08X  %08X  %s", addr, raw, dis);
                ImGui::PopStyleColor();
            } else {
                ImGui::Text("  %08X  %08X  %s", addr, raw, dis);
            }
        }
    }
    clipper.End();
    ImGui::EndChild();

    // Footer: Go-to address
    ImGui::Separator();
    ImGui::Text("Go to:"); ImGui::SameLine();
    ImGui::SetNextItemWidth(100.0f);
    if (ImGui::InputText("##goto", g_goto_addr_buf, sizeof(g_goto_addr_buf),
                         ImGuiInputTextFlags_CharsHexadecimal |
                         ImGuiInputTextFlags_EnterReturnsTrue)) {
        char* end;
        uint32_t addr = (uint32_t)strtoul(g_goto_addr_buf, &end, 16);
        if (end != g_goto_addr_buf) {
            g_disasm_view_addr = addr & ~3u;
            g_disasm_follow_pc = false;
            g_scroll_to_pc = true;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Go")) {
        char* end;
        uint32_t addr = (uint32_t)strtoul(g_goto_addr_buf, &end, 16);
        if (end != g_goto_addr_buf) {
            g_disasm_view_addr = addr & ~3u;
            g_disasm_follow_pc = false;
            g_scroll_to_pc = true;
        }
    }

    ImGui::EndTabItem(); // Live Disasm

    } // BeginTabItem "Live Disasm"

    // -------------------------------------------------------------------------
    // Exec Trace tab — ring buffer of last EXEC_TRACE_SIZE executed instructions
    // -------------------------------------------------------------------------
    if (ImGui::BeginTabItem("Exec Trace")) {
        uint32_t count = cpu->exec_trace_count;
        uint32_t head  = cpu->exec_trace_head;
        uint32_t start = (head - count) & (EXEC_TRACE_SIZE - 1);

        // Buttons row
        if (ImGui::Button("Dump to file")) {
            cpu_dump_exec_trace(cpu, "logs/exec_trace.log");
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(%u entries)", count);
        ImGui::Separator();

        ImGui::BeginChild("##tracelist", ImVec2(0, 0), false,
                          ImGuiWindowFlags_HorizontalScrollbar);

        ImGuiListClipper tc;
        tc.Begin((int)count);
        while (tc.Step()) {
            for (int row = tc.DisplayStart; row < tc.DisplayEnd; row++) {
                uint32_t idx = (start + (uint32_t)row) & (EXEC_TRACE_SIZE - 1);
                uint32_t pc  = cpu->exec_trace_pc[idx];
                uint32_t ins = cpu->exec_trace_instr[idx];
                const char* dis = disassemble_mips(ins, pc);
                bool is_last = ((uint32_t)row == count - 1);

                if (is_last) {
                    ImVec2 rmin = ImGui::GetCursorScreenPos();
                    rmin.x = ImGui::GetWindowPos().x;
                    ImVec2 rmax = { rmin.x + ImGui::GetWindowWidth(),
                                    rmin.y + ImGui::GetTextLineHeightWithSpacing() };
                    ImGui::GetWindowDrawList()->AddRectFilled(rmin, rmax, ImGui::GetColorU32(ImVec4(ZS_WARN.x, ZS_WARN.y, ZS_WARN.z, 0.32f)));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.6f, 0.2f, 1.0f));
                    ImGui::Text(">>> [%4u] %08X  %08X  %s", row, pc, ins, dis ? dis : "?");
                    ImGui::PopStyleColor();
                } else {
                    ImGui::TextDisabled("    [%4u] %08X  %08X  %s", row, pc, ins, dis ? dis : "?");
                }
            }
        }
        tc.End();

        // Auto-scroll to bottom (most recent instruction)
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f)
            ImGui::SetScrollHereY(1.0f);

        ImGui::EndChild();
        ImGui::EndTabItem(); // Exec Trace
    }

    ImGui::EndTabBar();
    } // BeginTabBar

    ImGui::End();
}

// ---------------------------------------------------------------------------
// SPU Debug window
// ---------------------------------------------------------------------------

static const char* s_adsr_state_names[] = {
    "Attack", "Decay", "Sustain", "Release", "Stopped"
};

static void draw_spu_debug_window(Spu* spu) {
    if (!g_show_spu || !spu) return;

    ImGui::SetNextWindowSize(ImVec2(540, 620), ImGuiCond_FirstUseEver);
    if (!ws_begin("SPU Debug", &g_show_spu)) { ImGui::End(); return; }

    card_header("SPU 24-Voice Synthesizer Engine", ZS_AUDIO);

    if (ImGui::CollapsingHeader("Audio Output", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Text("Peak L: %d  Peak R: %d", spu->peak_level_left, spu->peak_level_right);

        const float meter_w = 200.0f;
        const float meter_h = 16.0f;
        float max_peak = 32767.0f;

        ImGui::Text("L: "); ImGui::SameLine();
        float level_l = (float)spu->peak_level_left / max_peak;
        ImGui::ProgressBar(level_l, ImVec2(meter_w, meter_h), "");

        ImGui::Text("R: "); ImGui::SameLine();
        float level_r = (float)spu->peak_level_right / max_peak;
        ImGui::ProgressBar(level_r, ImVec2(meter_w, meter_h), "");

        ImGui::Separator();
        ImGui::Text("Buffer: %d / %d samples", spu->sample_buf_count, SPU_SAMPLE_BUFFER_SIZE);
        ImGui::Text("Total generated: %u", spu->total_samples_generated);
        ImGui::Text("Key-On events: %u", spu->total_key_on_events);
        ImGui::Text("Control: 0x%04X  Status: 0x%04X", spu->control, spu->status);
        ImGui::Text("Main Vol: L=%d R=%d", spu->main_vol_left, spu->main_vol_right);
        ImGui::Text("Muted: %s", spu->muted ? "Yes" : "No");
        ImGui::Text("SPU Enabled: %s", (spu->control & SPU_CTRL_ENABLE) ? "Yes" : "No");
    }

    if (ImGui::CollapsingHeader("Voices (24)", ImGuiTreeNodeFlags_DefaultOpen)) {
        static ImGuiTableFlags flags =
            ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg |
            ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY;

        if (ImGui::BeginTable("spu_voices", 7, flags, ImVec2(0, 250))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 30);
            ImGui::TableSetupColumn("Phase", ImGuiTableColumnFlags_WidthFixed, 70);
            ImGui::TableSetupColumn("Pitch", ImGuiTableColumnFlags_WidthFixed, 50);
            ImGui::TableSetupColumn("Vol L", ImGuiTableColumnFlags_WidthFixed, 60);
            ImGui::TableSetupColumn("Vol R", ImGuiTableColumnFlags_WidthFixed, 60);
            ImGui::TableSetupColumn("Env", ImGuiTableColumnFlags_WidthFixed, 60);
            ImGui::TableSetupColumn("Start", ImGuiTableColumnFlags_WidthFixed, 70);
            ImGui::TableHeadersRow();

            for (int v = 0; v < NUM_VOICES; v++) {
                SpuVoice* voice = &spu->voices[v];
                bool active = voice->on;

                if (!active && !ImGui::GetIO().KeyShift) continue;

                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::Text("%d", v);

                ImGui::TableNextColumn();
                if (active)
                    ImGui::TextColored(ZS_OK, "%s", s_adsr_state_names[voice->adsr_state & 0x7]);
                else
                    ImGui::TextDisabled("Off");

                ImGui::TableNextColumn();
                ImGui::Text("%u", voice->pitch);

                ImGui::TableNextColumn();
                ImGui::Text("0x%04X", voice->volume_left);

                ImGui::TableNextColumn();
                ImGui::Text("0x%04X", voice->volume_right);

                ImGui::TableNextColumn();
                ImGui::Text("%d", voice->adsr_volume);

                ImGui::TableNextColumn();
                ImGui::Text("0x%04X", voice->start_address);
            }
            ImGui::EndTable();
        }
        ImGui::TextDisabled("Hold Shift to show inactive voices");
    }

    if (ImGui::CollapsingHeader("Transfer / DMA")) {
        const char* mode_names[] = { "Stopped", "Manual Write", "DMA Write", "DMA Read" };
        int mode = (spu->control >> 4) & 0x03;
        ImGui::Text("Transfer mode: %s", mode_names[mode]);
        ImGui::Text("Transfer addr: 0x%04X (reg)  0x%06X (byte)", spu->transfer_addr_reg, spu->transfer_addr);
        ImGui::Text("IRQ addr: 0x%04X  IRQ flag: %s", spu->irq_addr, spu->irq9_flag ? "Yes" : "No");
    }

    if (ImGui::CollapsingHeader("Reverb")) {
        ImGui::Text("Base: 0x%04X  Enabled: %s", spu->reverb_base,
                    (spu->control & SPU_CTRL_REVERB_ENABLE) ? "Yes" : "No");
        ImGui::Text("Vol L: %d  Vol R: %d", spu->reverb_vol_left, spu->reverb_vol_right);
        ImGui::Text("Current addr: %u", spu->reverb_current_addr);
    }

    ImGui::End();
}

// ---------------------------------------------------------------------------
// Lua Console window
// ---------------------------------------------------------------------------

static void draw_lua_console_window(void) {
    if (!g_show_lua_console) return;

    ImGui::SetNextWindowSize(ImVec2(640, 520), ImGuiCond_FirstUseEver);
    if (!ws_begin("Lua Console", &g_show_lua_console)) { ImGui::End(); return; }

    static char path_buf[256] = "scripts/mdec_handoff.lua";
    ImGui::SetNextItemWidth(-140.0f);
    ImGui::InputText("##script_path", path_buf, sizeof(path_buf));
    ImGui::SameLine();
    if (ImGui::Button("Load & Run", ImVec2(120, 0))) {
        lua_debug_run_file(path_buf);
    }

    ImGui::Separator();

    static char scratch[4096] = "print(\"hello from lua\")";
    ImGui::TextUnformatted("Script (inline):");
    ImGui::InputTextMultiline("##scratch", scratch, sizeof(scratch), ImVec2(-1, 140));
    if (ImGui::Button("Run", ImVec2(80, 0))) {
        lua_debug_run_string(scratch);
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear Console")) {
        lua_debug_console_clear();
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Console:");
    ImGui::BeginChild("##lua_console_out", ImVec2(0, 0), true,
                       ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::TextUnformatted(lua_debug_console_text());
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
        ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();

    ImGui::End();
}

// ---------------------------------------------------------------------------
// VRAM Viewer window
// ---------------------------------------------------------------------------

// VRAM viewer state — mirrors PCSX-Redux's vram-viewer widget controls.
static VramViewParams g_vram_view = { VRAM_VIEW_16BPP, 0, false, false, 0, 0, false };
static float  g_vram_zoom     = 1.0f;
static ImVec2 g_vram_pan      = ImVec2(0, 0);   // in VRAM pixels, top-left of view
static bool   g_vram_grid     = false;          // 16x16 pixel grid
static bool   g_vram_tpage    = true;           // 64x256 texture-page grid
static bool   g_vram_magnify  = false;
static float  g_vram_mag_amt  = 6.0f;
static float  g_vram_mag_rad  = 120.0f;
static bool   g_vram_show_disp = true;          // outline the active display area

bool debug_ui_vram_viewer_open(void) { return g_show_vram_viewer; }

/* Whether the viewer was drawn this frame. The renderer runs its decode pass (a
 * 1024x512 fullscreen draw on the GPU thread) only while the params it is
 * handed say enabled, so this frame's answer travels with the params: true from
 * draw_vram_viewer_window(), false from vram_view_publish_hidden() on every
 * frame that did not draw it, the gameplay shell included. Pushed every frame
 * rather than on change, so a backend that has just been switched in cannot
 * keep a stale "enabled" from before the switch. */
static bool g_vram_viewer_drawn = false;

static void vram_view_publish_hidden(Interconnect* inter) {
    if (!inter || g_vram_viewer_drawn) return;
    g_vram_view.enabled = false;
    renderer_set_vram_view_params(&inter->gpu.renderer, &g_vram_view);
}

static void draw_vram_viewer_window(Renderer* renderer, Interconnect* inter) {
    if (!g_show_vram_viewer || !renderer) return;

    g_vram_view.enabled = true;
    g_vram_viewer_drawn = true;
    renderer_set_vram_view_params(renderer, &g_vram_view);
    GfxTexHandle tex = renderer_get_vram_viewer_texture(renderer);

    ImGui::SetNextWindowSize(ImVec2(1060, 620), ImGuiCond_FirstUseEver);
    if (ws_begin("VRAM Viewer", &g_show_vram_viewer)) {
        card_header("PSX VRAM 1MB Framebuffer (1024x512)", ZS_DATA);
        // --- Toolbar -------------------------------------------------------
        const char* modes[] = { "4 bpp (CLUT)", "8 bpp (CLUT)", "16 bpp", "24 bpp" };
        int mode = (int)g_vram_view.mode;
        ImGui::SetNextItemWidth(130);
        if (ImGui::Combo("##mode", &mode, modes, IM_ARRAYSIZE(modes)))
            g_vram_view.mode = (VramViewMode)mode;

        if (g_vram_view.mode == VRAM_VIEW_24BPP) {
            ImGui::SameLine(); ImGui::SetNextItemWidth(90);
            ImGui::SliderInt("shift", &g_vram_view.shift24, 0, 3);
        }
        if (g_vram_view.mode == VRAM_VIEW_4BPP || g_vram_view.mode == VRAM_VIEW_8BPP) {
            int cx = g_vram_view.clut_x, cy = g_vram_view.clut_y;
            ImGui::SameLine(); ImGui::SetNextItemWidth(70);
            if (ImGui::DragInt("clut x", &cx, 1, 0, 1023)) g_vram_view.clut_x = (uint16_t)cx;
            ImGui::SameLine(); ImGui::SetNextItemWidth(70);
            if (ImGui::DragInt("clut y", &cy, 1, 0, 511))  g_vram_view.clut_y = (uint16_t)cy;
        }

        ImGui::SameLine(); ImGui::Checkbox("Grey", &g_vram_view.greyscale);
        ImGui::SameLine(); ImGui::Checkbox("Mask", &g_vram_view.show_alpha);
        ImGui::SameLine(); ImGui::Checkbox("Grid", &g_vram_grid);
        ImGui::SameLine(); ImGui::Checkbox("TPage", &g_vram_tpage);
        ImGui::SameLine(); ImGui::Checkbox("Display", &g_vram_show_disp);
        ImGui::SameLine(); ImGui::Checkbox("Magnify", &g_vram_magnify);

        ImGui::SetNextItemWidth(120);
        ImGui::SliderFloat("zoom", &g_vram_zoom, 0.25f, 8.0f, "%.2fx");
        ImGui::SameLine();
        if (ImGui::Button("Fit")) { g_vram_zoom = 0.0f; g_vram_pan = ImVec2(0, 0); }
        if (g_vram_magnify) {
            ImGui::SameLine(); ImGui::SetNextItemWidth(90);
            ImGui::SliderFloat("lens", &g_vram_mag_amt, 2.0f, 16.0f, "%.0fx");
        }

        // --- Image ---------------------------------------------------------
        // Everything below is guarded rather than early-returned: this runs
        // inside the DockHost's Begin/End pair, so bailing out of the function
        // here would leave ImGui's window stack unbalanced (which hangs the
        // frame instead of failing loudly).
        ImVec2 avail = ImGui::GetContentRegionAvail();
        bool drawable = (avail.x >= 16.0f && avail.y >= 16.0f && tex != 0);
        if (!tex) ImGui::TextDisabled("VRAM not ready");
        if (drawable) {
        if (g_vram_zoom <= 0.0f) g_vram_zoom = avail.x / 1024.0f;   // "Fit" request

        // Visible VRAM rect, derived from zoom/pan and clamped inside VRAM.
        float view_w = avail.x / g_vram_zoom;
        float view_h = avail.y / g_vram_zoom;
        if (view_w > 1024.0f) view_w = 1024.0f;
        if (view_h > 512.0f)  view_h = 512.0f;
        if (g_vram_pan.x > 1024.0f - view_w) g_vram_pan.x = 1024.0f - view_w;
        if (g_vram_pan.y > 512.0f  - view_h) g_vram_pan.y = 512.0f  - view_h;
        if (g_vram_pan.x < 0) g_vram_pan.x = 0;
        if (g_vram_pan.y < 0) g_vram_pan.y = 0;

        ImVec2 img_size = ImVec2(view_w * g_vram_zoom, view_h * g_vram_zoom);
        ImVec2 origin   = ImGui::GetCursorScreenPos();

        // No v flip: unlike display_texture (an FBO the GL rasterizer writes in
        // y-up clip space), the viewer texture is a straight CPU upload of VRAM
        // rows 0..511 in order, so v=0 already is VRAM y=0. The old viewer
        // passed (0,1)-(1,0) here and showed all of VRAM upside down.
        ImVec2 uv0 = ImVec2(g_vram_pan.x / 1024.0f, g_vram_pan.y / 512.0f);
        ImVec2 uv1 = ImVec2((g_vram_pan.x + view_w) / 1024.0f,
                            (g_vram_pan.y + view_h) / 512.0f);
        ImGui::Image((void*)(intptr_t)tex, img_size, uv0, uv1);

        bool hovered = ImGui::IsItemHovered();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(origin, ImVec2(origin.x + img_size.x, origin.y + img_size.y), true);

        // Texture-page grid (64 halfwords wide, 256 tall — the GP0 tpage unit).
        if (g_vram_tpage) {
            const ImU32 col = IM_COL32(230, 230, 230, 90);
            for (float x = 0; x <= 1024.0f; x += 64.0f) {
                float sx = origin.x + (x - g_vram_pan.x) * g_vram_zoom;
                if (sx >= origin.x && sx <= origin.x + img_size.x)
                    dl->AddLine(ImVec2(sx, origin.y), ImVec2(sx, origin.y + img_size.y), col);
            }
            for (float y = 0; y <= 512.0f; y += 256.0f) {
                float sy = origin.y + (y - g_vram_pan.y) * g_vram_zoom;
                if (sy >= origin.y && sy <= origin.y + img_size.y)
                    dl->AddLine(ImVec2(origin.x, sy), ImVec2(origin.x + img_size.x, sy), col);
            }
        }
        // Fine pixel grid — only legible once a VRAM pixel is several screen px.
        if (g_vram_grid && g_vram_zoom >= 3.0f) {
            const ImU32 col = IM_COL32(128, 128, 128, 70);
            for (float x = floorf(g_vram_pan.x); x <= g_vram_pan.x + view_w; x += 1.0f) {
                float sx = origin.x + (x - g_vram_pan.x) * g_vram_zoom;
                dl->AddLine(ImVec2(sx, origin.y), ImVec2(sx, origin.y + img_size.y), col);
            }
            for (float y = floorf(g_vram_pan.y); y <= g_vram_pan.y + view_h; y += 1.0f) {
                float sy = origin.y + (y - g_vram_pan.y) * g_vram_zoom;
                dl->AddLine(ImVec2(origin.x, sy), ImVec2(origin.x + img_size.x, sy), col);
            }
        }
        // Active display area, straight from CRTC state.
        if (g_vram_show_disp && inter) {
            float dx = (float)inter->gpu.crtc.display_vram_x;
            float dy = (float)inter->gpu.crtc.display_vram_y;
            float dw = (float)inter->gpu.crtc.display_width;
            float dh = (float)inter->gpu.crtc.display_height;
            /* 24bpp packs 3 bytes per pixel, so the area covers fewer VRAM
             * halfword columns than it has pixels. */
            if (inter->gpu.display_depth == D24Bits) dw = dw * 3.0f / 2.0f;
            ImVec2 p0 = ImVec2(origin.x + (dx - g_vram_pan.x) * g_vram_zoom,
                               origin.y + (dy - g_vram_pan.y) * g_vram_zoom);
            ImVec2 p1 = ImVec2(p0.x + dw * g_vram_zoom, p0.y + dh * g_vram_zoom);
            dl->AddRect(p0, p1, IM_COL32(255, 200, 0, 200), 0.0f, 0, 2.0f);
        }
        dl->PopClipRect();

        // --- Interaction ---------------------------------------------------
        if (hovered) {
            ImGuiIO& io = ImGui::GetIO();
            ImVec2 m = io.MousePos;
            float vx = g_vram_pan.x + (m.x - origin.x) / g_vram_zoom;
            float vy = g_vram_pan.y + (m.y - origin.y) / g_vram_zoom;
            int ix = (int)vx, iy = (int)vy;

            // Wheel zooms about the cursor so the pixel under it stays put.
            if (io.MouseWheel != 0.0f) {
                float old = g_vram_zoom;
                g_vram_zoom *= (io.MouseWheel > 0) ? 1.25f : 0.8f;
                if (g_vram_zoom < 0.25f) g_vram_zoom = 0.25f;
                if (g_vram_zoom > 32.0f) g_vram_zoom = 32.0f;
                if (g_vram_zoom != old) {
                    g_vram_pan.x = vx - (m.x - origin.x) / g_vram_zoom;
                    g_vram_pan.y = vy - (m.y - origin.y) / g_vram_zoom;
                }
            }
            // Drag pans.
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                ImVec2 d = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
                ImGui::ResetMouseDragDelta(ImGuiMouseButton_Left);
                g_vram_pan.x -= d.x / g_vram_zoom;
                g_vram_pan.y -= d.y / g_vram_zoom;
            }
            // Right-click picks the CLUT position for the indexed modes.
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) &&
                ix >= 0 && ix < 1024 && iy >= 0 && iy < 512) {
                g_vram_view.clut_x = (uint16_t)ix;
                g_vram_view.clut_y = (uint16_t)iy;
            }

            if (g_vram_magnify) {
                ImGui::BeginTooltip();
                float r = g_vram_mag_rad;
                float span = r / (g_vram_zoom * g_vram_mag_amt);  // VRAM px shown
                ImVec2 c0 = ImVec2((vx - span) / 1024.0f, (vy - span) / 512.0f);
                ImVec2 c1 = ImVec2((vx + span) / 1024.0f, (vy + span) / 512.0f);
                ImGui::Image((void*)(intptr_t)tex, ImVec2(r * 2, r * 2), c0, c1);
                ImGui::EndTooltip();
            }

            // Exact pixel readout, straight from the CPU-side VRAM buffer —
            // no GL readback, so it is the real emulated value.
            if (inter && ix >= 0 && ix < 1024 && iy >= 0 && iy < 512) {
                const uint16_t* v = (const uint16_t*)inter->gpu.vram.data;
                uint16_t raw = v[(size_t)iy * 1024 + ix];
                const uint8_t* bytes = (const uint8_t*)v;
                size_t boff = ((size_t)iy * 1024 + ix) * 2;
                ImGui::Text("(%4d,%3d)  raw=0x%04X  555=(%2u,%2u,%2u) mask=%u  bytes=%02X %02X"
                            "  24bpp=(%3u,%3u,%3u)  tpage=(%d,%d)",
                            ix, iy, raw,
                            (unsigned)(raw & 0x1F), (unsigned)((raw >> 5) & 0x1F),
                            (unsigned)((raw >> 10) & 0x1F), (unsigned)((raw >> 15) & 1),
                            bytes[boff], bytes[boff + 1],
                            bytes[boff], bytes[boff + 1],
                            (boff + 2 < 1024u * 512u * 2u) ? bytes[boff + 2] : 0,
                            ix / 64, iy / 256);
            }
        } else {
            ImGui::Text("view=(%.0f,%.0f) %.0fx%.0f @ %.2fx   —   wheel: zoom, drag: pan, "
                        "right-click: set CLUT",
                        g_vram_pan.x, g_vram_pan.y, view_w, view_h, g_vram_zoom);
        }
        }  // if (drawable)
    }
    ImGui::End();
}

// ---------------------------------------------------------------------------
// PS1 Display window
// ---------------------------------------------------------------------------

// Draw the emulated screen into `avail`, letterboxed at 4:3 and placed by the
// GP1(07) scanline range. Both shells call this: the debug stage puts it in a
// dock node, the gameplay shell gives it the whole window.
/* Where the last draw_scanout() put the picture, in screen coordinates, and the
 * part of the texture it shows. The gameplay shell reads it to fill the side
 * bars with light taken from the frame and to place its overlay in the bars. */
struct ScanoutBox { bool valid; ImVec2 p0, p1, uv0, uv1; ImTextureID tex; };
static ScanoutBox g_scanout = { false, ImVec2(0, 0), ImVec2(0, 0), ImVec2(0, 0), ImVec2(0, 0), 0 };

/* How the finished picture is put in the window. Host presentation only: the
 * emulated frame, its size and its timing are the same whatever is chosen here.
 *   aspect   4:3 is what a PS1 drew for (a 4:3 set, whatever the pixel count);
 *            "fill" stretches to the window; 16:9 is a 16:9 box, for a TV set
 *            to stretch and, later, for a widescreen-rendered game.
 *   integer  every emulated scanline the same whole number of host pixels, so
 *            the picture has no uneven rows; the width follows the aspect and is
 *            not a whole multiple, because PS1 pixels are not square.
 *   linear   bilinear instead of nearest when the picture is scaled.
 * Kept in zs1_video.txt beside zs1_theme.txt. */
enum { VID_ASPECT_4_3 = 0, VID_ASPECT_FILL, VID_ASPECT_16_9, VID_ASPECT_COUNT };
static const char* const g_vid_aspect_names[VID_ASPECT_COUNT] = { "4:3", "Fill", "16:9" };
static const char* const g_vid_aspect_subs[VID_ASPECT_COUNT]  = { "as on a TV", "stretch to the window", "wide box" };
static int  g_vid_aspect  = VID_ASPECT_4_3;
static bool g_vid_integer = false;
static bool g_vid_linear  = false;
static int  g_vid_scale   = 1;       /* internal resolution, Vulkan only: 1..16 (the menu offers 1..9) */
static int  g_vid_renderer = -1;     /* the renderer to start on: -1 not chosen yet, else GfxBackendType */
/* Dither: VID_DITHER_AUTO is the console's pattern at 1x and none above it,
 * where a pattern in PS1 pixels reads as a coarse grid; the other three are
 * GFX_DITHER_* plus one, as chosen. */
enum { VID_DITHER_AUTO = 0, VID_DITHER_CONSOLE, VID_DITHER_FINE, VID_DITHER_OFF, VID_DITHER_COUNT };
static int  g_vid_dither  = VID_DITHER_AUTO;
static int vid_dither_style(void) {
    if (g_vid_dither == VID_DITHER_AUTO) return g_vid_scale > 1 ? GFX_DITHER_OFF : GFX_DITHER_CONSOLE;
    return g_vid_dither - 1;
}
static bool g_vid_loaded  = false;
static const char* const ZS_VIDEO_FILE = "zs1_video.txt";

/* Defined further down, next to the HUD switches they also keep. */
static void video_settings_load(void);
static void video_settings_save(void);

/* The saved internal resolution, for main.c to build the renderer with: the
 * setting has to be known before the first frame, and a change after that goes
 * through the renderer switch. */
extern "C" uint32_t debug_ui_internal_scale(void) {
    if (!g_vid_loaded) video_settings_load();
    return (uint32_t)g_vid_scale;
}

/* The renderer chosen in a menu on an earlier run, or -1. ZS1_GFX still wins. */
extern "C" int debug_ui_saved_backend(void) {
    if (!g_vid_loaded) video_settings_load();
    return g_vid_renderer;
}

static void draw_scanout(GfxTexHandle texture_id, Interconnect* inter, ImVec2 avail) {
    g_scanout.valid = false;
    if (!g_vid_loaded) video_settings_load();
    {
        if (texture_id && inter) {
            uint16_t vw = inter->gpu.crtc.display_width  > 0 ? inter->gpu.crtc.display_width  : 320;
            uint16_t vh = inter->gpu.crtc.display_height > 0 ? inter->gpu.crtc.display_height : 240;

            renderer_set_scanout_filter(&inter->gpu.renderer, g_vid_linear);
            renderer_set_dither_style(&inter->gpu.renderer, vid_dither_style());
            texture_id = renderer_get_scanout_texture(&inter->gpu.renderer);
            float u0 = 0.0f, u1 = (float)vw / 1024.0f;
            float v0 = 0.0f, v1 = (float)vh / 512.0f;

            const bool pal        = (inter->gpu.vmode == Pal);
            const int  visible_h  = pal ? 256  : 224;

            /* The box the picture fills. 4:3 by default — a PS1 always drew for a
             * 4:3 TV, whatever its pixel count — or the chosen one. */
            const float psx_aspect = g_vid_aspect == VID_ASPECT_16_9 ? 16.0f / 9.0f
                                   : g_vid_aspect == VID_ASPECT_FILL ? avail.x / (avail.y > 1.0f ? avail.y : 1.0f)
                                   : 4.0f / 3.0f;
            float disp_w, disp_h;
            if (avail.x / avail.y > psx_aspect) {
                disp_h = avail.y;
                disp_w = disp_h * psx_aspect;
            } else {
                disp_w = avail.x;
                disp_h = disp_w / psx_aspect;
            }
            /* Integer scale: the largest whole number of host pixels per visible
             * scanline that fits, counted in framebuffer pixels so a HiDPI scale
             * does not break it. Too small a window for even 1x keeps the fit. */
            if (g_vid_integer && g_vid_aspect != VID_ASPECT_FILL) {
                const float fbs = ImGui::GetIO().DisplayFramebufferScale.y > 0.0f
                                ? ImGui::GetIO().DisplayFramebufferScale.y : 1.0f;
                const int n = (int)floorf(disp_h * fbs / (float)visible_h);
                if (n >= 1) {
                    disp_h = (float)(n * visible_h) / fbs;
                    disp_w = disp_h * psx_aspect;
                }
            }
            float pad_x = floorf((avail.x - disp_w) * 0.5f);
            float pad_y = floorf((avail.y - disp_h) * 0.5f);

            /* The scale is a property of the TV, not of the current range.
             *
             * GP1(07) gives Y1/Y2 as scanline numbers relative to VSYNC, around a
             * middle scanline that DOCS/graphicsprocessingunitgpu.md:705 fixes at
             * 88h (NTSC) / A3h (PAL); :717-719 gives what a set actually shows
             * around it — 224 of the 240 NTSC lines, and 256 for PAL, the rest
             * being overscan or border. Filling the window with whatever Y2-Y1
             * happens to be instead made the scale follow the range, so every
             * change resized the whole picture: this game walks 240 -> 254 -> 236
             * -> 239 -> 240 lines during boot and each step looked like the image
             * jumping. Mapping the visible window to the window instead keeps one
             * scanline the same size always; a narrower range then shows a border
             * and a moved range moves, which is what the hardware does — and is
             * what makes GP1(07) screen shake (:720-722) come out as a shake. */
            const int  raster_mid = pal ? 0xA3 : 0x88;
            const int  visible_top = raster_mid - visible_h / 2;

            const int line_start = (int)inter->gpu.display_line_start;
            /* How tall the picture is *on screen* is the GP1(07) scanline range;
             * how many texture rows carry it is vh. The two are not the same
             * number — 480i puts 480 rows into the same 240 scanlines — so the
             * placement is done in scanlines and the texture is sampled by the
             * matching fraction. Using vh for both drew a 480-row frame at twice
             * the height and ran it off the bottom of the window. */
            int range = (int)inter->gpu.display_line_end - line_start;
            if (range <= 0) range = (int)vh > 0 ? (int)vh : 240;

            /* Lines above the visible window are lost to overscan, as on a set. */
            int skip = visible_top - line_start;
            if (skip < 0) skip = 0;
            if (skip > range) skip = range;

            const float line_h  = disp_h / (float)visible_h;
            const float top_off = (float)(line_start + skip - visible_top) * line_h;
            const float img_h   = (float)(range - skip) * line_h;

            if (img_h > 0.0f) {
                v0 = (float)vh * ((float)skip / (float)range) / 512.0f;
                ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + pad_x,
                                           ImGui::GetCursorPosY() + pad_y + top_off));
                ImGui::Image((void*)(intptr_t)texture_id, ImVec2(disp_w, img_h),
                             ImVec2(u0, v0), ImVec2(u1, v1));
                g_scanout.valid = true;
                g_scanout.p0  = ImGui::GetItemRectMin();
                g_scanout.p1  = ImGui::GetItemRectMax();
                g_scanout.uv0 = ImVec2(u0, v0);
                g_scanout.uv1 = ImVec2(u1, v1);
                g_scanout.tex = (ImTextureID)(intptr_t)texture_id;
            }
        } else if (texture_id) {
            // Fallback: show entire FBO Y-flipped
            ImGui::Image((void*)(intptr_t)texture_id, avail, ImVec2(0, 1), ImVec2(1, 0));
        } else {
            ImGui::TextDisabled("Display not ready");
        }
    }
}

static void gp_row(const char* k, const char* v, ImVec4 col);

/* The scanout is 4:3 and the panel is wide, so most of its width was black
 * letterbox. When there is room for it the spare width carries the numbers
 * that describe what is being scanned out, which the Display mode used to make
 * you read off the Pipeline cards. */
static void draw_display_info(Interconnect* inter, ImVec2 size) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, zs_mix(ZS_GROUND, ZS_PANEL, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * g_ui_scale, 10.0f * g_ui_scale));
    ImGui::BeginChild("##dispinfo", size, ImGuiChildFlags_AlwaysUseWindowPadding);
    micro_label("Scanout");
    if (inter && ImGui::BeginTable("dispinfo_t", 2, ImGuiTableFlags_SizingStretchProp)) {
        char b[64];
        const Gpu& g = inter->gpu;
        snprintf(b, sizeof(b), "%ux%u%s", g.crtc.display_width, g.crtc.display_height,
                 g.interlaced ? " i" : "");
        gp_row("Size", b, ZS_TEXT);
        snprintf(b, sizeof(b), "%s", g.display_depth == D24Bits ? "24 bpp" : "15 bpp");
        gp_row("Depth", b, ZS_TEXT);
        snprintf(b, sizeof(b), "%s  %.2f Hz", g.vmode == Pal ? "PAL" : "NTSC", nominal_hz(inter));
        gp_row("Mode", b, ZS_TEXT);
        snprintf(b, sizeof(b), "%u, %u", g.display_vram_x_start, g.display_vram_y_start);
        gp_row("VRAM origin", b, ZS_DATA);
        snprintf(b, sizeof(b), "%u - %u", g.display_line_start, g.display_line_end);
        gp_row("Lines", b, ZS_DATA);
        snprintf(b, sizeof(b), "%u", inter->field_count);
        gp_row("Field", b, ZS_FAINT);
        ImGui::EndTable();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

static void draw_ps1_display(GfxTexHandle texture_id, Interconnect* inter) {
    if (!g_show_display) return;

    ImGui::SetNextWindowSize(ImVec2(640, 480), ImGuiCond_FirstUseEver);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    if (ws_begin("PS1 Display", &g_show_display,
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImVec2 avail = ImGui::GetContentRegionAvail();
        const float side_w = 260.0f * g_ui_scale;
        const float need_w = avail.y * (4.0f / 3.0f) + side_w + 24.0f * g_ui_scale;
        if (avail.x >= need_w && avail.y >= 230.0f * g_ui_scale) {   /* six rows need ~230 px */
            /* The picture takes the left part at its 4:3 width; the info
             * column takes the rest, capped so it does not stretch. */
            float pic_w = avail.y * (4.0f / 3.0f);
            float info_w = avail.x - pic_w;
            if (info_w > side_w * 1.6f) info_w = side_w * 1.6f;
            ImVec2 origin = ImGui::GetCursorPos();
            draw_scanout(texture_id, inter, ImVec2(avail.x - info_w, avail.y));
            ImGui::SetCursorPos(ImVec2(origin.x + avail.x - info_w, origin.y));
            draw_display_info(inter, ImVec2(info_w, avail.y));
        } else {
            draw_scanout(texture_id, inter, avail);
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

// ---------------------------------------------------------------------------
// Machine bar — BIOS / disc / PC and the live vitals, always on screen.
// The numbers previously obtained by running a Lua script.
// ---------------------------------------------------------------------------

// A vital: uppercase micro-label, a tabular value, a thin fill bar underneath.
static void vital(const char* label, const char* value, ImVec4 vcol,
                  float frac, ImVec4 barcol) {
    /* Label, value and a hairline meter in a fixed 88 x 40 box, drawn rather than
     * laid out: the old version stacked a letter-spaced micro-label over a text line
     * over a bar, which is taller than the 52 px bar it sits in and wider than its
     * own column, and clipped both. Never noticed, because the group was positioned
     * off-screen (see the vitals code in draw_machine_bar). */
    const float s = g_ui_scale;
    ImFont* mono = g_font_mono ? g_font_mono : ImGui::GetFont();
    ImFont* ui   = g_font_ui   ? g_font_ui   : ImGui::GetFont();
    const float w = 88.0f * s, h = 40.0f * s;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    char up[48]; size_t n = 0;
    for (const char* q = label; *q && n < sizeof(up) - 1; ++q) up[n++] = (*q >= 'a' && *q <= 'z') ? (char)(*q - 32) : *q;
    up[n] = '\0';
    const float ls = mono->LegacySize * 0.74f;
    dl->PushClipRect(p, ImVec2(p.x + w, p.y + h), true);
    dl->AddText(mono, ls, p, ImGui::GetColorU32(ZS_FAINT), up);
    dl->AddText(ui, ui->LegacySize * 0.98f, ImVec2(p.x, p.y + ls + 2.0f * s), ImGui::GetColorU32(vcol), value);
    dl->PopClipRect();

    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    const float by = p.y + h - 3.0f * s, bw = w - 8.0f * s;
    dl->AddRectFilled(ImVec2(p.x, by), ImVec2(p.x + bw, by + 3.0f * s), ImGui::GetColorU32(ZS_LINE), 2.0f);
    dl->AddRectFilled(ImVec2(p.x, by), ImVec2(p.x + bw * frac, by + 3.0f * s), ImGui::GetColorU32(barcol), 2.0f);
    ImGui::Dummy(ImVec2(w, h));
}

/* Width a chip will take, so the machine bar can decide what fits before it
 * draws instead of running off the right edge of the window. */
static float chip_width(const char* label, const char* value) {
    char buf[160];
    snprintf(buf, sizeof(buf), "%s  %s", label, value);
    return ImGui::CalcTextSize(buf).x + ImGui::GetStyle().FramePadding.x * 2.0f;
}

static void chip(const char* label, const char* value) {
    char buf[160];
    snprintf(buf, sizeof(buf), "%s  %s", label, value);
    ImGui::PushStyleColor(ImGuiCol_Button, ZS_DOCK_BG);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ZS_DOCK_BG);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ZS_DOCK_BG);
    ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::Button(buf);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
}

/* The machine bar has room for a pill, not for a marketing string. These trim
 * the kernel's CPU model and the GL renderer down to what identifies the part:
 * "Intel(R) Core(TM) i9-14900HX" -> "Core i9-14900HX", and
 * "NVIDIA GeForce RTX 4060 Laptop GPU/PCIe/SSE2" -> "GeForce RTX 4060 Laptop GPU". */
static const char* host_short_cpu(void) {
    static char out[96];
    const HostInfo* h = host_info_get();
    const char* src = h->cpu_model;
    char tmp[96]; size_t o = 0;
    for (size_t i = 0; src[i] && o < sizeof(tmp) - 1; i++) {
        if (strncmp(src + i, "(R)", 3) == 0 || strncmp(src + i, "(TM)", 4) == 0) {
            i += (src[i + 1] == 'R') ? 2 : 3;
            continue;
        }
        if (strncmp(src + i, " CPU @", 6) == 0) break;
        tmp[o++] = src[i];
    }
    tmp[o] = '\0';
    const char* p = tmp;
    if (strncmp(p, "Intel ", 6) == 0) p += 6;
    else if (strncmp(p, "AMD ", 4) == 0) p += 4;
    snprintf(out, sizeof(out), "%s", p[0] ? p : "unknown CPU");
    return out;
}

static const char* host_short_gpu(void) {
    static char out[128];
    const HostInfo* h = host_info_get();
    const char* src = h->gl_renderer;
    if (strncmp(src, "NVIDIA ", 7) == 0) src += 7;
    snprintf(out, sizeof(out), "%s", src);
    char* slash = strchr(out, '/');
    if (slash) *slash = '\0';
    char* paren = strchr(out, '(');
    if (paren && paren > out) *(paren - 1) = '\0';
    return out;
}

static void draw_machine_bar(Cpu* cpu, Interconnect* inter) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, zs_mix(ZS_GROUND, ZS_PANEL, 0.85f));
    /* A phone is ~411 dp tall held sideways: the chrome (this bar, the mode bar,
     * the log strip) has to leave room for the panel, so on touch the bar is
     * 46 dp and its buttons are one line tall. The 52 is pixels on the desktop. */
    const float mbar_h = g_touch ? 46.0f * g_ui_scale : 52.0f;
    ImGui::BeginChild("##MachineBar", ImVec2(0, mbar_h), false, ImGuiWindowFlags_NoScrollbar);
    if (g_touch) ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.0f * g_ui_scale, 5.0f * g_ui_scale));

    // A flat surface with a hairline under it: the bar is chrome, not a feature.
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 p1 = ImVec2(p0.x + ImGui::GetContentRegionAvail().x, p0.y + mbar_h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, ImGui::GetColorU32(ZS_PANEL));
    dl->AddLine(ImVec2(p0.x, p1.y - 1.0f), ImVec2(p1.x, p1.y - 1.0f), ImGui::GetColorU32(ZS_LINE), 1.0f);

    // Brand + video-mode subtitle
    bool pal = inter && inter->gpu.vmode == Pal;
    double hz = 0.0;
    if (inter) {
        uint32_t cpf = gpu_cycles_per_frame(&inter->gpu);
        if (cpf) hz = (double)PSX_SYSCLK_HZ / (double)cpf;
    }
    /* The dock host has zero window padding, so without this the brand sat flush
     * against the window's left edge, and the chips against its top. */
    ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + 12.0f * g_ui_scale,
                               ImGui::GetCursorPosY() + 9.0f * g_ui_scale));
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, ZS_TEXT);
    ImGui::TextUnformatted("ZoniStation One [PSX]");
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, ZS_FAINT);
    ImGui::Text("%s  %.2f Hz", pal ? "PAL" : "NTSC", hz);
    ImGui::PopStyleColor();

    /* What fits is decided from measurements, in priority order: the controls
     * and the vitals are what the bar is for, then BIOS/disc/PC, and the host
     * pills go first when the window is narrow. Before this the row was drawn
     * unconditionally and the vitals were pushed past the right edge. */
    const float sp      = ImGui::GetStyle().ItemSpacing.x;
    const float win_w   = ImGui::GetWindowWidth();
    const float ctl_w   = 4.0f * 120.0f * g_ui_scale;     /* pause/run, menu, controls, gameplay */
    const float vit_w   = 5.0f * 96.0f * g_ui_scale;
    char pcbuf[16];
    snprintf(pcbuf, sizeof(pcbuf), "0x%08X", cpu ? cpu->current_pc : 0);
    float used  = ImGui::GetCursorPosX() + ImGui::CalcTextSize("ZoniStation One [PSX]").x +
                  ImGui::CalcTextSize("PAL  50.00 Hz").x + sp + 18.0f;
    float room  = win_w - used - ctl_w - vit_w - 16.0f;
    float w_bios = chip_width("BIOS", g_bios_name) + sp;
    float w_disc = chip_width("DISC", g_disc_name) + sp;
    float w_pc   = chip_width("PC", pcbuf) + sp;
    float w_hcpu = chip_width("HOST CPU", host_short_cpu()) + sp;
    float w_hgpu = chip_width("HOST GPU", host_short_gpu()) + sp;
    bool show_bios = room >= w_bios;                          if (show_bios) room -= w_bios;
    bool show_pc   = room >= w_pc;                            if (show_pc)   room -= w_pc;
    bool show_disc = room >= w_disc;                          if (show_disc) room -= w_disc;
    bool show_hcpu = room >= w_hcpu + 14.0f;                  if (show_hcpu) room -= w_hcpu + 14.0f;
    bool show_hgpu = show_hcpu && room >= w_hgpu;             if (show_hgpu) room -= w_hgpu;

    bool first = true;
    auto next = [&](float gap) { if (first) ImGui::SameLine(0, 18); else ImGui::SameLine(0, gap); first = false; };
    if (show_bios) { next(sp); chip("BIOS", g_bios_name); }
    if (show_disc) { next(sp); chip("DISC", g_disc_name); }
    if (show_pc)   { next(sp); chip("PC", pcbuf); }
    // Host HW pills — read from the kernel and the GL context, not typed in.
    if (show_hcpu) { next(14); chip("HOST CPU", host_short_cpu()); }
    if (show_hgpu) { next(sp); chip("HOST GPU", host_short_gpu()); }

    // Controls: direct Play / Pause / Step buttons + popup
    Debugger* dbg = inter ? &inter->debugger : nullptr;
    if (first) ImGui::SameLine(0, 18); else ImGui::SameLine(0, 12);

    auto draw_icon_btn = [](const char* label, const char* btn_id, void(*icon_fn)(ImDrawList*, ImVec2, float, ImU32), ImVec4 btn_col) -> bool {
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        float h = ImGui::GetFrameHeight();
        float text_w = ImGui::CalcTextSize(label).x;
        float total_w = text_w + 30.0f;
        ImGui::PushStyleColor(ImGuiCol_Button, btn_col);
        bool res = ImGui::Button(btn_id, ImVec2(total_w, h));
        ImGui::PopStyleColor();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (icon_fn) {
            icon_fn(dl, ImVec2(p0.x + 8.0f, p0.y + (h - 10.0f) * 0.5f), 10.0f, ImGui::GetColorU32(ZS_TEXT));
        }
        float ty = p0.y + (h - ImGui::GetTextLineHeight()) * 0.5f;
        dl->AddText(ImVec2(p0.x + 22.0f, ty), ImGui::GetColorU32(ZS_TEXT), label);
        return res;
    };

    if (dbg) {
        if (!dbg->paused) {
            if (draw_icon_btn("Pause F10", "##pause_btn", draw_icon_pause, ImVec4(ZS_OK.x, ZS_OK.y, ZS_OK.z, 0.22f))) {
                dbg->paused = true;
            }
        } else {
            if (draw_icon_btn("Run F10", "##run_btn", draw_icon_play, ImVec4(ZS_DATA.x, ZS_DATA.y, ZS_DATA.z, 0.26f))) {
                dbg->paused = false;
                g_disasm_follow_pc = true;
            }
            ImGui::SameLine();
            if (draw_icon_btn("Step F11", "##step_btn", draw_icon_step, ImVec4(ZS_CRIT.x, ZS_CRIT.y, ZS_CRIT.z, 0.24f))) {
                g_step_pending = true;
            }
        }
        ImGui::SameLine();
    }
    if (ImGui::Button("Menu")) ImGui::OpenPopup("##ctrl");
    ImGui::SameLine();
    if (draw_icon_btn("Controls", "##ctrl_btn", draw_icon_gamepad, ImVec4(ZS_PANEL2.x, ZS_PANEL2.y, ZS_PANEL2.z, 0.9f))) {
        g_show_controller_mapping = true;
    }
    ImGui::SameLine();
    if (draw_icon_btn("Gameplay  ~", "##shell_btn", draw_icon_play, ImVec4(ZS_DATA.x, ZS_DATA.y, ZS_DATA.z, 0.26f))) {
        g_shell = SHELL_GAMEPLAY;
    }

    if (dbg && dbg->paused) {
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, ZS_WARN);
        ImGui::TextUnformatted("[PAUSED]");
        ImGui::PopStyleColor();
    }
    if (ImGui::BeginPopup("##ctrl")) {
        if (dbg) {
            if (!dbg->paused) {
                if (ImGui::MenuItem("Pause", "F10")) dbg->paused = true;
            } else {
                if (ImGui::MenuItem("Run",  "F10")) { dbg->paused = false; g_disasm_follow_pc = true; }
                if (ImGui::MenuItem("Step", "F11"))   g_step_pending = true;
            }
            ImGui::Separator();
        }
        extern LogLevel current_log_level;
        int level = (int)current_log_level;
        micro_label("Log level");
        if (ImGui::RadioButton("Silent", level == LOG_LEVEL_SILENT)) log_set_level(LOG_LEVEL_SILENT);
        if (ImGui::RadioButton("Error",  level == LOG_LEVEL_ERROR))  log_set_level(LOG_LEVEL_ERROR);
        if (ImGui::RadioButton("Warn",   level == LOG_LEVEL_WARN))   log_set_level(LOG_LEVEL_WARN);
        if (ImGui::RadioButton("Info",   level == LOG_LEVEL_INFO))   log_set_level(LOG_LEVEL_INFO);
        if (ImGui::RadioButton("Debug",  level == LOG_LEVEL_DEBUG))  log_set_level(LOG_LEVEL_DEBUG);
        if (ImGui::RadioButton("Trace",  level == LOG_LEVEL_TRACE))  log_set_level(LOG_LEVEL_TRACE);
        ImGui::Separator();
        micro_label("Theme");
        for (int i = 0; i < ZS_THEME_COUNT; i++)
            if (ImGui::RadioButton(g_themes[i].name, g_theme == i)) theme_set(i, true);
        ImGui::Separator();
        micro_label("Logs");
        if (ImGui::MenuItem(g_log_dock_open ? "Hide the log dock" : "Show the log dock")) log_dock_set(!g_log_dock_open);
        if (ImGui::MenuItem("Snapshot all to logs/")) export_all_logs();
        ImGui::EndPopup();
    }

    // Vitals, right-aligned.
    //
    // SameLine(offset) counts from the window's left edge; the old SameLine(0, spacing)
    // counted from the end of the last button, so "width minus the vitals" put them a
    // whole bar-width off the right edge and they were never on screen. They are shown
    // when there is room between the last button and the edge, and left out when not.
    const float vitals_w = 5.0f * 94.0f * g_ui_scale;
    const float vx = ImGui::GetWindowContentRegionMax().x - vitals_w - 8.0f * g_ui_scale;
    const float last_end = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
    if (vx > last_end + 16.0f * g_ui_scale) {
        ImGui::SameLine(vx);

        // Speed: fields presented per real second against the mode's nominal rate.
        // Not 1000/frame_ms — see field_rate_hz(); one iteration's reciprocal swings
        // by ±20% around a mean the machine is hitting exactly.
        double hz_now  = field_rate_hz(inter);
        double hz_nom  = nominal_hz(inter);
        double speed   = (hz_nom > 0.1) ? (hz_now / hz_nom) * 100.0 : 0.0;
        char sbuf[16]; snprintf(sbuf, sizeof(sbuf), "%.0f%%", speed);
        ImVec4 scol = speed >= 98.0 ? ZS_OK : (speed >= 90.0 ? ZS_WARN : ZS_CRIT);
        vital("Speed", sbuf, scol, (float)(speed / 100.0), scol);

        ImGui::SameLine();
        char rbuf[24]; snprintf(rbuf, sizeof(rbuf), "%.1f / %.1f", hz_now, hz_nom);
        vital("Fields/s", rbuf, ZS_DATA, (float)(hz_nom > 0.1 ? hz_now / hz_nom : 0.0), ZS_DATA);

        ImGui::SameLine();
        char fbuf[24]; snprintf(fbuf, sizeof(fbuf), "%.1f ms", g_vit_frame_ema);
        float ffrac = g_vit_budget_ms > 0.001 ? (float)(g_vit_frame_ema / g_vit_budget_ms) : 0.0f;
        ImVec4 fcol = ffrac <= 1.0f ? ZS_OK : ZS_WARN;
        vital("Frame", fbuf, ZS_TEXT, ffrac, fcol);

        ImGui::SameLine();
        char abuf[16]; snprintf(abuf, sizeof(abuf), "%d", g_vit_aq);
        vital("Audio queue", abuf, ZS_TEXT,
              (float)g_vit_aq / (float)(g_vit_aq_target ? g_vit_aq_target : 2048), ZS_AUDIO);

        ImGui::SameLine();
        char dbuf[16]; snprintf(dbuf, sizeof(dbuf), "%+.2f%%", g_vit_drift);
        ImVec4 dcol = (g_vit_drift > -0.5 && g_vit_drift < 0.5) ? ZS_OK : ZS_WARN;
        vital("Drift", dbuf, dcol, 0.5f + (float)(g_vit_drift / 4.0), dcol);
    }

    if (g_touch) ImGui::PopStyleVar();
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

// ---------------------------------------------------------------------------
// Mode rail — Pipeline / Display / Frame / Code / Memory / Audio / VRAM / Script
// ---------------------------------------------------------------------------

static void draw_mode_icon(ImDrawList* dl, int i, ImVec2 c, float r, ImU32 col, float th) {
    switch (i) {
        case MODE_PIPELINE: draw_icon_flow(dl, c, r, col, th); break;
        case MODE_DISPLAY:  draw_icon_screen(dl, c, r, col, th); break;
        case MODE_FRAME:    draw_icon_clock(dl, c, r, col, th); break;
        case MODE_CODE:     draw_icon_cpu(dl, c, r, col, th); break;
        case MODE_MEMORY:   draw_icon_ram(dl, c, r, col, th); break;
        case MODE_AUDIO:    draw_icon_wave(dl, c, r, col, th); break;
        case MODE_VRAM:     draw_icon_gpu(dl, c, r, col, th); break;
        case MODE_HOST:     draw_ps_chip(dl, c, r, col, th + 0.2f); break;
        case MODE_SCRIPT:   draw_ps_terminal(dl, c, r, col, th + 0.2f); break;
        default: break;
    }
}

/* The view modes as a row of pills under the machine bar, in one rounded container:
 * the live mode is a raised pill with its logo-hue icon, the others are quiet. It
 * replaces the left rail, which took 140 px of a 1280-wide window and cut its own
 * labels. Below the width where the names fit it keeps the icons and puts the name
 * and key in a tooltip. */
static void draw_mode_bar(void) {
    const float s = g_ui_scale;
    const float h = (g_touch ? 48.0f : 54.0f) * s;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##ModeBar", ImVec2(0, h), false, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* ui = g_font_ui ? g_font_ui : ImGui::GetFont();
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const float W = ImGui::GetContentRegionAvail().x;

    const float fs = ui->LegacySize, ph = 36.0f * s, inset = 4.0f * s, gap = 2.0f * s;
    const float pad_x = 14.0f * s, icon_w = 18.0f * s, icon_gap = 8.0f * s;
    float widths[MODE_COUNT], total = 0.0f;
    for (int pass = 0; pass < 2; pass++) {
        const bool icons_only = (pass == 1);
        total = inset * 2.0f - gap;
        for (int i = 0; i < MODE_COUNT; i++) {
            widths[i] = icons_only ? icon_w + pad_x * 1.2f
                                   : pad_x * 2.0f + icon_w + icon_gap + ui->CalcTextSizeA(fs, FLT_MAX, 0.0f, g_modes[i].name).x;
            total += widths[i] + gap;
        }
        if (total <= W - 28.0f * s) break;
    }
    const bool icons_only = widths[0] < 60.0f * s;

    const float cy = o.y + h * 0.5f;
    const ImVec2 c0 = ImVec2(o.x + 14.0f * s, cy - ph * 0.5f - inset);
    const ImVec2 c1 = ImVec2(c0.x + total, cy + ph * 0.5f + inset);
    dl->AddRectFilled(c0, c1, ImGui::GetColorU32(zs_mix(ZS_GROUND, ZS_PANEL2, 0.55f)), (ph + inset * 2.0f) * 0.5f);
    dl->AddRect(c0, c1, ImGui::GetColorU32(ZS_LINE), (ph + inset * 2.0f) * 0.5f);

    float x = c0.x + inset;
    for (int i = 0; i < MODE_COUNT; i++) {
        const bool on = (g_mode == i);
        const ImVec2 a(x, cy - ph * 0.5f), b(x + widths[i], cy + ph * 0.5f);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##mode", ImVec2(widths[i], ph)) && g_mode != i) { g_mode = i; g_layout_dirty = true; }
        const bool hov = ImGui::IsItemHovered();
        ImGui::PopID();

        if (on) {
            dl->AddRectFilled(a, b, ImGui::GetColorU32(ZS_PANEL), ph * 0.5f);
            dl->AddRect(a, b, ImGui::GetColorU32(ZS_LINE), ph * 0.5f);
        } else if (hov) {
            dl->AddRectFilled(a, b, ImGui::GetColorU32(ImVec4(ZS_TEXT.x, ZS_TEXT.y, ZS_TEXT.z, 0.06f)), ph * 0.5f);
        }
        const float ix = icons_only ? (a.x + b.x) * 0.5f : a.x + pad_x + icon_w * 0.5f;
        draw_mode_icon(dl, i, ImVec2(ix, cy), 6.5f * s,
                       ImGui::GetColorU32(on ? g_modes[i].symbol_col : ZS_MUTED), 1.7f);
        if (!icons_only)
            dl->AddText(ui, fs, ImVec2(a.x + pad_x + icon_w + icon_gap, cy - fs * 0.5f),
                        ImGui::GetColorU32(on ? ZS_TEXT : ZS_MUTED), g_modes[i].name);
        else if (hov)
            ImGui::SetTooltip("%s   %s", g_modes[i].name, g_modes[i].key);
        x += widths[i] + gap;
    }
    ImGui::EndChild();
}


// ---------------------------------------------------------------------------
// Stage helpers: a card shell and the pipeline / frame / audio views
// ---------------------------------------------------------------------------

// A header with a drawn icon in place of the dot. Same vertical rhythm as
// card_header, so the two can sit in the same panel without the labels
// stepping out of line.
static void card_header_icon(const char* title, ImVec4 col, ZsIconFn icon) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    if (icon) {
        icon(dl, ImVec2(p.x + 6.0f, p.y + ImGui::GetTextLineHeight() * 0.5f + 1.0f),
             5.5f, ImGui::GetColorU32(col), 1.4f);
        ImGui::Dummy(ImVec2(16, 0)); ImGui::SameLine();
    }
    micro_label(title);
    ImGui::Separator();
}

static void card_header(const char* title, ImVec4 dot) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    if (dot.w > 0.0f) {
        dl->AddCircleFilled(ImVec2(p.x + 4, p.y + ImGui::GetTextLineHeight() * 0.5f + 1),
                            3.0f, ImGui::GetColorU32(dot));
        ImGui::Dummy(ImVec2(12, 0)); ImGui::SameLine();
    }
    micro_label(title);
    ImGui::Separator();
}

// A per-second rate from a cumulative counter, sampled over a ~0.5 s window so
// the number is readable rather than flickering every frame.
struct RateProbe { uint32_t prev; double prev_t; double rate; bool init; };
static double probe_rate(RateProbe* p, uint32_t cur, double t) {
    if (!p->init) { p->prev = cur; p->prev_t = t; p->init = true; return 0.0; }
    double dt = t - p->prev_t;
    if (dt >= 0.5) {
        p->rate = (double)(uint32_t)(cur - p->prev) / dt;
        p->prev = cur; p->prev_t = t;
    }
    return p->rate;
}

// Pipeline view: CD -> XA -> MDEC -> DMA -> VRAM/scanout on one row, live rates.
// Rates come from real counters where they exist; a stage not yet instrumented
// shows "n/a" rather than a fabricated number.
/* One stage of a pipeline lane. The card used to carry a title, a bracketed
 * status, a big number and two lines of prose, eight times over, all the same
 * size; nothing said which of them mattered. A stage is now a name, a number,
 * and one line - the status word and a short detail - and the rest sits in a
 * tooltip. Colour carries the state: grey is idle, the lane's accent is
 * flowing, amber and red are the only things that should draw the eye. */
struct PipeStage {
    const char* name;
    const char* status;
    ImVec4      col;        /* ZS_FAINT idle, ZS_OK flowing, ZS_WARN / ZS_CRIT attention */
    const char* value;
    const char* unit;
    const char* detail;     /* shown on the card */
    const char* more;       /* tooltip only */
};

static int pipe_level(const ImVec4& c) {
    if (c.x == ZS_CRIT.x && c.y == ZS_CRIT.y && c.z == ZS_CRIT.z) return 3;
    if (c.x == ZS_WARN.x && c.y == ZS_WARN.y && c.z == ZS_WARN.z) return 2;
    if (c.x == ZS_FAINT.x && c.y == ZS_FAINT.y && c.z == ZS_FAINT.z) return 0;
    return 1;
}

/* A card inside a panel: raised surface, hairline border, large radius, room to
 * breathe. The two pipeline lanes are cards on the panel's ground, as in the design
 * study, not two sections of one flat window. */
static void ws_card_begin(const char* id) {
    const float s = g_ui_scale;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ZS_PANEL);
    ImGui::PushStyleColor(ImGuiCol_Border, ZS_LINE);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 16.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * s, 14.0f * s));
    ImGui::BeginChild(id, ImVec2(0, 0),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}
static void ws_card_end(void) { ImGui::EndChild(); }

static void pipe_lane(const char* title, const char* sub, ImVec4 accent, ZsIconFn icon,
                      const PipeStage* st, int n) {
    const float s = g_ui_scale;
    int worst = 0; bool any_active = false;
    for (int i = 0; i < n; i++) {
        int l = pipe_level(st[i].col);
        if (l > worst) worst = l;
        if (l == 1) any_active = true;
    }
    const char* verdict = worst == 3 ? "FAULT" : worst == 2 ? "ATTENTION" : any_active ? "FLOWING" : "IDLE";
    ImVec4 vcol = worst == 3 ? ZS_CRIT : worst == 2 ? ZS_WARN : any_active ? accent : ZS_FAINT;

    /* Lane header: what the lane is, then its verdict as one chip. */
    card_header_icon(title, accent, icon);
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, ZS_FAINT);
    ImGui::TextUnformatted(sub);
    ImGui::PopStyleColor();
    {
        ImFont* mono = g_font_mono ? g_font_mono : ImGui::GetFont();
        /* A shape as well as a colour, so the verdict does not depend on telling red
         * from rose: a cross for a fault, a triangle for attention, a dot otherwise. */
        float tw = mono->CalcTextSizeA(mono->LegacySize * 0.9f, FLT_MAX, 0.0f, verdict).x + 34.0f * s;
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - tw);
        ImVec2 c0 = ImGui::GetCursorScreenPos();
        ImDrawList* hdl = ImGui::GetWindowDrawList();
        const float ch = mono->LegacySize + 8.0f * s;
        hdl->AddRectFilled(c0, ImVec2(c0.x + tw, c0.y + ch),
                           ImGui::GetColorU32(ImVec4(vcol.x, vcol.y, vcol.z, worst >= 2 ? 0.20f : 0.14f)), ch * 0.5f);
        {
            const ImVec2 gc = ImVec2(c0.x + 14.0f * s, c0.y + ch * 0.5f);
            const float gr = 4.2f * s;
            const ImU32 gcol = ImGui::GetColorU32(vcol);
            if (worst == 3) {
                hdl->AddLine(ImVec2(gc.x - gr, gc.y - gr), ImVec2(gc.x + gr, gc.y + gr), gcol, 1.8f * s);
                hdl->AddLine(ImVec2(gc.x - gr, gc.y + gr), ImVec2(gc.x + gr, gc.y - gr), gcol, 1.8f * s);
            } else if (worst == 2) {
                hdl->AddTriangle(ImVec2(gc.x, gc.y - gr), ImVec2(gc.x + gr * 1.15f, gc.y + gr * 0.85f),
                                 ImVec2(gc.x - gr * 1.15f, gc.y + gr * 0.85f), gcol, 1.6f * s);
            } else {
                hdl->AddCircleFilled(gc, 3.2f * s, gcol, 12);
            }
        }
        hdl->AddText(mono, mono->LegacySize * 0.9f, ImVec2(c0.x + 26.0f * s, c0.y + (ch - mono->LegacySize * 0.9f) * 0.5f),
                     ImGui::GetColorU32(vcol), verdict);
        ImGui::Dummy(ImVec2(tw, ch));
    }
    ImGui::Dummy(ImVec2(0, 2.0f * s));

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* mono = g_font_mono ? g_font_mono : ImGui::GetFont();
    ImFont* h1   = g_font_h1 ? g_font_h1 : ImGui::GetFont();
    ImVec2 o  = ImGui::GetCursorScreenPos();
    float  W  = ImGui::GetContentRegionAvail().x;
    float  gap = 30.0f * s, H = 84.0f * s;
    float  nw = (W - gap * (float)(n - 1)) / (float)n;
    if (nw < 96.0f * s) nw = 96.0f * s;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool win_hot = ImGui::IsWindowHovered();

    for (int i = 0; i < n; i++) {
        const PipeStage& g = st[i];
        int lvl = pipe_level(g.col);
        ImVec2 a(o.x + (nw + gap) * (float)i, o.y), b(a.x + nw, a.y + H);

        dl->AddRectFilled(a, b, ImGui::GetColorU32(zs_mix(ZS_PANEL, ZS_PANEL2, 0.45f)), 7.0f * s);
        ImVec4 edge = lvl >= 2 ? g.col : ZS_LINE;
        dl->AddRect(a, b, ImGui::GetColorU32(ImVec4(edge.x, edge.y, edge.z, lvl >= 2 ? 0.85f : 1.0f)), 7.0f * s);
        /* The accent bar is lit only while the stage is doing something. */
        if (lvl >= 1) dl->AddRectFilled(ImVec2(a.x + 1, a.y + 8.0f * s), ImVec2(a.x + 4.0f * s, b.y - 8.0f * s),
                                        ImGui::GetColorU32(lvl >= 2 ? g.col : accent), 2.0f);

        dl->PushClipRect(ImVec2(a.x + 2, a.y), ImVec2(b.x - 4.0f * s, b.y), true);
        float x = a.x + 14.0f * s, y = a.y + 8.0f * s;
        dl->AddCircleFilled(ImVec2(x + 3.0f * s, y + ImGui::GetTextLineHeight() * 0.5f), 3.5f * s,
                            ImGui::GetColorU32(lvl == 0 ? ZS_FAINT : (lvl == 1 ? accent : g.col)), 12);
        dl->AddText(ImVec2(x + 14.0f * s, y), ImGui::GetColorU32(ZS_MUTED), g.name);

        float vy = y + ImGui::GetTextLineHeight() + 1.0f * s;
        ImVec4 vc = lvl == 0 ? ZS_FAINT : ZS_TEXT;
        dl->AddText(h1, h1->LegacySize, ImVec2(x, vy), ImGui::GetColorU32(vc), g.value);
        if (g.unit && g.unit[0]) {
            float vw = h1->CalcTextSizeA(h1->LegacySize, FLT_MAX, 0.0f, g.value).x;
            dl->AddText(mono, mono->LegacySize * 0.85f,
                        ImVec2(x + vw + 6.0f * s, vy + h1->LegacySize - mono->LegacySize * 0.85f - 2.0f * s),
                        ImGui::GetColorU32(ZS_FAINT), g.unit);
        }

        float ly = b.y - mono->LegacySize * 0.85f - 8.0f * s;
        float sw = mono->CalcTextSizeA(mono->LegacySize * 0.85f, FLT_MAX, 0.0f, g.status).x;
        dl->AddText(mono, mono->LegacySize * 0.85f, ImVec2(x, ly),
                    ImGui::GetColorU32(lvl == 0 ? ZS_FAINT : (lvl == 1 ? accent : g.col)), g.status);
        dl->AddText(mono, mono->LegacySize * 0.85f, ImVec2(x + sw + 8.0f * s, ly),
                    ImGui::GetColorU32(ZS_FAINT), g.detail);
        dl->PopClipRect();

        /* The connector to the next stage lights only when this one is feeding
         * it, so a break in the chain shows where the data stops. */
        if (i + 1 < n) {
            float my = a.y + H * 0.5f, x0 = b.x + 5.0f * s, x1 = b.x + gap - 5.0f * s;
            bool live = lvl >= 1 && pipe_level(st[i + 1].col) >= 1;
            ImU32 lc = ImGui::GetColorU32(live ? accent : ZS_LINE);
            dl->AddLine(ImVec2(x0, my), ImVec2(x1, my), lc, 1.6f * s);
            dl->AddTriangleFilled(ImVec2(x1, my), ImVec2(x1 - 6.0f * s, my - 4.0f * s),
                                  ImVec2(x1 - 6.0f * s, my + 4.0f * s), lc);
        }

        if (win_hot && mouse.x >= a.x && mouse.x <= b.x && mouse.y >= a.y && mouse.y <= b.y) {
            dl->AddRect(a, b, ImGui::GetColorU32(accent), 7.0f * s, 0, 1.5f);
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(g.name);
            ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED);
            ImGui::Text("%s  %s %s", g.status, g.value, g.unit ? g.unit : "");
            if (g.detail && g.detail[0]) ImGui::TextUnformatted(g.detail);
            if (g.more && g.more[0]) ImGui::TextUnformatted(g.more);
            ImGui::PopStyleColor();
            ImGui::EndTooltip();
        }
    }
    ImGui::Dummy(ImVec2(W, H + 4.0f * s));
}

static const char* drive_state_name(DriveState st) {
    switch (st) {
        case DRIVE_IDLE:     return "IDLE";
        case DRIVE_SPINUP:   return "SPINUP";
        case DRIVE_SEEKING:  return "SEEK";
        case DRIVE_READING:  return "READ";
        case DRIVE_PLAYING:  return "PLAY";
        case DRIVE_PAUSING:  return "PAUSE";
        case DRIVE_STOPPING: return "STOP";
        default:             return "?";
    }
}

static const char* mdec_state_name(MdecDecodeState st) {
    switch (st) {
        case MDEC_ST_IDLE:       return "IDLE";
        case MDEC_ST_DECODING:   return "DECODE";
        case MDEC_ST_WRITING:    return "WRITE";
        case MDEC_ST_SET_QTABLE: return "QTABLE";
        case MDEC_ST_SET_SCALE:  return "SCALE";
        case MDEC_ST_NOCOMMAND:  return "NOCMD";
        default:                 return "?";
    }
}

static const char* dma_sync_name(DmaSync s) {
    switch (s) {
        case MANUAL:      return "manual";
        case REQUEST:     return "request";
        case LINKED_LIST: return "linked list";
        default:         return "?";
    }
}

// Pipeline view: CD -> XA -> MDEC -> DMA -> VRAM/scanout on one row, live rates.
//
// Every status word on this view is read from the machine. They used to be
// literals — "OK", "READY", "RUNNING", "24 Voices 44.1 kHz" — which made the
// view answer the same thing whether the drive was seeking, idle or absent, and
// that is the one question the view exists to answer.
//
// The per-frame numbers come from the frame event ring, which is enabled here
// for the same reason the Frame view enables it: only while the view is on
// screen.
static void draw_pipeline_view(Interconnect* inter) {
    Spu* spu = inter ? &inter->spu : nullptr;
    Mdec* mdec = inter ? &inter->mdec : nullptr;
    Cdrom* cd = inter ? &inter->cdrom : nullptr;
    Gpu* gpu = inter ? &inter->gpu : nullptr;
    double t = ImGui::GetTime();

    frame_events_set_enabled(true);
    const FrameEventFrame* fr = frame_events_last();

    static RateProbe pr_cd = {0,0,0,false}, pr_xa = {0,0,0,false},
                     pr_dma = {0,0,0,false}, pr_mb = {0,0,0,false};
    double cd_rate  = cd ? probe_rate(&pr_cd,  cd->sectors_read_total,      t) : 0.0;
    double xa_rate  = cd ? probe_rate(&pr_xa,  cd->audio_fifo.total_pushed, t) : 0.0;
    double dma_rate = inter ? probe_rate(&pr_dma, inter->dma.stat_ch2_uploads, t) : 0.0;
    double mb_rate  = probe_rate(&pr_mb, mdec_stat_macroblocks(), t);

    char cdr[24], cd_s1[48], cd_s2[48];
    char mdr[24], md_s1[48], md_s2[48];
    char dmr[24], dm_s1[48], dm_s2[48];
    char gpv[24], gp_s1[48], gp_s2[48];
    char vrv[24], vr_s1[48], vr_s2[48];
    char xar[24], xa_s1[48], xa_s2[48];
    char spv[24], sp_s1[48], sp_s2[48];
    char mxv[24], mx_s1[48], mx_s2[48];

    /* --- 1. CD-ROM drive --- */
    const char* cd_status = cd ? drive_state_name(cd->drive_state) : "ABSENT";
    ImVec4 cd_col = ZS_FAINT;
    if (cd) {
        cd_col = (cd->drive_state == DRIVE_READING || cd->drive_state == DRIVE_PLAYING) ? ZS_OK
               : (cd->drive_state == DRIVE_SEEKING || cd->drive_state == DRIVE_SPINUP)  ? ZS_WARN
               : ZS_FAINT;
    }
    snprintf(cdr, sizeof(cdr), "%.1f", cd_rate);
    snprintf(cd_s1, sizeof(cd_s1), "%s, motor %s, mode 0x%02X",
             cd && cd->double_speed ? "2x" : "1x",
             cd && cd->motor_on ? "on" : "off",
             cd ? cd->mode : 0);
    snprintf(cd_s2, sizeof(cd_s2), "%u sectors read", cd ? cd->sectors_read_total : 0);

    /* --- 2. MDEC --- */
    const char* md_status = mdec ? mdec_state_name(mdec->decode_state) : "ABSENT";
    ImVec4 md_col = (mdec && mdec->decode_state != MDEC_ST_IDLE && mdec->decode_state != MDEC_ST_NOCOMMAND)
                    ? ZS_OK : ZS_FAINT;
    snprintf(mdr, sizeof(mdr), "%.0f", mb_rate);
    snprintf(md_s1, sizeof(md_s1), "in %u hw / out %u w",
             mdec ? mdec->in_count : 0, mdec ? mdec->out_count : 0);
    static const char* depth_name[4] = { "4bpp", "8bpp", "24bpp", "15bpp" };
    snprintf(md_s2, sizeof(md_s2), "%s out, %u total",
             mdec ? depth_name[mdec->output_depth & 3] : "-", mdec_stat_macroblocks());

    /* --- 3. DMA channel 2 (GPU) --- */
    const DmaChannel* ch2 = inter ? &inter->dma.channels[2] : nullptr;
    bool ch2_running = inter && (inter->dma.gpu_ll_active || inter->dma.gpu_req_active);
    const char* dm_status = !ch2 ? "ABSENT" : ch2_running ? "RUNNING" : (ch2->enable ? "ARMED" : "IDLE");
    ImVec4 dm_col = ch2_running ? ZS_OK : (ch2 && ch2->enable ? ZS_WARN : ZS_FAINT);
    snprintf(dmr, sizeof(dmr), "%.1f", dma_rate);
    snprintf(dm_s1, sizeof(dm_s1), "%s, MADR 0x%08X",
             ch2 ? dma_sync_name(ch2->sync) : "-", ch2 ? ch2->base_addr : 0);
    snprintf(dm_s2, sizeof(dm_s2), "%u words last frame", fr->type_count[FEV_DMA_GPU]);

    /* --- 4. GPU --- */
    uint32_t stat = gpu ? gpu_read_status(gpu) : 0;
    bool gpu_ready_cmd = (stat >> 26) & 1;
    const char* gp_status = !gpu ? "ABSENT" : (gpu_ready_cmd ? "READY" : "BUSY");
    ImVec4 gp_col = gpu ? (gpu_ready_cmd ? ZS_OK : ZS_WARN) : ZS_FAINT;
    snprintf(gpv, sizeof(gpv), "%u", fr->type_count[FEV_DRAW_BATCH]);
    snprintf(gp_s1, sizeof(gp_s1), "batches last frame");
    snprintf(gp_s2, sizeof(gp_s2), "GPUSTAT 0x%08X", stat);

    /* --- 5. VRAM and scanout --- */
    const char* vr_status = !gpu ? "ABSENT" : (gpu->display_disabled ? "BLANK" : "SCANOUT");
    ImVec4 vr_col = gpu ? (gpu->display_disabled ? ZS_WARN : ZS_OK) : ZS_FAINT;
    snprintf(vrv, sizeof(vrv), "%ux%u", gpu ? gpu->crtc.display_width : 0,
             gpu ? gpu->crtc.display_height : 0);
    snprintf(vr_s1, sizeof(vr_s1), "%s, %s%s",
             gpu && gpu->display_depth == D24Bits ? "24bpp" : "15bpp",
             gpu && gpu->vmode == Pal ? "PAL 50Hz" : "NTSC 60Hz",
             gpu && gpu->interlaced ? ", interlaced" : "");
    snprintf(vr_s2, sizeof(vr_s2), "origin %u,%u  %u uploads",
             gpu ? gpu->crtc.display_vram_x : 0, gpu ? gpu->crtc.display_vram_y : 0,
             fr->type_count[FEV_VRAM_UPLOAD]);

    /* --- audio track --- */
    bool xa_on = cd && cd->xa_adpcm_enable && !cd->xa_mute && !cd->muted;
    const char* xa_status = !cd ? "ABSENT" : (cd->muted || cd->xa_mute) ? "MUTED"
                          : cd->xa_adpcm_enable ? "STREAM" : "OFF";
    ImVec4 xa_col = xa_on ? ZS_OK : ZS_FAINT;
    snprintf(xar, sizeof(xar), "%.0f", xa_rate);
    snprintf(xa_s1, sizeof(xa_s1), "FIFO %u samples", cd ? cd->audio_fifo.count : 0);
    snprintf(xa_s2, sizeof(xa_s2), "%u pushed, %u dropped",
             cd ? cd->audio_fifo.total_pushed : 0, cd ? cd->audio_fifo.total_dropped : 0);

    int voices_on = 0;
    if (spu) for (int i = 0; i < 24; i++) if (spu->voices[i].on) voices_on++;
    bool reverb_on = spu && (spu->control & 0x0080);
    const char* sp_status = !spu ? "ABSENT" : (voices_on ? "ACTIVE" : "SILENT");
    ImVec4 sp_col = voices_on ? ZS_OK : ZS_FAINT;
    snprintf(spv, sizeof(spv), "%d / 24", voices_on);
    snprintf(sp_s1, sizeof(sp_s1), "voices keyed on");
    snprintf(sp_s2, sizeof(sp_s2), "reverb %s, SPUCNT 0x%04X",
             reverb_on ? "on" : "off", spu ? spu->control : 0);

    int ring_used = spu ? spu_ring_used(spu) : 0;
    bool starving = ring_used < g_vit_aq_target / 4;
    /* The lifetime counter never goes back down, so a single start-up underrun
     * (the first audio callback fires before the SPU has filled the ring, and
     * a pause drains it too) would have held this stage at FAULT for the whole
     * session. Only an underrun in the last five seconds counts as one now;
     * the total stays on the card. */
    static uint32_t s_last_ev = 0;
    static double   s_last_ev_t = -100.0;
    uint32_t ev_now = spu ? spu->underrun_events : 0;
    const bool halted = inter && inter->debugger.paused;
    /* A stopped machine feeds the ring nothing, so the device callback runs dry
     * on every pass (1683 events in a short pause). That is the pause, not a
     * fault: re-baseline while halted so only underruns after resume count. */
    if (halted) { s_last_ev = ev_now; s_last_ev_t = -100.0; }
    else if (ev_now != s_last_ev) { s_last_ev = ev_now; s_last_ev_t = t; }
    bool recent_underrun = !halted && (t - s_last_ev_t) < 5.0;
    const char* mx_status = !spu ? "ABSENT" : halted ? "PAUSED" : (recent_underrun ? "UNDERRUN" : starving ? "LOW" : "LIVE");
    ImVec4 mx_col = !spu ? ZS_FAINT : halted ? ZS_FAINT : (recent_underrun ? ZS_CRIT : starving ? ZS_WARN : ZS_OK);
    snprintf(mxv, sizeof(mxv), "%d / %d", ring_used, g_vit_aq_target);
    snprintf(mx_s1, sizeof(mx_s1), "%u underruns, %u dropped",
             spu ? spu->underrun_events : 0, spu ? spu->dropped_samples : 0);
    snprintf(mx_s2, sizeof(mx_s2), "drift %+.2f%%", g_vit_drift);

    /* Short cards, long tooltips: the card keeps what is worth reading at a
     * glance, the hover has the register-level detail. */
    char cd_d[48], md_d[48], dm_d[48], gp_d[48], vr_d[48], xa_d[48], sp_d[48], mx_d[48];
    snprintf(cd_d, sizeof(cd_d), "%s", cd && cd->double_speed ? "2x" : "1x");
    snprintf(md_d, sizeof(md_d), "%s", mdec ? depth_name[mdec->output_depth & 3] : "-");
    snprintf(dm_d, sizeof(dm_d), "%s", ch2 ? dma_sync_name(ch2->sync) : "-");
    snprintf(gp_d, sizeof(gp_d), "batches/frame");
    snprintf(vr_d, sizeof(vr_d), "%s", gpu && gpu->display_depth == D24Bits ? "24bpp" : "15bpp");
    snprintf(xa_d, sizeof(xa_d), "fifo %u", cd ? cd->audio_fifo.count : 0);
    snprintf(sp_d, sizeof(sp_d), "reverb %s", reverb_on ? "on" : "off");
    snprintf(mx_d, sizeof(mx_d), "%u underruns", spu ? spu->underrun_events : 0);

    char cd_m[160], md_m[160], dm_m[160], gp_m[160], vr_m[160], xa_m[160], sp_m[160], mx_m[160];
    snprintf(cd_m, sizeof(cd_m), "%s\n%s", cd_s1, cd_s2);
    snprintf(md_m, sizeof(md_m), "%s\n%s", md_s1, md_s2);
    snprintf(dm_m, sizeof(dm_m), "%s\n%s", dm_s1, dm_s2);
    snprintf(gp_m, sizeof(gp_m), "%s\n%s", gp_s1, gp_s2);
    snprintf(vr_m, sizeof(vr_m), "%s\n%s", vr_s1, vr_s2);
    snprintf(xa_m, sizeof(xa_m), "%s\n%s", xa_s1, xa_s2);
    snprintf(sp_m, sizeof(sp_m), "%s\n%s", sp_s1, sp_s2);
    snprintf(mx_m, sizeof(mx_m), "%s\n%s", mx_s1, mx_s2);

    const PipeStage video[5] = {
        { "CD-ROM",  cd_status, cd_col, cdr, "sect/s", cd_d, cd_m },
        { "MDEC",    md_status, md_col, mdr, "mblk/s", md_d, md_m },
        { "DMA 2",   dm_status, dm_col, dmr, "up/s",   dm_d, dm_m },
        { "GPU",     gp_status, gp_col, gpv, "",       gp_d, gp_m },
        { "Display", vr_status, vr_col, vrv, "",       vr_d, vr_m },
    };
    const PipeStage audio[3] = {
        { "XA ADPCM", xa_status, xa_col, xar, "smp/s", xa_d, xa_m },
        { "SPU",      sp_status, sp_col, spv, "voices", sp_d, sp_m },
        { "Output",   mx_status, mx_col, mxv, "smp",   mx_d, mx_m },
    };
    ws_card_begin("##lane_video");
    pipe_lane("Video", "CD  >  MDEC  >  DMA  >  GPU  >  screen", ZS_DATA, draw_icon_flow, video, 5);
    ws_card_end();
    ImGui::Dummy(ImVec2(0, 4.0f * g_ui_scale));
    ws_card_begin("##lane_audio");
    pipe_lane("Audio", "XA  >  SPU  >  device", ZS_AUDIO, draw_icon_wave, audio, 3);
    ws_card_end();

    ImGui::Dummy(ImVec2(0, 8));
    ImGui::PushStyleColor(ImGuiCol_Text, ZS_FAINT);
    ImGui::TextWrapped("Hover a stage for its registers. Grey is idle, the lane colour is flowing, "
                       "amber and red need attention. Rates are sampled over half a second.");
    ImGui::PopStyleColor();
}

// Frame view — the per-frame event ring with cycle timestamps does not exist
// yet (Phase 4 in docs/ui/README.md: "the renderer records order today, not
// time"). Draw the track chrome and say plainly what is missing.
// Frame inspector (Phase 4): the frame's events on a time axis against its
// cycle budget. Recording is enabled only while this view is on screen — the
// standing constraint is that the panels cost, not the core.
static void draw_frame_view(Interconnect* inter) {
    frame_events_set_enabled(true);

    /* Holding a frame is what makes the view usable: the interesting frame is
     * over before it can be read, and the next one has already replaced it. The
     * hold is a copy, so recording carries on underneath it. */
    static FrameEventFrame s_held;
    static bool s_hold = false;

    const FrameEventFrame* live = frame_events_last();
    const FrameEventFrame* fr   = s_hold ? &s_held : live;

    const uint32_t budget = inter ? gpu_cycles_per_frame(&inter->gpu) : 566203u;
    uint32_t span = fr->end_cycle - fr->start_cycle;
    if (span == 0) span = budget;
    const double cy_to_ms = 1000.0 / (double)PSX_SYSCLK_HZ;

    /* --- header: the frame against its budget, plus the hold --- */
    if (ImGui::Button(s_hold ? "Resume" : "Hold frame", ImVec2(120.0f * g_ui_scale, 0))) {
        if (!s_hold) s_held = *live;
        s_hold = !s_hold;
    }
    ImGui::SameLine();
    if (s_hold) {
        ImGui::PushStyleColor(ImGuiCol_Text, ZS_WARN);
        ImGui::TextUnformatted("held");
        ImGui::PopStyleColor();
        ImGui::SameLine();
    }
    {
        double pct = 100.0 * (double)span / (double)budget;
        ImGui::PushStyleColor(ImGuiCol_Text, pct > 100.0 ? ZS_WARN : ZS_MUTED);
        ImGui::Text("%.2f ms of %.2f ms budget  (%.0f%%)",
                    (double)span * cy_to_ms, (double)budget * cy_to_ms, pct);
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, ZS_FAINT);
        ImGui::Text("   %u events", fr->count);
        ImGui::PopStyleColor();
        if (fr->dropped) {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, ZS_CRIT);
            ImGui::Text("   %u dropped — the tail of this frame is missing", fr->dropped);
            ImGui::PopStyleColor();
        }
    }
    ImGui::Dummy(ImVec2(0, 6));

    struct Row { const char* label; FrameEventType type; ImVec4 col; const char* unit; };
    static const Row ROWS[] = {
        { "VRAM uploads", FEV_VRAM_UPLOAD, ZS_DATA,     "px"    },
        { "VRAM copies",  FEV_VRAM_COPY,   ZS_PS_BLUE,  "px"    },
        { "Draw batches", FEV_DRAW_BATCH,  ZS_OK,       "vtx"   },
        { "DMA ch2",      FEV_DMA_GPU,     ZS_PS_GREEN, "words" },
        { "XA sectors",   FEV_XA_SECTOR,   ZS_AUDIO,    "smp"   },
    };
    const int NROWS = (int)(sizeof(ROWS) / sizeof(ROWS[0]));

    /* The count answers "how many", the payload answers "how much" — a frame
     * that moves twice the pixels in the same number of transfers is the case
     * worth seeing, and the event's detail field already carries it. */
    unsigned long long payload[FEV_TYPE_COUNT] = {0};
    for (uint32_t e = 0; e < fr->count; e++)
        payload[fr->events[e].type] += fr->events[e].detail;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ZS_RAIL_BG);
    ImGui::BeginChild("##frame", ImVec2(0, 0), true);

    const float LABEL_W = 130.0f * g_ui_scale;
    const float COUNT_W = 70.0f  * g_ui_scale;
    const float PAY_W   = 120.0f * g_ui_scale;
    /* The rows give way before the view scrolls: whatever height the dock gives
     * this panel, minus the axis and the two footer lines, is shared among the
     * rows down to a floor. Below the floor it scrolls, as before. */
    float row_room = ImGui::GetContentRegionAvail().y - 24.0f * g_ui_scale - ImGui::GetTextLineHeightWithSpacing() * 4.0f;
    float ROW_H = row_room / (float)NROWS;
    if (ROW_H > 26.0f * g_ui_scale) ROW_H = 26.0f * g_ui_scale;
    if (ROW_H < 18.0f * g_ui_scale) ROW_H = 18.0f * g_ui_scale;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 mouse = ImGui::GetIO().MousePos;
    bool hovering = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);

    float track_x0 = ImGui::GetCursorScreenPos().x + LABEL_W + COUNT_W + PAY_W;
    float track_w  = ImGui::GetContentRegionAvail().x - (LABEL_W + COUNT_W + PAY_W) - 8.0f * g_ui_scale;
    if (track_w < 64.0f) track_w = 64.0f;
    float first_row_y = ImGui::GetCursorScreenPos().y;

    char tip[192] = {0};

    for (int i = 0; i < NROWS; i++) {
        ImVec2 rp = ImGui::GetCursorScreenPos();

        ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED);
        ImGui::TextUnformatted(ROWS[i].label);
        ImGui::PopStyleColor();

        uint32_t cnt = fr->type_count[ROWS[i].type];
        ImGui::SameLine(LABEL_W);
        ImGui::PushStyleColor(ImGuiCol_Text, cnt ? ZS_TEXT : ZS_FAINT);
        if (g_font_mono) ImGui::PushFont(g_font_mono);
        ImGui::Text("%6u", cnt);
        ImGui::SameLine(LABEL_W + COUNT_W);
        ImGui::Text("%8llu %s", payload[ROWS[i].type], ROWS[i].unit);
        if (g_font_mono) ImGui::PopFont();
        ImGui::PopStyleColor();

        ImVec2 p = ImVec2(track_x0, rp.y);
        float h = ROW_H - 8.0f * g_ui_scale;
        dl->AddRectFilled(p, ImVec2(p.x + track_w, p.y + h), ImGui::GetColorU32(ZS_DOCK_BG), 3.0f);

        ImU32 col = ImGui::GetColorU32(ROWS[i].col);
        for (uint32_t e = 0; e < fr->count; e++) {
            if (fr->events[e].type != ROWS[i].type) continue;
            float t = (float)(fr->events[e].cycle - fr->start_cycle) / (float)span;
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            float x = p.x + t * track_w;
            dl->AddRectFilled(ImVec2(x, p.y + 2.0f * g_ui_scale),
                              ImVec2(x + 1.6f * g_ui_scale, p.y + h - 2.0f * g_ui_scale), col);

            if (hovering && mouse.y >= p.y && mouse.y <= p.y + h &&
                fabsf(mouse.x - x) <= 4.0f * g_ui_scale) {
                snprintf(tip, sizeof(tip), "%s   %.3f ms into the frame   cycle %u   %u %s",
                         ROWS[i].label,
                         (double)(fr->events[e].cycle - fr->start_cycle) * cy_to_ms,
                         fr->events[e].cycle, fr->events[e].detail, ROWS[i].unit);
            }
        }
        ImGui::Dummy(ImVec2(track_w, ROW_H));
    }

    /* The display flip crosses every row: it is the anchor the rest is read
     * against, since anything after it belongs to the next field. */
    float rows_bottom = first_row_y + (float)NROWS * ROW_H;
    for (uint32_t e = 0; e < fr->count; e++) {
        if (fr->events[e].type != FEV_FLIP) continue;
        float t = (float)(fr->events[e].cycle - fr->start_cycle) / (float)span;
        if (t < 0.0f || t > 1.0f) continue;
        float x = track_x0 + t * track_w;
        dl->AddLine(ImVec2(x, first_row_y), ImVec2(x, rows_bottom),
                    ImGui::GetColorU32(ZS_WARN), 1.2f * g_ui_scale);
    }

    /* --- the axis, in milliseconds, with the budget marked when overrun --- */
    {
        ImVec2 p = ImVec2(track_x0, ImGui::GetCursorScreenPos().y);
        dl->AddLine(ImVec2(p.x, p.y), ImVec2(p.x + track_w, p.y), ImGui::GetColorU32(ZS_LINE), 1.0f);
        for (int k = 0; k <= 4; k++) {
            float x = p.x + track_w * (float)k / 4.0f;
            dl->AddLine(ImVec2(x, p.y), ImVec2(x, p.y + 4.0f * g_ui_scale),
                        ImGui::GetColorU32(ZS_LINE), 1.0f);
            char lab[24];
            snprintf(lab, sizeof(lab), "%.1f ms", (double)span * cy_to_ms * (double)k / 4.0);
            ImVec2 ts = ImGui::CalcTextSize(lab);
            float lx = (k == 0) ? x : (k == 4 ? x - ts.x : x - ts.x * 0.5f);
            dl->AddText(ImVec2(lx, p.y + 5.0f * g_ui_scale), ImGui::GetColorU32(ZS_FAINT), lab);
        }
        if (span > budget) {
            float bx = p.x + track_w * ((float)budget / (float)span);
            dl->AddLine(ImVec2(bx, first_row_y), ImVec2(bx, p.y + 4.0f * g_ui_scale),
                        ImGui::GetColorU32(ZS_CRIT), 1.5f * g_ui_scale);
            /* The label goes on whichever side of the line has room: it used to
             * run off the right edge of the track when the line sat near it. */
            float bw = ImGui::CalcTextSize("budget").x;
            float bx_text = (bx + 4.0f * g_ui_scale + bw <= p.x + track_w) ? bx + 4.0f * g_ui_scale
                                                                            : bx - 4.0f * g_ui_scale - bw;
            dl->AddText(ImVec2(bx_text, first_row_y - 2.0f * g_ui_scale),
                        ImGui::GetColorU32(ZS_CRIT), "budget");
        }
        ImGui::Dummy(ImVec2(track_w, 24.0f * g_ui_scale));
    }

    if (tip[0]) {
        ImGui::PushStyleColor(ImGuiCol_Text, ZS_DATA);
        if (g_font_mono) ImGui::PushFont(g_font_mono);
        ImGui::TextUnformatted(tip);
        if (g_font_mono) ImGui::PopFont();
        ImGui::PopStyleColor();
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text, ZS_FAINT);
        ImGui::TextUnformatted("Hover a tick for its time and its payload.");
        ImGui::PopStyleColor();
    }

    ImGui::PushStyleColor(ImGuiCol_Text, ZS_FAINT);
    ImGui::TextWrapped("One tick is one event, placed by CPU cycle inside the frame. The amber "
                       "line is the display flip; the red line is the nominal budget, drawn only "
                       "when the frame overran it. Recording runs only while this view is open.");
    ImGui::PopStyleColor();

    ImGui::EndChild();
    ImGui::PopStyleColor();
}

// Read a guest byte for the hex view without disturbing I/O. Only the storage
// regions are decoded (RAM with its mirrors, scratchpad, BIOS ROM); anything
// else returns false so the cell shows "--" instead of triggering a device
// side effect the way interconnect_load8 on a FIFO port would.
static bool mem_peek(Interconnect* inter, uint32_t addr, uint8_t* out) {
    if (!inter) return false;
    uint32_t p = addr & 0x1FFFFFFF;              // strip KUSEG/KSEG0/KSEG1
    if (p < RAM_SIZE) { if (inter->ram) { *out = inter->ram->data[p]; return true; } return false; }
    if (p >= 0x1F800000 && p < 0x1F800000 + SCRATCHPAD_SIZE) {
        *out = inter->scratchpad[p - 0x1F800000]; return true;
    }
    if (p >= 0x1FC00000 && p < 0x1FC00000 + BIOS_SIZE) {
        if (inter->bios) { *out = inter->bios->data[p - 0x1FC00000]; return true; }
        return false;
    }
    return false;
}

// Memory hex view: address gutter + 16 bytes + ASCII, clipped, scrollable.
static uint32_t g_mem_addr = 0x80000000;   // KSEG0 RAM base
static char     g_mem_goto[12] = "80000000";

static void draw_memory_view(Interconnect* inter) {
    // Toolbar: goto + quick region jumps
    ImGui::SetNextItemWidth(110);
    if (ImGui::InputText("##memgoto", g_mem_goto, sizeof(g_mem_goto),
                         ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_EnterReturnsTrue)) {
        char* e; uint32_t a = (uint32_t)strtoul(g_mem_goto, &e, 16);
        if (e != g_mem_goto) g_mem_addr = a & ~0xFu;
    }
    ImGui::SameLine();
    if (ImGui::Button("Go")) {
        char* e; uint32_t a = (uint32_t)strtoul(g_mem_goto, &e, 16);
        if (e != g_mem_goto) g_mem_addr = a & ~0xFu;
    }
    ImGui::SameLine(); if (ImGui::SmallButton("RAM"))   g_mem_addr = 0x80000000;
    ImGui::SameLine(); if (ImGui::SmallButton("Scratch")) g_mem_addr = 0x1F800000;
    ImGui::SameLine(); if (ImGui::SmallButton("BIOS"))  g_mem_addr = 0x1FC00000;
    ImGui::Separator();

    const int   ROWS = 4096;              // rows addressable from g_mem_addr
    ImGui::BeginChild("##memhex", ImVec2(0, 0), false, ImGuiWindowFlags_HorizontalScrollbar);
    ImGuiListClipper clip; clip.Begin(ROWS);
    while (clip.Step()) {
        for (int row = clip.DisplayStart; row < clip.DisplayEnd; row++) {
            uint32_t base = g_mem_addr + (uint32_t)row * 16;
            char line[128]; int n = 0;
            n += snprintf(line + n, sizeof(line) - n, "%08X  ", base);
            char ascii[17]; ascii[16] = '\0';
            for (int b = 0; b < 16; b++) {
                uint8_t v; bool ok = mem_peek(inter, base + b, &v);
                if (ok) { n += snprintf(line + n, sizeof(line) - n, "%02X ", v);
                          ascii[b] = (v >= 32 && v < 127) ? (char)v : '.'; }
                else    { n += snprintf(line + n, sizeof(line) - n, "-- ");
                          ascii[b] = ' '; }
                if (b == 7) n += snprintf(line + n, sizeof(line) - n, " ");
            }
            ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED);
            ImGui::Text("%s  %s", line, ascii);
            ImGui::PopStyleColor();
        }
    }
    clip.End();
    ImGui::EndChild();
}

// Audio meters (inspector card for Audio mode): produced/consumed, queue, drift.
static void draw_audio_meters(Interconnect* inter) {
    Spu* spu = inter ? &inter->spu : nullptr;
    card_header("Audio", ZS_AUDIO);
    if (!spu) { ImGui::TextDisabled("No SPU"); return; }

    if (ImGui::BeginTable("##aud", 2, ImGuiTableFlags_SizingStretchProp)) {
        auto kv = [](const char* k, const char* v, ImVec4 col) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED); ImGui::TextUnformatted(k); ImGui::PopStyleColor();
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, col); ImGui::TextUnformatted(v); ImGui::PopStyleColor();
        };
        char q[32], d[24];
        snprintf(q, sizeof(q), "%d / %d", spu_ring_used(spu), g_vit_aq_target);
        snprintf(d, sizeof(d), "%+.2f%%", g_vit_drift);
        kv("Queue", q, ZS_TEXT);
        kv("Drift", d, (g_vit_drift > -0.5 && g_vit_drift < 0.5) ? ZS_OK : ZS_WARN);
        char gen[24]; snprintf(gen, sizeof(gen), "%u", spu->total_samples_generated);
        kv("Generated", gen, ZS_TEXT);
        char pk[24]; snprintf(pk, sizeof(pk), "%d / %d", spu->peak_level_left, spu->peak_level_right);
        kv("Peak L/R", pk, ZS_TEXT);
        char un[40];
        snprintf(un, sizeof(un), "%u ev / %u smp", spu->underrun_events, spu->underrun_samples);
        kv("Underruns", un, spu->underrun_events ? ZS_CRIT : ZS_OK);
        char dr[24]; snprintf(dr, sizeof(dr), "%u", spu->dropped_samples);
        kv("Ring drops", dr, spu->dropped_samples ? ZS_WARN : ZS_FAINT);
        bool rev = (spu->control & SPU_CTRL_REVERB_ENABLE);
        char rv[32]; snprintf(rv, sizeof(rv), "%s (SPUCNT %04X)", rev ? "on" : "off", spu->control);
        kv("Reverb", rv, rev ? ZS_TEXT : ZS_FAINT);
        ImGui::EndTable();
    }
}

// VRAM CPU-vs-GPU comparison state (Phase 5). The readback is asynchronous:
// we raise a request and pick the result up on a later frame, identified by a
// sequence number, so the panel never blocks the emulation thread.
struct VramDiffState {
    bool     enabled      = false;
    uint32_t last_seq     = 0;
    bool     awaiting     = false;
    int      cooldown     = 0;      // frames until the next automatic request
    uint32_t total_diff   = 0;      // halfwords that differ at all
    uint32_t colour_diff  = 0;      // ... in the 15 colour bits
    uint32_t mask_diff    = 0;      // ... only in bit 15
    uint32_t gpu_only     = 0;      // GPU has a pixel where the CPU model has 0
    int      first_x      = -1;
    int      first_y      = -1;
};
static VramDiffState g_vram_diff;

static void update_vram_diff(Interconnect* inter) {
    if (!inter) return;
    Renderer* r = &inter->gpu.renderer;

    uint32_t seq = 0;
    const uint16_t* gpu_vram = renderer_get_vram_readback(&seq);

    if (g_vram_diff.awaiting && seq != g_vram_diff.last_seq) {
        g_vram_diff.last_seq = seq;
        g_vram_diff.awaiting = false;

        const uint16_t* cpu_vram = (const uint16_t*)inter->gpu.vram.data;
        uint32_t total = 0, colour = 0, mask = 0, gpu_only = 0;
        int fx = -1, fy = -1;
        for (uint32_t i = 0; i < 1024u * 512u; i++) {
            uint16_t a = cpu_vram[i], b = gpu_vram[i];
            if (a == b) continue;
            total++;
            if ((a & 0x7FFF) != (b & 0x7FFF)) colour++; else mask++;
            if (a == 0 && b != 0) gpu_only++;
            if (fx < 0) { fx = (int)(i % 1024u); fy = (int)(i / 1024u); }
        }
        g_vram_diff.total_diff  = total;
        g_vram_diff.colour_diff = colour;
        g_vram_diff.mask_diff   = mask;
        g_vram_diff.gpu_only    = gpu_only;
        g_vram_diff.first_x     = fx;
        g_vram_diff.first_y     = fy;
    }

    // A full 1024x512 compare is 512K halfwords; once every 30 frames keeps it
    // off the profile while still tracking a moving picture.
    if (g_vram_diff.enabled && !g_vram_diff.awaiting && --g_vram_diff.cooldown <= 0) {
        g_vram_diff.cooldown = 30;
        g_vram_diff.awaiting = true;
        renderer_request_vram_readback(r);
    }
}

static const struct {
    int bit;
    const char* name;
    const char* symbol;
    ImVec4 col;
} g_psx_button_info[16] = {
    { 0,  "SELECT",   "[SEL]", ZS_MUTED },
    { 1,  "L3",       "[L3]",  ZS_FAINT },
    { 2,  "R3",       "[R3]",  ZS_FAINT },
    { 3,  "START",    "[STR]", ZS_OK },
    { 4,  "UP",       "[UP]",  ZS_TEXT },
    { 5,  "RIGHT",    "[RGHT]",ZS_TEXT },
    { 6,  "DOWN",     "[DOWN]",ZS_TEXT },
    { 7,  "LEFT",     "[LEFT]",ZS_TEXT },
    { 8,  "L2",       "[L2]",  ZS_DATA },
    { 9,  "R2",       "[R2]",  ZS_DATA },
    { 10, "L1",       "[L1]",  ZS_DATA },
    { 11, "R1",       "[R1]",  ZS_DATA },
    { 12, "TRIANGLE", "[TRI]", ZS_PS_GREEN },
    { 13, "CIRCLE",   "[CIR]", ZS_PS_PINK },
    { 14, "CROSS",    "[CRS]", ZS_PS_RED },
    { 15, "SQUARE",   "[SQR]", ZS_PS_BLUE }
};

/* A label/value row in a two-column table: the label muted, the value in the
 * mono face so columns of numbers line up. */
static void gp_row(const char* k, const char* v, ImVec4 col) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED); ImGui::TextUnformatted(k); ImGui::PopStyleColor();
    ImGui::TableNextColumn();
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    if (g_font_mono) ImGui::PushFont(g_font_mono);
    ImGui::TextUnformatted(v);
    if (g_font_mono) ImGui::PopFont();
    ImGui::PopStyleColor();
}

// ---------------------------------------------------------------------------
// The pad, drawn
//
// A table of scancodes answers "what is Circle bound to". It does not answer
// "why does nothing happen when I press this", which is a question about a
// physical control — so the pad is drawn, lit live from the same 16-bit word
// the SIO sends the game, and every control on it is the button that rebinds
// it. The shape is the original DualShock's: two grips, a cross, four symbol
// buttons, four shoulders, and the two sticks with the Analog LED between them.
// ---------------------------------------------------------------------------

/* Rebind state, shared by the drawing and the list below it. */
static int  s_rebind_index      = -1;

/* A scancode name short enough to sit on the drawing: "Left Shift" -> "LShift". */
static void key_short_name(int sc, char* out, size_t n) {
    const char* nm = (sc > 0 && sc < SDL_SCANCODE_COUNT) ? SDL_GetScancodeName((SDL_Scancode)sc) : "";
    if (!nm || !nm[0]) { snprintf(out, n, "-"); return; }
    if (strncmp(nm, "Left ", 5) == 0)       snprintf(out, n, "L%.5s", nm + 5);
    else if (strncmp(nm, "Right ", 6) == 0) snprintf(out, n, "R%.5s", nm + 6);
    else                                    snprintf(out, n, "%.6s", nm);
}
static bool s_open_rebind_popup = false;
static bool s_waiting_key_up    = true;

struct PadZone {
    int   idx;            /* PSX button bit, or -1 for a decoration */
    bool  circle;
    ImVec2 a, b;          /* rect corners, or centre + (r,r) for a circle */
};

static bool pad_zone_hit(const PadZone& z, ImVec2 m) {
    if (z.circle) {
        float dx = m.x - z.a.x, dy = m.y - z.a.y;
        return (dx * dx + dy * dy) <= (z.b.x * z.b.x);
    }
    return m.x >= z.a.x && m.x <= z.b.x && m.y >= z.a.y && m.y <= z.b.y;
}

/* Draws the pad and returns the button index under the cursor, or -1. */
static int draw_dualshock(Controller* ctrl, uint16_t state, SioPadMode mode, float scale) {
    const float W = 470.0f * scale, H = 330.0f * scale;
    ImVec2 o = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##padface", ImVec2(W, H));
    bool widget_hovered = ImGui::IsItemHovered();
    ImVec2 mouse = ImGui::GetIO().MousePos;
    ImDrawList* dl = ImGui::GetWindowDrawList();

    auto P = [&](float x, float y) { return ImVec2(o.x + x * scale, o.y + y * scale); };
    auto S = [&](float v) { return v * scale; };

    const ImU32 shell_lo = IM_COL32(26, 33, 48, 255);
    const ImU32 edge     = IM_COL32(70, 86, 118, 255);
    const ImU32 well     = IM_COL32(16, 21, 32, 255);
    /* The pad is a dark object whatever the theme, so what is written on it is a fixed
     * light grey: ZS_MUTED turns dark on a pale theme and vanished into the body. */
    const ImU32 text_col = IM_COL32(176, 186, 204, 255);

    /* --- shell: one moulded silhouette ---
     *
     * Three rounded rectangles gave hard joins where the grips met the body and
     * a blocky outline. The shell is now a pill for the body and two splayed
     * capsules for the grips. Every shape is drawn twice - first all of them
     * grown by the border width in the edge colour, then all of them in the
     * fill colour - so the outline follows the union of the shapes and there
     * is no line across the joins. */
    auto capsule = [&](ImVec2 a, ImVec2 b, float r, ImU32 col) {
        float th = atan2f(b.y - a.y, b.x - a.x);
        dl->PathArcTo(b, r, th - IM_PI * 0.5f, th + IM_PI * 0.5f, 32);
        dl->PathArcTo(a, r, th + IM_PI * 0.5f, th + IM_PI * 1.5f, 32);
        dl->PathFillConvex(col);
    };
    const ImVec2 body_a = P(136, 125), body_b = P(334, 125);
    const ImVec2 lg_a = P(138, 168), lg_b = P(120, 268);
    const ImVec2 rg_a = P(332, 168), rg_b = P(350, 268);
    const float  body_r = S(71), grip_r = S(37), bw = S(1.8f);
    capsule(lg_a, lg_b, grip_r + bw, edge);
    capsule(rg_a, rg_b, grip_r + bw, edge);
    capsule(body_a, body_b, body_r + bw, edge);
    capsule(lg_a, lg_b, grip_r, shell_lo);
    capsule(rg_a, rg_b, grip_r, shell_lo);
    capsule(body_a, body_b, body_r, IM_COL32(40, 50, 70, 255));
    /* A soft highlight along the top of the body, so it reads as a surface. */
    capsule(ImVec2(body_a.x, body_a.y - S(24)), ImVec2(body_b.x, body_b.y - S(24)), S(40), IM_COL32(255, 255, 255, 10));

    /* Shoulders. L2/R2 sit above L1/R1 on the far edge, as on the pad. */
    struct { int idx; float x0, x1, y0, y1; const char* tag; } shoulders[4] = {
        {  8,  92, 168, 20, 40, "L2" },
        { 10,  92, 168, 40, 58, "L1" },
        {  9, 302, 378, 20, 40, "R2" },
        { 11, 302, 378, 40, 58, "R1" },
    };

    std::vector<PadZone> zones;
    zones.reserve(20);

    auto pressed = [&](int idx) { return idx >= 0 && ((state & (1u << idx)) == 0); };

    for (int i = 0; i < 4; i++) {
        ImVec2 a = P(shoulders[i].x0, shoulders[i].y0), b = P(shoulders[i].x1, shoulders[i].y1);
        bool on = pressed(shoulders[i].idx);
        float pill = (b.y - a.y) * 0.5f;
        dl->AddRectFilled(a, b, on ? ImGui::GetColorU32(ZS_DATA) : well, pill);
        dl->AddRect(a, b, edge, pill, 0, S(1.2f));
        ImVec2 ts = ImGui::CalcTextSize(shoulders[i].tag);
        /* Left-aligned: the bound key takes the right end of the bar. */
        dl->AddText(ImVec2(a.x + S(8), (a.y + b.y) * 0.5f - ts.y * 0.5f),
                    on ? IM_COL32(8, 16, 22, 255) : text_col, shoulders[i].tag);
        zones.push_back({ shoulders[i].idx, false, a, b });
    }

    /* --- D-pad: four arms, each its own control --- */
    const ImVec2 dc = P(140, 116);
    const float arm = S(36), thick = S(12);
    struct { int idx; ImVec2 a, b; } dpad[4] = {
        { 4, ImVec2(dc.x - thick, dc.y - arm),   ImVec2(dc.x + thick, dc.y - thick) },  /* UP    */
        { 6, ImVec2(dc.x - thick, dc.y + thick), ImVec2(dc.x + thick, dc.y + arm)   },  /* DOWN  */
        { 7, ImVec2(dc.x - arm,   dc.y - thick), ImVec2(dc.x - thick, dc.y + thick) },  /* LEFT  */
        { 5, ImVec2(dc.x + thick, dc.y - thick), ImVec2(dc.x + arm,   dc.y + thick) },  /* RIGHT */
    };
    dl->AddRectFilled(ImVec2(dc.x - arm - S(4), dc.y - arm - S(4)),
                      ImVec2(dc.x + arm + S(4), dc.y + arm + S(4)), well, S(18));
    for (int i = 0; i < 4; i++) {
        bool on = pressed(dpad[i].idx);
        dl->AddRectFilled(dpad[i].a, dpad[i].b, on ? ImGui::GetColorU32(ZS_DATA) : IM_COL32(38, 47, 66, 255), S(6));
        dl->AddRect(dpad[i].a, dpad[i].b, edge, S(6), 0, S(1.2f));
        zones.push_back({ dpad[i].idx, false, dpad[i].a, dpad[i].b });
    }

    /* --- symbol buttons --- */
    const ImVec2 fc = P(330, 116);
    const float off = S(34), br = S(16);
    struct { int idx; ImVec2 c; ImVec4 col; int glyph; } face[4] = {
        { 12, ImVec2(fc.x, fc.y - off), ZS_PS_GREEN, 0 },   /* triangle */
        { 13, ImVec2(fc.x + off, fc.y), ZS_PS_PINK,  1 },   /* circle   */
        { 14, ImVec2(fc.x, fc.y + off), ZS_PS_BLUE,  2 },   /* cross    */
        { 15, ImVec2(fc.x - off, fc.y), ZS_PS_RED,   3 },   /* square   */
    };
    for (int i = 0; i < 4; i++) {
        bool on = pressed(face[i].idx);
        ImU32 fill = on ? ImGui::GetColorU32(face[i].col) : well;
        dl->AddCircleFilled(face[i].c, br, fill, 48);
        dl->AddCircle(face[i].c, br, edge, 48, S(1.5f));
        ImU32 gl = on ? IM_COL32(10, 14, 20, 255) : ImGui::GetColorU32(face[i].col);
        switch (face[i].glyph) {
            case 0: draw_ps_triangle(dl, face[i].c, br * 0.55f, gl, S(2.0f)); break;
            case 1: draw_ps_circle(dl, face[i].c, br * 0.8f, gl, S(2.0f)); break;
            case 2: draw_ps_cross(dl, face[i].c, br * 0.8f, gl, S(2.0f)); break;
            default: draw_ps_square(dl, face[i].c, br * 0.75f, gl, S(2.0f)); break;
        }
        zones.push_back({ face[i].idx, true, face[i].c, ImVec2(br, br) });
    }

    /* --- SELECT / START --- */
    struct { int idx; float x0, x1; const char* tag; } mid[2] = {
        { 0, 196, 224, "SELECT" },
        { 3, 246, 274, "START"  },
    };
    for (int i = 0; i < 2; i++) {
        ImVec2 a = P(mid[i].x0, 104), b = P(mid[i].x1, 118);
        bool on = pressed(mid[i].idx);
        dl->AddRectFilled(a, b, on ? ImGui::GetColorU32(ZS_OK) : well, S(7));
        dl->AddRect(a, b, edge, S(7));
        ImVec2 ts = ImGui::CalcTextSize(mid[i].tag);
        dl->AddText(ImVec2((a.x + b.x) * 0.5f - ts.x * 0.5f, b.y + S(3)), text_col, mid[i].tag);
        zones.push_back({ mid[i].idx, false, a, b });
    }

    /* --- the Analog LED, in the documented colours --- */
    ImVec4 led = (mode == SIO_PAD_ANALOG) ? ZS_CRIT : (mode == SIO_PAD_STICK) ? ZS_OK : ZS_FAINT;
    ImVec2 lc = P(235, 150);
    dl->AddCircleFilled(lc, S(6), ImGui::GetColorU32(led), 16);
    dl->AddCircle(lc, S(6), edge, 16, S(1.0f));
    {
        const char* tag = "ANALOG";
        ImVec2 ts = ImGui::CalcTextSize(tag);
        dl->AddText(ImVec2(lc.x - ts.x * 0.5f, lc.y + S(9)), text_col, tag);
    }

    /* --- sticks: the well, the cap, and the cap's live offset --- */
    struct { int idx; float cx; int16_t x, y; const char* tag; } sticks[2] = {
        { 1, 196, ctrl->left_x,  ctrl->left_y,  "L3" },
        { 2, 274, ctrl->right_x, ctrl->right_y, "R3" },
    };
    for (int i = 0; i < 2; i++) {
        ImVec2 c = P(sticks[i].cx, 196);
        float r = S(28);
        bool on = pressed(sticks[i].idx);
        dl->AddCircleFilled(c, r, well, 56);
        dl->AddCircle(c, r, edge, 56, S(1.5f));
        float dx = (float)sticks[i].x / 32768.0f * r * 0.55f;
        float dy = (float)sticks[i].y / 32768.0f * r * 0.55f;
        ImVec2 cap = ImVec2(c.x + dx, c.y + dy);
        dl->AddCircleFilled(cap, r * 0.6f, on ? ImGui::GetColorU32(ZS_DATA) : IM_COL32(44, 55, 76, 255), 48);
        dl->AddCircle(cap, r * 0.6f, edge, 48, S(1.0f));
        ImVec2 ts = ImGui::CalcTextSize(sticks[i].tag);
        dl->AddText(ImVec2(c.x - ts.x * 0.5f, c.y + r + S(3)), text_col, sticks[i].tag);
        zones.push_back({ sticks[i].idx, true, c, ImVec2(r, r) });
    }

    /* --- hover, highlight, and the bound key drawn on the control itself --- */
    int hovered = -1;
    if (widget_hovered) {
        for (size_t i = 0; i < zones.size(); i++)
            if (pad_zone_hit(zones[i], mouse)) { hovered = zones[i].idx; break; }
    }
    for (size_t i = 0; i < zones.size(); i++) {
        const PadZone& z = zones[i];
        bool is_hover  = (z.idx == hovered);
        bool is_rebind = (z.idx == s_rebind_index);
        if (!is_hover && !is_rebind) continue;
        ImU32 col = ImGui::GetColorU32(is_rebind ? ZS_WARN : ZS_DATA);
        if (z.circle) dl->AddCircle(z.a, z.b.x + S(3), col, 28, S(2.0f));
        else dl->AddRect(ImVec2(z.a.x - S(3), z.a.y - S(3)), ImVec2(z.b.x + S(3), z.b.y + S(3)),
                         col, S(5), 0, S(2.0f));
    }

    /* The key bound to each control, drawn beside it. The pad used to be a
     * picture you had to hover to learn anything from; now the whole layout
     * reads at a glance, and a rebind in progress shows on the control. */
    {
        ImFont* mono = g_font_mono ? g_font_mono : ImGui::GetFont();
        const float fs = mono->LegacySize * 0.80f;
        for (size_t i = 0; i < zones.size(); i++) {
            const PadZone& z = zones[i];
            int sc = ctrl->key_map[z.idx];
            char lab[16];
            if (z.idx == s_rebind_index) snprintf(lab, sizeof(lab), "...");
            else key_short_name(sc, lab, sizeof(lab));
            ImVec2 ts = mono->CalcTextSizeA(fs, FLT_MAX, 0.0f, lab);
            ImVec2 c, ext;
            if (z.circle) { c = z.a; ext = ImVec2(z.b.x, z.b.x); }
            else { c = ImVec2((z.a.x + z.b.x) * 0.5f, (z.a.y + z.b.y) * 0.5f);
                   ext = ImVec2((z.b.x - z.a.x) * 0.5f, (z.b.y - z.a.y) * 0.5f); }
            ImVec2 at;
            switch (z.idx) {
                case 4:  at = ImVec2(c.x - ts.x * 0.5f, z.a.y - ts.y - S(5)); break;       /* d-pad up    */
                case 6:  at = ImVec2(c.x - ts.x * 0.5f, z.b.y + S(5)); break;              /* d-pad down  */
                case 7:  at = ImVec2(z.a.x - ts.x - S(8), c.y - ts.y * 0.5f); break;       /* d-pad left  */
                case 5:  at = ImVec2(z.b.x + S(8), c.y - ts.y * 0.5f); break;              /* d-pad right */
                case 12: at = ImVec2(c.x + ext.x + S(8), c.y - ts.y * 0.5f); break;        /* triangle    */
                case 14: at = ImVec2(c.x - ts.x * 0.5f, c.y + ext.y + S(5)); break;        /* cross       */
                case 15: at = ImVec2(c.x - ts.x * 0.5f, c.y + ext.y + S(5)); break;        /* square      */
                case 13: at = ImVec2(c.x + ext.x + S(8), c.y - ts.y * 0.5f); break;        /* circle      */
                case 0: case 3: at = ImVec2(c.x - ts.x * 0.5f, z.a.y - ts.y - S(5)); break;/* select/start*/
                case 1: case 2: at = ImVec2(c.x - ts.x * 0.5f, c.y + ext.y + S(15)); break;/* L3/R3       */
                default: at = ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f); break;         /* shoulders   */
            }
            bool active = (z.idx == s_rebind_index);
            if (z.idx >= 8 && z.idx <= 11) {
                /* Shoulder: the key sits on the right edge of the bar, clear of the tag. */
                at = ImVec2(z.b.x - ts.x - S(6), c.y - ts.y * 0.5f);
            }
            ImVec2 p0(at.x - S(3), at.y - S(1)), p1(at.x + ts.x + S(3), at.y + ts.y + S(1));
            dl->AddRectFilled(p0, p1, active ? ImGui::GetColorU32(ImVec4(ZS_WARN.x, ZS_WARN.y, ZS_WARN.z, 0.30f))
                                             : IM_COL32(8, 11, 18, 170), S(3));
            dl->AddText(mono, fs, at, ImGui::GetColorU32(active ? ZS_WARN : ZS_TEXT), lab);
        }
    }

    if (hovered >= 0) {
        int sc = ctrl->key_map[hovered];
        const char* kn = (sc > 0 && sc < SDL_SCANCODE_COUNT) ? SDL_GetScancodeName((SDL_Scancode)sc) : "unbound";
        ImGui::SetTooltip("%s\nkeyboard: %s\nclick to rebind", g_psx_button_info[hovered].name, kn);
    }

    if (widget_hovered && hovered >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        s_rebind_index = hovered;
        s_open_rebind_popup = true;
        s_waiting_key_up = true;
    }

    return hovered;
}

static void draw_controller_mapping_window() {
    if (!g_show_controller_mapping) return;

    /* A phone: the window is the safe area, fixed, with its own Close button. Its
     * desktop minimum (1040 x 560 at the display scale) is wider than the screen, which
     * put the title bar, and the way to close it, off the edge. */
    ImGuiWindowFlags cwin_flags = ImGuiWindowFlags_NoCollapse;
    if (g_touch) {
        ImVec2 a0, a1;
        safe_work_rect(&a0, &a1);
        ImGui::SetNextWindowPos(a0);
        ImGui::SetNextWindowSize(ImVec2(a1.x - a0.x, a1.y - a0.y));
        cwin_flags |= ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoTitleBar |
                      ImGuiWindowFlags_NoSavedSettings;
    } else
    ImGui::SetNextWindowSize(ImVec2(1040.0f * g_ui_scale, 600.0f * g_ui_scale), ImGuiCond_FirstUseEver);
    /* A size saved in imgui.ini from the old two-column layout would clip the
     * bindings table; the window cannot be made narrower than it needs. */
    if (!g_touch) {
        /* Centred each time it opens: a position saved in imgui.ini put it over
         * the mode rail, hiding the rail's labels while the window was up. */
        ImGuiViewport* cv = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(ImVec2(cv->WorkPos.x + cv->WorkSize.x * 0.5f, cv->WorkPos.y + cv->WorkSize.y * 0.5f),
                                ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    }
    if (!g_touch)
        ImGui::SetNextWindowSizeConstraints(ImVec2(1040.0f * g_ui_scale, 560.0f * g_ui_scale),
                                            ImVec2(FLT_MAX, FLT_MAX));
    if (!ImGui::Begin("Controller", g_touch ? nullptr : &g_show_controller_mapping, cwin_flags)) {
        ImGui::End();
        return;
    }
    if (g_touch) {
        const float bw = 132.0f * g_ui_scale;
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Controller");
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - bw);
        if (ImGui::Button("Close", ImVec2(bw, 0.0f))) g_show_controller_mapping = false;
        ImGui::Separator();
    }

    Controller* ctrl = controller_get_active();
    if (!ctrl) {
        ImGui::TextColored(ZS_WARN, "Controller subsystem not active.");
        ImGui::End();
        return;
    }

    /* One read per frame, shared by the drawing and the readouts: the word here
     * is the same one the SIO hands the game. */
    /* The touch pad is part of what the game is told (nothing off Android), so the
     * drawn pad lights for a finger as for a key. */
    uint16_t state = android_host_filter_pad(controller_update(ctrl));
    SioPadMode mode = sio_get_pad_mode(nullptr);

    /* --- left column: the pad --- */
    ImGui::BeginGroup();
    card_header_icon("Pad", ZS_PS_BLUE, draw_icon_pad);
    draw_dualshock(ctrl, state, mode, g_ui_scale * (g_touch ? 0.8f : 1.0f));   /* leaves the tabs their width on a phone */

    ImGui::PushStyleColor(ImGuiCol_Text, ZS_FAINT);
    /* An unwrapped line sets the left column's width; on a phone it would take the tabs' room. */
    if (g_touch) ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetWindowWidth() * 0.34f);
    ImGui::TextWrapped("Lit controls are pressed right now. The key on each one is its binding; "
                       "click a control to change it.");
    if (g_touch) ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::EndGroup();

    ImGui::SameLine(0, 18.0f * g_ui_scale);

    /* --- right column: tabs. Bindings is first because it is what this window
     * is for; the device readout and the pad mode are one click away instead of
     * stacked above it, which pushed the bindings off the bottom. --- */
    ImGui::BeginGroup();
    if (ImGui::BeginTabBar("##padtabs")) {
        if (ImGui::BeginTabItem("Bindings")) {
            /* Presets and clear, as buttons, with the duplicate warning beside them. */
            if (ImGui::Button("WASD + EZXC")) {
                ctrl->key_map[0]  = SDL_SCANCODE_TAB;   ctrl->key_map[3]  = SDL_SCANCODE_SPACE;
                ctrl->key_map[4]  = SDL_SCANCODE_W;     ctrl->key_map[5]  = SDL_SCANCODE_D;
                ctrl->key_map[6]  = SDL_SCANCODE_S;     ctrl->key_map[7]  = SDL_SCANCODE_A;
                ctrl->key_map[8]  = SDL_SCANCODE_LSHIFT; ctrl->key_map[9] = SDL_SCANCODE_LCTRL;
                ctrl->key_map[10] = SDL_SCANCODE_Q;     ctrl->key_map[11] = SDL_SCANCODE_R;
                ctrl->key_map[12] = SDL_SCANCODE_E;     ctrl->key_map[13] = SDL_SCANCODE_C;
                ctrl->key_map[14] = SDL_SCANCODE_Z;     ctrl->key_map[15] = SDL_SCANCODE_X;
            }
            ImGui::SameLine();
            if (ImGui::Button("Arrows + WASD")) {
                ctrl->key_map[4]  = SDL_SCANCODE_UP;    ctrl->key_map[5]  = SDL_SCANCODE_RIGHT;
                ctrl->key_map[6]  = SDL_SCANCODE_DOWN;  ctrl->key_map[7]  = SDL_SCANCODE_LEFT;
                ctrl->key_map[12] = SDL_SCANCODE_W;     ctrl->key_map[13] = SDL_SCANCODE_D;
                ctrl->key_map[14] = SDL_SCANCODE_S;     ctrl->key_map[15] = SDL_SCANCODE_A;
            }
            ImGui::Checkbox("Swap Cross / Circle", &ctrl->swap_cross_circle);

            /* Two controls on one key is almost never what was meant. */
            bool dup[16] = {false};
            int ndup = 0;
            for (int i = 0; i < 16; i++)
                for (int j = i + 1; j < 16; j++)
                    if (ctrl->key_map[i] > 0 && ctrl->key_map[i] == ctrl->key_map[j]) {
                        if (!dup[i]) ndup++;
                        dup[i] = dup[j] = true;
                    }
            if (ndup) {
                ImGui::PushStyleColor(ImGuiCol_Text, ZS_WARN);
                ImGui::TextWrapped("%d controls share a key with another one (marked in amber).", ndup);
                ImGui::PopStyleColor();
            } else {
                ImGui::PushStyleColor(ImGuiCol_Text, ZS_FAINT);
                ImGui::TextWrapped("Click a control on the pad, or a key below, then press the new key.");
                ImGui::PopStyleColor();
            }
            ImGui::Dummy(ImVec2(0, 2.0f * g_ui_scale));

            if (ImGui::BeginTable("keymaptable", 3,
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp |
                                  ImGuiTableFlags_ScrollY,
                                  ImVec2(0, ImGui::GetContentRegionAvail().y - 4.0f))) {
                ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                ImGui::TableSetupColumn("Key",     ImGuiTableColumnFlags_WidthStretch, 1.3f);
                ImGui::TableSetupColumn("",        ImGuiTableColumnFlags_WidthFixed, 34.0f * g_ui_scale);
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableHeadersRow();
                for (int i = 0; i < 16; i++) {
                    bool down = ((state & (1u << i)) == 0);
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    {
                        /* A drawn dot, not a glyph: the UI face has no U+25CF. */
                        ImVec2 dp = ImGui::GetCursorScreenPos();
                        float  r  = 4.0f * g_ui_scale;
                        ImVec2 dc(dp.x + r + 1.0f, dp.y + ImGui::GetTextLineHeight() * 0.5f);
                        ImDrawList* rdl = ImGui::GetWindowDrawList();
                        if (down) rdl->AddCircleFilled(dc, r, ImGui::GetColorU32(g_psx_button_info[i].col), 12);
                        else      rdl->AddCircle(dc, r, ImGui::GetColorU32(ZS_FAINT), 12, 1.2f);
                        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 2.0f * r + 8.0f * g_ui_scale);
                        ImGui::PushStyleColor(ImGuiCol_Text, down ? g_psx_button_info[i].col : ZS_MUTED);
                        ImGui::TextUnformatted(g_psx_button_info[i].name);
                        ImGui::PopStyleColor();
                    }

                    ImGui::TableNextColumn();
                    int sc = ctrl->key_map[i];
                    const char* kn = (sc > 0 && sc < SDL_SCANCODE_COUNT) ? SDL_GetScancodeName((SDL_Scancode)sc) : "unbound";
                    bool waiting = (s_rebind_index == i);
                    ImGui::PushID(i);
                    ImGui::PushStyleColor(ImGuiCol_Text, waiting ? ZS_WARN : dup[i] ? ZS_WARN : sc > 0 ? ZS_TEXT : ZS_FAINT);
                    if (g_font_mono) ImGui::PushFont(g_font_mono);
                    /* The key itself is the button: one click, then the key. */
                    if (ImGui::Selectable(waiting ? "press a key..." : kn, waiting,
                                          ImGuiSelectableFlags_None, ImVec2(0, 0))) {
                        s_rebind_index = i;
                        s_open_rebind_popup = true;
                        s_waiting_key_up = true;
                    }
                    if (g_font_mono) ImGui::PopFont();
                    ImGui::PopStyleColor();

                    ImGui::TableNextColumn();
                    if (sc > 0 && ImGui::SmallButton("x")) ctrl->key_map[i] = 0;
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Unbind");
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Pad mode")) {
            ImGui::Dummy(ImVec2(0, 4));
            const char* names[3] = { "Digital", "Analog", "Stick" };
            const char* subs[3]  = { "LED off - power-on state", "LED red - sticks", "LED green - flight mode" };
            SioPadMode modes[3]  = { SIO_PAD_DIGITAL, SIO_PAD_ANALOG, SIO_PAD_STICK };
            for (int i = 0; i < 3; i++) {
                bool on = (mode == modes[i]);
                ImGui::PushStyleColor(ImGuiCol_Button, on ? ZS_MODE_ON : ZS_PANEL2);
                ImGui::PushStyleColor(ImGuiCol_Text, on ? ZS_DATA : ZS_MUTED);
                if (ImGui::Button(names[i], ImVec2(110.0f * g_ui_scale, 34.0f * g_ui_scale)))
                    sio_set_pad_mode(nullptr, modes[i]);
                ImGui::PopStyleColor(2);
                if (i < 2) ImGui::SameLine();
            }
            ImGui::PushStyleColor(ImGuiCol_Text, ZS_FAINT);
            ImGui::TextUnformatted(subs[mode == SIO_PAD_ANALOG ? 1 : mode == SIO_PAD_STICK ? 2 : 0]);
            ImGui::Dummy(ImVec2(0, 6));
            ImGui::TextWrapped("Digital is the power-on state, as on hardware. Analog and stick append "
                               "adc0-3 to a 42h read; stick mode is the LED-green flight mode a few "
                               "titles ask for by name. F12 or the DS4 touchpad click cycles the mode.");
            ImGui::PopStyleColor();
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Device")) {
            ImGui::Dummy(ImVec2(0, 4));
            const char* dev_name = ctrl->gc ? SDL_GetGamepadName(ctrl->gc) : "keyboard";
            if (ImGui::BeginTable("padinfo", 2, ImGuiTableFlags_SizingStretchProp)) {
                gp_row("Host device", dev_name, ctrl->gc ? ZS_OK : ZS_MUTED);
                gp_row("Light bar", ctrl->gc ? (ctrl->gc_has_led ? "addressable" : "no hidraw access") : "-",
                       ctrl->gc && ctrl->gc_has_led ? ZS_OK : ZS_FAINT);
                char b[64];
                snprintf(b, sizeof(b), "0x%04X", state);
                gp_row("Pad word", b, ZS_DATA);
                snprintf(b, sizeof(b), "%6d, %6d", ctrl->left_x, ctrl->left_y);
                gp_row("Left stick", b, ZS_TEXT);
                snprintf(b, sizeof(b), "%6d, %6d", ctrl->right_x, ctrl->right_y);
                gp_row("Right stick", b, ZS_TEXT);
                uint8_t m1 = 0, m2 = 0;
                sio_get_rumble(nullptr, &m1, &m2);
                snprintf(b, sizeof(b), "large %3u, small %s", m1, m2 ? "on" : "off");
                gp_row("Rumble", b, (m1 || m2) ? ZS_WARN : ZS_FAINT);
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        /* The touch pad has no key to bind: its own settings are one tab here, as the
         * keyboard's bindings are. Only where there is a touch pad. */
        if (g_touch && ImGui::BeginTabItem("Touch")) {
            ImGui::Dummy(ImVec2(0, 4));
            android_ui_touch_settings();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndGroup();

    /* --- rebind capture, from either the pad or the list --- */
    if (s_open_rebind_popup) {
        ImGui::OpenPopup("Rebind");
        s_open_rebind_popup = false;
    }
    if (s_rebind_index >= 0) {
        if (ImGui::BeginPopupModal("Rebind", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("Press a key for %s", g_psx_button_info[s_rebind_index].name);
            ImGui::TextColored(ZS_FAINT, "Escape cancels");
            ImGui::Dummy(ImVec2(0, 6));

            const bool* keys = SDL_GetKeyboardState(NULL);
            if (s_waiting_key_up) {
                bool any_down = false;
                for (int k = 4; k < SDL_SCANCODE_COUNT; k++) if (keys[k]) { any_down = true; break; }
                if (!any_down) s_waiting_key_up = false;
            } else {
                for (int k = 4; k < SDL_SCANCODE_COUNT; k++) {
                    if (!keys[k]) continue;
                    if (k != SDL_SCANCODE_ESCAPE) ctrl->key_map[s_rebind_index] = k;
                    s_rebind_index = -1;
                    s_waiting_key_up = true;
                    ImGui::CloseCurrentPopup();
                    break;
                }
            }
            if (ImGui::Button("Cancel")) {
                s_rebind_index = -1;
                s_waiting_key_up = true;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }

    ImGui::End();
}

static void draw_host_hw_window(Interconnect* inter) {
    (void)inter;
    if (!ws_begin("Host HW", nullptr)) { ImGui::End(); return; }

    /* Everything on this panel is read from the kernel every half second.
     * It used to be a list of typed-in strings, which is worse than no panel:
     * the line that says which GPU has the context is the first thing checked
     * before a rendering difference gets blamed on the emulator, and a
     * hard-coded one always agrees with itself. */
    host_info_sample();
    const HostInfo* h = host_info_get();

    auto kv = [](const char* k, const char* v, ImVec4 col) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED); ImGui::TextUnformatted(k); ImGui::PopStyleColor();
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_Text, col); ImGui::TextUnformatted(v); ImGui::PopStyleColor();
    };

    char buf[192];

    card_header_icon("Machine", ZS_OK, draw_icon_cpu);
    if (ImGui::BeginTable("hosthw_machine", 2, ImGuiTableFlags_SizingStretchProp)) {
        kv("System", h->system, ZS_TEXT);
        if (h->cpu_cores > 0)
            snprintf(buf, sizeof(buf), "%s  (%dC/%dT)", h->cpu_model, h->cpu_cores, h->cpu_threads);
        else
            snprintf(buf, sizeof(buf), "%s  (%dT)", h->cpu_model, h->cpu_threads);
        kv("CPU", buf, ZS_OK);
        kv("Kernel", h->kernel, ZS_FAINT);
        kv("Distribution", h->distro, ZS_FAINT);
        ImGui::EndTable();
    }
    ImGui::Dummy(ImVec2(0, 8));

    card_header_icon("Graphics context", ZS_DATA, draw_icon_gpu);
    if (ImGui::BeginTable("hosthw_gl", 2, ImGuiTableFlags_SizingStretchProp)) {
        kv("Renderer", h->gl_renderer, ZS_DATA);
        kv("Vendor", h->gl_vendor, ZS_TEXT);
        kv("GL version", h->gl_version, ZS_FAINT);
        kv("Driver", h->gl_driver, ZS_TEXT);
        if (h->gpu_request[0]) {
            snprintf(buf, sizeof(buf), "ZS1_GPU=%s — %s", h->gpu_request,
                     h->gpu_request_honoured ? "honoured" : "NOT honoured");
            kv("Request", buf, h->gpu_request_honoured ? ZS_OK : ZS_CRIT);
        } else {
            kv("Request", "ZS1_GPU unset — whatever the system offered", ZS_FAINT);
        }
        ImGui::EndTable();
    }
    if (h->gpu_request[0] && !h->gpu_request_honoured) {
        ImGui::PushStyleColor(ImGuiCol_Text, ZS_WARN);
        ImGui::TextWrapped("The context is not on the requested GPU. Undefined GL behaves "
                           "differently on the two, so a rendering difference seen in this run "
                           "is not evidence about the emulator.");
        ImGui::PopStyleColor();
    }
    ImGui::Dummy(ImVec2(0, 8));

    card_header_icon("Memory", ZS_WARN, draw_icon_ram);
    if (ImGui::BeginTable("hosthw_mem", 2, ImGuiTableFlags_SizingStretchProp)) {
        snprintf(buf, sizeof(buf), "%.1f GB total, %.1f GB available",
                 h->ram_total_mb / 1024.0, h->ram_avail_mb / 1024.0);
        kv("System RAM", buf, ZS_TEXT);
        snprintf(buf, sizeof(buf), "%.0f MB resident", h->rss_mb);
        kv("This process", buf, ZS_TEXT);
        ImGui::EndTable();
    }
    ImGui::Dummy(ImVec2(0, 8));

    card_header_icon("Audio device", ZS_AUDIO, draw_icon_wave);
    if (ImGui::BeginTable("hosthw_audio", 2, ImGuiTableFlags_SizingStretchProp)) {
        kv("Driver", h->audio_driver, ZS_TEXT);
        if (h->audio_freq > 0) {
            snprintf(buf, sizeof(buf), "%d Hz, %d ch", h->audio_freq, h->audio_channels);
            kv("Device format", buf, ZS_TEXT);
            snprintf(buf, sizeof(buf), "%d frames  (%.1f ms)", h->audio_buffer_frames,
                     host_info_audio_latency_ms());
            kv("Device buffer", buf, ZS_TEXT);
        } else {
            kv("Device format", "no device open", ZS_FAINT);
        }
        snprintf(buf, sizeof(buf), "%d / %d samples", g_vit_aq, g_vit_aq_target);
        kv("Emulator ring", buf, ZS_TEXT);
        ImGui::EndTable();
    }
    ImGui::Dummy(ImVec2(0, 8));

    /* Per-thread CPU, as a share of one core, from /proc/self/task on Linux and
     * a Toolhelp thread snapshot on Windows (host_info.c). The bars
     * used to be four constants. Threads are listed as the kernel names them:
     * "GPU" is the renderer thread, "cdrom-read" the async disc reader, and the
     * one marked main is emulation plus UI. */
    card_header_icon("Thread load", ZS_DATA, draw_icon_threads);
    snprintf(buf, sizeof(buf), "%.0f%% of one core across %d threads",
             h->process_cpu_pct, h->thread_count);
    ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED);
    ImGui::TextUnformatted(buf);
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0, 2));

    float avail = ImGui::GetContentRegionAvail().x;
    float label_w = 190.0f * g_ui_scale;
    float bar_h   = 20.0f * g_ui_scale;
    for (int i = 0; i < h->thread_count; i++) {
        const HostThreadLoad* th = &h->threads[i];
        ImGui::PushStyleColor(ImGuiCol_Text, th->is_main ? ZS_TEXT : ZS_MUTED);
        ImGui::Text("%s%s", th->name, th->is_main ? "  (emu+UI)" : "");
        ImGui::PopStyleColor();
        ImGui::SameLine(label_w);
        char pct[16]; snprintf(pct, sizeof(pct), "%.1f%%", th->cpu_pct);
        ImVec4 col = th->cpu_pct > 90.0 ? ZS_WARN : (th->is_main ? ZS_DATA : ZS_OK);
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, col);
        if (g_font_mono) ImGui::PushFont(g_font_mono);
        ImGui::ProgressBar((float)(th->cpu_pct / 100.0), ImVec2(avail - label_w, bar_h), pct);
        if (g_font_mono) ImGui::PopFont();
        ImGui::PopStyleColor();
    }
    if (h->thread_count == 0) {
        ImGui::PushStyleColor(ImGuiCol_Text, ZS_FAINT);
#ifdef _WIN32
        ImGui::TextUnformatted("The thread snapshot is not readable here.");
#else
        ImGui::TextUnformatted("/proc/self/task is not readable here.");
#endif
        ImGui::PopStyleColor();
    }

    android_ui_host_section();   /* the Android build's device section; empty elsewhere */

    ImGui::End();
}

// ---------------------------------------------------------------------------
// Pinned Lua watches (docs/ui/README.md phase 6)
//
// A tile is an expression and its value. The expressions go through
// lua_debug_eval_expr(), which is the same interpreter the Script console uses,
// so anything the emu.* surface exposes can be pinned without adding a panel
// for it. Two containment rules, both from the standing constraint that the
// panels cost and the core does not:
//   * evaluation happens only while this panel is being drawn, and
//   * at most WATCH_EVAL_INTERVAL frames apart, not every frame.
// An expression that fails shows its error in place of the value rather than
// logging one line per refresh.
// ---------------------------------------------------------------------------

#define WATCH_MAX 8
#define WATCH_EVAL_INTERVAL 6

struct PinnedWatch {
    char expr[96];
    char val[96];
    bool ok;
};

static PinnedWatch g_watches[WATCH_MAX] = {
    { "emu.pc()",                      "", true },
    { "emu.gpustat()",                 "", true },
    { "emu.cycles()",                  "", true },
    { "select(9, emu.audio_stats())",  "", true },
};
static int g_watch_count = 4;
static int g_watch_frame = 0;

static void draw_pinned_watches(void) {
    card_header_icon("Pinned Watches", ZS_PS_YELLOW, draw_icon_pin);

    if (++g_watch_frame >= WATCH_EVAL_INTERVAL) {
        g_watch_frame = 0;
        /* g_watch_count never exceeds WATCH_MAX (the add button checks), but
         * with C and C++ in one LTO unit gcc inlines lua_debug_eval_expr() here
         * and cannot see that, and warns of a write past g_watches. The bound
         * says it where the compiler can read it. */
        const int n = g_watch_count < WATCH_MAX ? g_watch_count : WATCH_MAX;
        for (int i = 0; i < n; i++)
            g_watches[i].ok = lua_debug_eval_expr(g_watches[i].expr,
                                                  g_watches[i].val, sizeof(g_watches[i].val));
    }

    const ImVec4 tile_cols[4] = { ZS_DATA, ZS_AUDIO, ZS_OK, ZS_WARN };

    /* Two tiles a row only when each gets room for an expression and a 64-bit
     * value; in a narrow inspector they stack instead of running off the edge. */
    int tile_cols_n = ImGui::GetContentRegionAvail().x >= 520.0f * g_ui_scale ? 2 : 1;
    if (ImGui::BeginTable("watchtiles", tile_cols_n, ImGuiTableFlags_SizingStretchSame)) {
        for (int i = 0; i < g_watch_count; i++) {
            PinnedWatch& w = g_watches[i];
            ImGui::TableNextColumn();
            ImGui::PushID(i);

            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImVec2 p0 = ImGui::GetCursorScreenPos();
            float wdt = ImGui::GetContentRegionAvail().x;
            float hgt = 52.0f * g_ui_scale;
            ImVec2 p1 = ImVec2(p0.x + wdt, p0.y + hgt);
            ImVec4 col = w.ok ? tile_cols[i & 3] : ZS_CRIT;

            dl->AddRectFilledMultiColor(p0, p1,
                ImGui::GetColorU32(ZS_PANEL2), ImGui::GetColorU32(ZS_PANEL),
                ImGui::GetColorU32(ZS_PANEL), ImGui::GetColorU32(ZS_PANEL2));
            dl->AddRect(p0, p1, ImGui::GetColorU32(ZS_LINE), 10.0f);
            dl->AddRectFilled(p0, ImVec2(p0.x + 3.0f, p1.y), ImGui::GetColorU32(col), 3.0f);

            /* Text is clipped to the tile: a long expression or value is cut at
             * the tile's edge (the tooltip has the whole of it). */
            dl->PushClipRect(ImVec2(p0.x + 4.0f, p0.y), ImVec2(p1.x - 4.0f, p1.y), true);
            dl->AddText(ImVec2(p0.x + 10.0f, p0.y + 5.0f), ImGui::GetColorU32(ZS_MUTED), w.expr);
            ImFont* vf = g_font_mono ? g_font_mono : ImGui::GetFont();
            dl->AddText(vf, vf->LegacySize,
                        ImVec2(p0.x + 10.0f, p0.y + 5.0f + ImGui::GetTextLineHeight()),
                        ImGui::GetColorU32(col), w.val[0] ? w.val : "-");
            dl->PopClipRect();

            /* The whole tile is the hit box: click to edit, right-click to drop. */
            ImGui::InvisibleButton("##tile", ImVec2(wdt, hgt));
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s\nClick to edit, right-click to remove", w.expr);
                dl->AddRect(p0, p1, ImGui::GetColorU32(col), 6.0f, 0, 1.0f);
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) ImGui::OpenPopup("##editwatch");
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                for (int k = i; k < g_watch_count - 1; k++) g_watches[k] = g_watches[k + 1];
                g_watch_count--;
                ImGui::PopID();
                continue;
            }

            if (ImGui::BeginPopup("##editwatch")) {
                ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED);
                ImGui::TextUnformatted("Lua expression — the Script console's emu.* surface");
                ImGui::PopStyleColor();
                ImGui::SetNextItemWidth(340.0f);
                if (ImGui::InputText("##expr", w.expr, sizeof(w.expr),
                                     ImGuiInputTextFlags_EnterReturnsTrue)) {
                    w.ok = lua_debug_eval_expr(w.expr, w.val, sizeof(w.val));
                    ImGui::CloseCurrentPopup();
                }
                if (!w.ok) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ZS_CRIT);
                    ImGui::TextWrapped("%s", w.val);
                    ImGui::PopStyleColor();
                }
                ImGui::EndPopup();
            }
            ImGui::Dummy(ImVec2(0, 4.0f));
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (g_watch_count < WATCH_MAX) {
        if (ImGui::SmallButton("+ Pin an expression")) {
            snprintf(g_watches[g_watch_count].expr, sizeof(g_watches[0].expr), "emu.pc()");
            g_watches[g_watch_count].val[0] = '\0';
            g_watches[g_watch_count].ok = true;
            g_watch_count++;
            g_watch_frame = WATCH_EVAL_INTERVAL;   /* evaluate on the next draw */
        }
        ImGui::SameLine();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ZS_FAINT);
    ImGui::TextWrapped("evaluated every %d frames, only while visible", WATCH_EVAL_INTERVAL);
    ImGui::PopStyleColor();
}

// Contextual inspector (Pipeline / Script modes): VRAM diff status + audio + watches.
static void draw_inspector_window(Interconnect* inter) {
    if (!ws_begin("Inspector", nullptr)) { ImGui::End(); return; }

    /* The host block is the short form of the Host HW panel: which GPU has the
     * context, what the process is costing, and nothing that has to be kept in
     * step by hand. */
    host_info_sample();
    const HostInfo* host = host_info_get();
    card_header_icon("Host", ZS_OK, draw_icon_cpu);
    if (ImGui::BeginTable("hostinspect", 2, ImGuiTableFlags_SizingStretchProp)) {
        auto kv = [](const char* k, const char* v, ImVec4 col) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED); ImGui::TextUnformatted(k); ImGui::PopStyleColor();
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, col); ImGui::TextUnformatted(v); ImGui::PopStyleColor();
        };
        char hb[160];
        kv("GPU context", host->gl_renderer, host->gpu_request[0] && !host->gpu_request_honoured ? ZS_CRIT : ZS_DATA);
        kv("Driver", host->gl_driver, ZS_TEXT);
        snprintf(hb, sizeof(hb), "%.0f%% of one core, %.0f MB RSS", host->process_cpu_pct, host->rss_mb);
        kv("Process", hb, ZS_TEXT);
        if (host->audio_freq > 0)
            snprintf(hb, sizeof(hb), "%s %d Hz, %.1f ms buffer", host->audio_driver, host->audio_freq,
                     host_info_audio_latency_ms());
        else
            snprintf(hb, sizeof(hb), "%s (no device)", host->audio_driver);
        kv("Audio", hb, ZS_TEXT);
        ImGui::EndTable();
    }
    ImGui::Dummy(ImVec2(0, 6));

    card_header("VRAM: CPU vs GPU", g_vram_diff.total_diff ? ZS_DATA : ZS_FAINT);
    update_vram_diff(inter);

    ImGui::Checkbox("Compare (every 30 frames)", &g_vram_diff.enabled);
    ImGui::SameLine();
    if (ImGui::SmallButton("Sample now") && inter && !g_vram_diff.awaiting) {
        g_vram_diff.awaiting = true;
        renderer_request_vram_readback(&inter->gpu.renderer);
    }

    if (!g_vram_diff.last_seq) {
        ImGui::PushStyleColor(ImGuiCol_Text, ZS_FAINT);
        ImGui::TextWrapped(g_vram_diff.awaiting ? "Waiting for the GPU thread..."
                                                : "No sample taken yet.");
        ImGui::PopStyleColor();
    } else if (ImGui::BeginTable("vramdiff", 2, ImGuiTableFlags_SizingStretchProp)) {
        auto kv = [](const char* k, const char* v, ImVec4 col) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED); ImGui::TextUnformatted(k); ImGui::PopStyleColor();
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, col); ImGui::TextUnformatted(v); ImGui::PopStyleColor();
        };
        const uint32_t total_px = 1024u * 512u;
        char buf[48];
        snprintf(buf, sizeof(buf), "%u  (%.2f%%)", g_vram_diff.total_diff,
                 100.0 * (double)g_vram_diff.total_diff / (double)total_px);
        kv("Differing", buf, g_vram_diff.total_diff ? ZS_DATA : ZS_TEXT);
        snprintf(buf, sizeof(buf), "%u", g_vram_diff.colour_diff);
        kv("Colour bits", buf, g_vram_diff.colour_diff ? ZS_DATA : ZS_FAINT);
        snprintf(buf, sizeof(buf), "%u", g_vram_diff.mask_diff);
        kv("Mask bit only", buf, g_vram_diff.mask_diff ? ZS_DATA : ZS_FAINT);
        snprintf(buf, sizeof(buf), "%u", g_vram_diff.gpu_only);
        kv("GPU-only pixels", buf, g_vram_diff.gpu_only ? ZS_DATA : ZS_FAINT);
        if (g_vram_diff.first_x >= 0)
            snprintf(buf, sizeof(buf), "%d, %d", g_vram_diff.first_x, g_vram_diff.first_y);
        else
            snprintf(buf, sizeof(buf), "none");
        kv("First mismatch", buf, ZS_TEXT);
        snprintf(buf, sizeof(buf), "#%u", g_vram_diff.last_seq);
        kv("Sample", buf, ZS_FAINT);
        ImGui::EndTable();
    }
    ImGui::Dummy(ImVec2(0, 6));

    draw_audio_meters(inter);
    ImGui::Dummy(ImVec2(0, 6));

    draw_pinned_watches();

    ImGui::End();
}

/* One line along the bottom: how many errors and warnings there have been, the last
 * of either, and the switch for the tabbed log dock. The dock is closed by default
 * (it was empty at INFO and took a quarter of the screen); the first ERROR opens it
 * once, so a failure is not missed by a closed panel. */
static void draw_log_strip(float h) {
    const float s = g_ui_scale;
    uint32_t errs, warns; int lvl, cat; char last[200];
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        errs = g_log_errors; warns = g_log_warns; lvl = g_log_last_level; cat = g_log_last_cat;
        snprintf(last, sizeof(last), "%s", g_log_last);
    }
    if (errs > 0 && !g_log_auto_opened && !g_touch) { g_log_auto_opened = true; if (!g_log_dock_open) log_dock_set(true); }

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ZS_PANEL);
    ImGui::BeginChild("##LogStrip", ImVec2(0, h), false, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float W = ImGui::GetContentRegionAvail().x;
    ImFont* mono = g_font_mono ? g_font_mono : ImGui::GetFont();
    const float fs = mono->LegacySize * 0.95f, ph = fs + 12.0f * s;
    const float y = p0.y + (h - ph) * 0.5f;
    dl->AddLine(p0, ImVec2(p0.x + W, p0.y), ImGui::GetColorU32(ZS_LINE), 1.0f);

    float x = p0.x + 14.0f * s;
    auto pill = [&](const char* txt, ImVec4 col, bool lit) {
        float tw = mono->CalcTextSizeA(fs, FLT_MAX, 0.0f, txt).x, pw = tw + 28.0f * s;
        ImVec2 a(x, y), b(x + pw, y + ph);
        dl->AddRectFilled(a, b, ImGui::GetColorU32(ImVec4(col.x, col.y, col.z, lit ? 0.16f : 0.06f)), ph * 0.5f);
        dl->AddRect(a, b, ImGui::GetColorU32(ImVec4(col.x, col.y, col.z, lit ? 0.5f : 0.25f)), ph * 0.5f);
        const ImVec2 gc(a.x + 13.0f * s, a.y + ph * 0.5f);
        const ImU32 gcol = ImGui::GetColorU32(lit ? col : ZS_FAINT);
        if (col.x == ZS_CRIT.x && col.y == ZS_CRIT.y) {      /* a cross for errors, a triangle for warnings */
            dl->AddLine(ImVec2(gc.x - 3.5f * s, gc.y - 3.5f * s), ImVec2(gc.x + 3.5f * s, gc.y + 3.5f * s), gcol, 1.7f * s);
            dl->AddLine(ImVec2(gc.x - 3.5f * s, gc.y + 3.5f * s), ImVec2(gc.x + 3.5f * s, gc.y - 3.5f * s), gcol, 1.7f * s);
        } else {
            dl->AddTriangle(ImVec2(gc.x, gc.y - 4.0f * s), ImVec2(gc.x + 4.6f * s, gc.y + 3.4f * s),
                            ImVec2(gc.x - 4.6f * s, gc.y + 3.4f * s), gcol, 1.5f * s);
        }
        dl->AddText(mono, fs, ImVec2(a.x + 24.0f * s, a.y + (ph - fs) * 0.5f), ImGui::GetColorU32(lit ? col : ZS_MUTED), txt);
        x += pw + 8.0f * s;
    };
    char b1[32], b2[32];
    snprintf(b1, sizeof(b1), "%u error%s", errs, errs == 1 ? "" : "s");
    snprintf(b2, sizeof(b2), "%u warning%s", warns, warns == 1 ? "" : "s");
    pill(b1, ZS_CRIT, errs > 0);
    pill(b2, ZS_WARN, warns > 0);

    /* The switch, right-aligned. */
    const char* sw = g_log_dock_open ? "Hide logs" : "Show logs";
    const float swtw = mono->CalcTextSizeA(fs, FLT_MAX, 0.0f, sw).x, swpw = swtw + 30.0f * s;
    ImVec2 sa(p0.x + W - swpw - 14.0f * s, y), sb(sa.x + swpw, y + ph);
    ImGui::SetCursorScreenPos(sa);
    if (ImGui::InvisibleButton("##logsw", ImVec2(swpw, ph))) log_dock_set(!g_log_dock_open);
    const bool hov = ImGui::IsItemHovered();
    dl->AddRectFilled(sa, sb, ImGui::GetColorU32(hov ? zs_mix(ZS_PANEL2, ZS_LINE, 0.5f) : ZS_PANEL2), ph * 0.5f);
    dl->AddRect(sa, sb, ImGui::GetColorU32(ZS_LINE), ph * 0.5f);
    dl->AddText(mono, fs, ImVec2(sa.x + 14.0f * s, sa.y + (ph - fs) * 0.5f), ImGui::GetColorU32(ZS_TEXT), sw);
    {   /* a chevron that points where the dock will go */
        const float cx = sb.x - 12.0f * s, cy = sa.y + ph * 0.5f, k = 3.4f * s;
        const float d = g_log_dock_open ? 1.0f : -1.0f;
        dl->AddLine(ImVec2(cx - k, cy - d * k * 0.5f), ImVec2(cx, cy + d * k * 0.5f), ImGui::GetColorU32(ZS_MUTED), 1.5f * s);
        dl->AddLine(ImVec2(cx, cy + d * k * 0.5f), ImVec2(cx + k, cy - d * k * 0.5f), ImGui::GetColorU32(ZS_MUTED), 1.5f * s);
    }

    /* The last error or warning, as much of it as fits. */
    if (last[0]) {
        char line[260];
        snprintf(line, sizeof(line), "[%s] %s", log_category_name((LogCategory)cat), last);
        const float x0 = x + 6.0f * s, x1 = sa.x - 12.0f * s;
        if (x1 - x0 > 60.0f * s) {
            dl->PushClipRect(ImVec2(x0, y), ImVec2(x1, y + ph), true);
            dl->AddText(mono, fs, ImVec2(x0, y + (ph - fs) * 0.5f),
                        ImGui::GetColorU32(lvl == LOG_LEVEL_ERROR ? ZS_CRIT : ZS_MUTED), line);
            dl->PopClipRect();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

// ---------------------------------------------------------------------------
// Per-mode dock layout — rebuilt when the mode changes. The emulated screen is
// pinned to the top of the stage in every mode; "Display" gives it the whole
// stage. Rail (left) and logs (bottom) are constant.
// ---------------------------------------------------------------------------

static void rebuild_layout(ImGuiID dockspace_id) {
    if (!g_layout_dirty) return;
    g_layout_dirty = false;

    ImGui::DockBuilderRemoveNode(dockspace_id);
    ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace_id, ImGui::GetMainViewport()->Size);

    ImGuiID root = dockspace_id;
    /* The log dock exists only while it is open (see the log strip): it is empty at
     * INFO most of the time and took a quarter of the screen. */
    ImGuiID bottom = 0;
    if (g_log_dock_open && !g_touch) bottom = ImGui::DockBuilderSplitNode(root, ImGuiDir_Down, 0.22f, nullptr, &root);

    // Windows this mode wants in body (stage) and inspector.
    const char* body = nullptr;   // main mode window under the screen
    const char* insp = nullptr;   // right inspector window
    const char* insp2 = nullptr;
    bool full_display = false;
    /* Event recording follows the mode, not just the window: leaving the Frame
     * mode has to stop it even if the window object still exists in the dock. */
    if (g_mode != MODE_FRAME) frame_events_set_enabled(false);
    switch (g_mode) {
        case MODE_PIPELINE: body = "Pipeline";    insp = "Inspector"; break;
        case MODE_DISPLAY:  full_display = true;  break;
        case MODE_FRAME:    body = "Frame";       break;
        case MODE_CODE:     body = "Disassembly"; insp = "CPU Registers"; insp2 = "Breakpoints"; break;
        case MODE_MEMORY:   body = "Memory";      insp = "CPU Registers"; break;
        case MODE_AUDIO:    body = "SPU Debug";   insp = "Audio Meters"; break;
        case MODE_VRAM:     body = "VRAM Viewer"; break;
        case MODE_HOST:     body = "Host HW";     insp = "Inspector"; break;
        case MODE_SCRIPT:   body = "Lua Console"; insp = "Inspector"; break;
    }

    if (g_touch) {
        /* A phone: one panel at a time, full screen, the mode's panels as tabs
         * across the top (Material's primary tabs) - the work first, then the
         * picture, then the inspectors and the logs. Splitting a 411 dp tall
         * screen three ways leaves no panel usable. */
        if (g_mode == MODE_PIPELINE) { body = "Pipeline"; insp = "Inspector"; }
        if (body) ImGui::DockBuilderDockWindow(body, root);
        ImGui::DockBuilderDockWindow("PS1 Display", root);
        if (insp)  ImGui::DockBuilderDockWindow(insp, root);
        if (insp2) ImGui::DockBuilderDockWindow(insp2, root);
        if (g_log_dock_open)
            for (auto& comp : g_log_components)
                ImGui::DockBuilderDockWindow(comp.name, root);
        ImGui::DockBuilderFinish(dockspace_id);
        g_touch_focus = body; g_touch_focus_n = 4;   /* the work first: the last panel docked would be selected */
        return;
    }

    ImGuiID inspector = 0;
    if (g_mode == MODE_PIPELINE) {
        /* The picture and the host figures down the left, the pipeline's two lanes
         * as cards on the right. */
        ImGuiID left_col = ImGui::DockBuilderSplitNode(root, ImGuiDir_Left, 0.30f, nullptr, &root);
        ImGuiID left_bottom;
        ImGuiID left_top = ImGui::DockBuilderSplitNode(left_col, ImGuiDir_Up, 0.46f, nullptr, &left_bottom);
        ImGui::DockBuilderDockWindow("PS1 Display", left_top);
        ImGui::DockBuilderDockWindow("Inspector", left_bottom);
        ImGui::DockBuilderDockWindow("Pipeline", root);
        insp = nullptr;
        body = nullptr;
        full_display = false;
        goto layout_done;
    }
    if (insp) inspector = ImGui::DockBuilderSplitNode(root, ImGuiDir_Right, 0.26f, nullptr, &root);

    if (full_display) {
        ImGui::DockBuilderDockWindow("PS1 Display", root);
    } else {
        ImGuiID stage_bottom;
        /* The picture gets what the mode can spare: the overview modes keep it
         * large, the ones whose body is the work (disassembly, hex, console,
         * VRAM) give most of the height to the body. */
        float top_ratio = 0.40f;
        switch (g_mode) {
            case MODE_CODE: case MODE_MEMORY: case MODE_SCRIPT: case MODE_VRAM: top_ratio = 0.28f; break;
            case MODE_AUDIO: case MODE_HOST: top_ratio = 0.34f; break;
            default: break;
        }
        ImGuiID stage_top = ImGui::DockBuilderSplitNode(root, ImGuiDir_Up, top_ratio, nullptr, &stage_bottom);
        ImGui::DockBuilderDockWindow("PS1 Display", stage_top);
        if (body) ImGui::DockBuilderDockWindow(body, stage_bottom);
    }
    if (insp)  ImGui::DockBuilderDockWindow(insp, inspector);
    if (insp2) ImGui::DockBuilderDockWindow(insp2, inspector);

layout_done:
    // Logs tabbed along the bottom, every mode, while the dock is open.
    if (g_log_dock_open)
        for (auto& comp : g_log_components)
            ImGui::DockBuilderDockWindow(comp.name, bottom);

    ImGui::DockBuilderFinish(dockspace_id);
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

/* --- the two ImGui backend halves, on their own ----------------------------
 *
 * ImGui is in three parts: the context (fonts, imgui.ini, the docking layout,
 * the pinned watches, the toast queue), a platform half bound to the SDL
 * window, and a renderer half bound to the graphics device. A hot backend
 * switch destroys the window and the device, so both halves have to go — but
 * the context must not, or the interface would come back with its layout reset
 * and its fonts reloaded every time somebody changed backend.
 *
 * The asymmetry between the two backends is real and not a shortcut: OpenGL's
 * renderer half is created here, on the thread that holds the context, while
 * Vulkan's needs a VkDevice that renderer_init() has not built yet, so the
 * Vulkan backend brings its own half up and tears it down with the device it
 * belongs to. That is why only the OpenGL side appears below. */
static SDL_Window* g_ui_window_live = nullptr;   /* the file dialog's parent; changes on a renderer switch */

extern "C" void debug_ui_backend_init(SDL_Window* window, void* gl_context, int backend) {
    s_gfx_backend = backend;
    g_ui_window_live = window;
    if (backend == GFX_BACKEND_VULKAN) {
        ImGui_ImplSDL3_InitForVulkan(window);
    } else {
#ifndef ZS1_NO_GL
        ImGui_ImplSDL3_InitForOpenGL(window, (SDL_GLContext)gl_context);
        ImGui_ImplOpenGL3_Init("#version 330");
#else
        (void)gl_context;   /* no OpenGL in this build: renderer.c never selects it */
#endif
    }
}

extern "C" void debug_ui_backend_shutdown(void) {
    /* The Vulkan renderer half is shut down by its own backend, which owns the
     * device it was built against. */
#ifndef ZS1_NO_GL
    if (s_gfx_backend != GFX_BACKEND_VULKAN) ImGui_ImplOpenGL3_Shutdown();
#endif
    ImGui_ImplSDL3_Shutdown();
}

extern "C" void debug_ui_init(SDL_Window* window, void* gl_context, int backend) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO(); (void)io;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;

    /* Fonts and scale.
     *
     * The interface used to load one 15 px face and then push it again for the
     * "monospace" log windows, which is why the logs never looked monospaced:
     * Fonts[0] is the same proportional face. Three faces are loaded here — UI,
     * a display size for panel titles, and a real mono for logs, disassembly
     * and hex — each at the display's scale, because 15 px on a 1440p laptop
     * panel is a squint, not a design.
     *
     * ZS1_UI_SCALE overrides the automatic factor for anyone whose display
     * disagrees. */
    float ui_scale = 1.0f;
    if (const char* env = getenv("ZS1_UI_SCALE")) {
        float v = (float)atof(env);
        if (v >= 0.6f && v <= 3.0f) ui_scale = v;
    } else {
        float dsp = SDL_GetWindowDisplayScale(window);
        if (dsp >= 1.05f) {
            ui_scale = dsp;                 /* the compositor already says so */
        } else {
            int pw = 0, ph = 0;
            SDL_GetWindowSizeInPixels(window, &pw, &ph);
            ui_scale = (ph >= 2000) ? 1.6f : (ph >= 1300) ? 1.25f : 1.0f;
        }
    }
    g_ui_scale = ui_scale;

    ImFontConfig font_cfg;
    font_cfg.OversampleH = 2;
    font_cfg.OversampleV = 2;
    font_cfg.PixelSnapH = true;

    auto load_first = [&](const char* const* paths, int n, float px) -> ImFont* {
        for (int i = 0; i < n; i++)
            if (access(paths[i], F_OK) == 0)
                return io.Fonts->AddFontFromFileTTF(paths[i], px, &font_cfg);
        return nullptr;
    };

    /* The faces the interface is designed in ship with the emulator (assets/fonts,
     * both under the SIL OFL, licences beside them), so it looks the same on every
     * machine instead of taking whatever the distribution happens to have. They
     * are looked for next to the executable first, then in the working directory;
     * the system faces below stay as the fallback when neither has them. */
    auto load_bundled = [&](const char* name, float px) -> ImFont* {
        const char* base = SDL_GetBasePath();
        char path[640];
        const char* const roots[2] = { base ? base : "", "" };
        for (int r = 0; r < 2; r++) {
            snprintf(path, sizeof(path), "%sassets/fonts/%s", roots[r], name);
            if (access(path, R_OK) == 0)
                return io.Fonts->AddFontFromFileTTF(path, px, &font_cfg);
        }
        return nullptr;
    };
    g_font_ui   = load_bundled("Inter-Regular.otf",       16.0f * ui_scale);
    g_font_mono = load_bundled("JetBrainsMono-Regular.ttf", 14.5f * ui_scale);
    g_font_h1   = load_bundled("Inter-SemiBold.otf",      19.0f * ui_scale);

    static const char* ui_paths[] = {
        "/usr/share/fonts/truetype/inter-zorin-os/Inter-Regular.ttf",
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    };
    static const char* ui_semibold_paths[] = {
        "/usr/share/fonts/truetype/inter-zorin-os/Inter-SemiBold.ttf",
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-M.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
    };
    static const char* mono_paths[] = {
        "/usr/share/fonts/truetype/jetbrains-mono-zorin-os/JetBrainsMono-Regular.ttf",
        "/usr/share/fonts/truetype/roboto-mono-zorin-os/RobotoMono-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
    };

    if (!g_font_ui)   g_font_ui   = load_first(ui_paths,       4, 16.0f * ui_scale);
    if (!g_font_mono) g_font_mono = load_first(mono_paths,     4, 14.5f * ui_scale);
    if (!g_font_h1)   g_font_h1   = load_first(ui_semibold_paths, 4, 19.0f * ui_scale);

    if (!g_font_ui) {
        io.Fonts->AddFontDefault();
        io.FontGlobalScale = 1.15f * ui_scale;
    }
    if (!g_font_mono) g_font_mono = g_font_ui;
    if (!g_font_h1)   g_font_h1   = g_font_ui;

    /* Which shell the window opens in. The gameplay shell is the default: it
     * is what a run is for. ZS1_UI=debug opens the workspace instead, which is
     * what a debugging session wants. */
    if (const char* want = getenv("ZS1_UI")) {
        if (strcmp(want, "debug") == 0 || strcmp(want, "workspace") == 0) g_shell = SHELL_DEBUG;
        else if (strcmp(want, "gameplay") == 0 || strcmp(want, "game") == 0) g_shell = SHELL_GAMEPLAY;
    }

    ui_profile_refresh();
    if (g_touch) {
        /* A finger dragging a panel's content is scrolling it, not moving or
         * undocking the panel (touch_drag_scroll). */
        io.ConfigWindowsMoveFromTitleBarOnly = true;
    }
    theme_load_initial();
    apply_zonistation_style();
    ImGui::GetStyle().ScaleAllSizes(ui_scale);

    /* The platform half of ImGui is set up here for either backend; the
     * renderer half is not symmetrical. OpenGL's is initialised right now,
     * while the context is current on this thread. Vulkan's cannot be — it
     * needs a VkDevice that renderer_init() has not created yet — so the Vulkan
     * backend brings it up itself once the device exists. The ImGui *context*
     * is created here in both cases and outlives either, which is what a hot
     * backend switch depends on. */
    debug_ui_backend_init(window, gl_context, backend);

    /* The tabbed log dock starts closed; the log strip opens it. The files below are
     * written either way. */
    for (auto& c : g_log_components) c.is_open = false;
    g_log_dock_open = false;

    /* Open per-component log files (one file per category, lives for whole session) */
    zs_mkdir("logs");
    for (auto& comp : g_log_components) {
        char path[160];
        snprintf(path, sizeof(path), "logs/%s.log", comp.name);
        comp.file = fopen(path, "w");
        if (comp.file) {
            /* Fully buffered, 64 KB. Line buffering turned every emitted line
             * into a write() on whichever thread logged it; at DEBUG that is
             * thousands of syscalls per field on the emulation thread. The
             * buffer is emptied once per field (debug_ui_flush_logs) and by
             * the signal handlers in main.c, so a crash or a Ctrl+C still
             * leaves everything up to the last field on disk. */
            setvbuf(comp.file, NULL, _IOFBF, 64 * 1024);
        }
    }

    log_add_sink(log_sink_callback, nullptr);
}

extern "C" void debug_ui_process_event(SDL_Event* event) {
    ImGui_ImplSDL3_ProcessEvent(event);
}

// ---------------------------------------------------------------------------
// Gameplay shell
//
// The debug workspace is the right interface for finding a bug and the wrong
// one for playing a game: nine view modes, a log dock and an inspector are
// noise when the answer wanted is "does this game run". So the same window has
// two shells. This one shows the emulated screen and nothing else until asked,
// and everything it does show is read from the machine — there is no state here
// that a game could contradict.
//
// Keys: Esc opens the quick menu and steps back out of it, the backquote (or
// F1) hands the window to the debug workspace, F5/F8 save and load the current
// slot and F6/F7 change it, F2 cycles the overlay, F10 pauses, F11 is
// fullscreen, F12 is the Analog button. On the pad, Select + Start opens the
// menu and the D-pad, Cross and Circle drive it. ZS1_UI=debug boots into the
// workspace instead.
// ---------------------------------------------------------------------------

static bool   g_gp_menu_open     = false;
static int    g_gp_menu_idx      = 0;
static int    g_gp_slot          = 0;
static double g_gp_last_input_t  = 0.0;
static ImVec2 g_gp_last_mouse    = ImVec2(0, 0);

/* Where the menu's focus is. The list on the left and the pane on the right
 * are one navigation space driven by the same six inputs (up, down, left,
 * right, confirm, back) whether they come from the keyboard or from the pad,
 * so every control the mouse can reach has an index the other two can reach.
 * The pane's buttons number themselves as they are drawn (g_gp_pane_next) and
 * say how many sit on a row (g_gp_pane_cols). */
static int g_gp_focus      = 0;      /* 0 = list, 1 = pane */
static int g_gp_pane_idx   = 0;
static int g_gp_pane_next  = 0;
static int g_gp_pane_count = 0;
static int g_gp_pane_cols  = 1;

/* A destructive slot action asks twice: the first press arms it, the second
 * within four seconds carries it out. */
static int    g_gp_arm_kind = 0;     /* 0 none, 1 overwrite, 2 load */
static int    g_gp_arm_slot = -1;
static double g_gp_arm_t    = 0.0;

enum { GP_HUD_AUTO = 0, GP_HUD_ALWAYS, GP_HUD_OFF, GP_HUD_COUNT };
static int  g_gp_hud_mode = GP_HUD_AUTO;
static bool g_gp_graph    = true;
static const char* const g_gp_hud_names[GP_HUD_COUNT] = { "Auto-hide", "Always on", "Off" };

/* True while the machine is paused because the menu is up, as opposed to
 * paused by F10 or by the debugger — only the first is undone on close. */
static bool g_gp_menu_paused = false;

/* The pad word the host read this frame (active low, as the SIO sends it) and
 * last frame's, for edges. g_pad_hold keeps the pad away from the game after
 * the interface gives it back until every button has been let go, so the press
 * that closed the menu is not also a press in the game. */
static uint16_t g_pad_word = 0xFFFF;
static uint16_t g_pad_prev = 0xFFFF;
static bool     g_pad_hold = false;

static bool g_req_fullscreen  = false;
static bool g_ws_quit_confirm = false;

struct GpNav { bool up, down, left, right, ok, back; };
static GpNav g_nav = { false, false, false, false, false, false };

/* On a touch screen the focus ring belongs to the keyboard or a pad: it shows
 * once one of them has moved the selection and goes again at the next tap. */
static bool g_nav_seen = false;
static void gp_nav_note(void) {
    if (g_nav.up || g_nav.down || g_nav.left || g_nav.right || g_nav.ok || g_nav.back) g_nav_seen = true;
    if (ImGui::IsMouseClicked(0)) g_nav_seen = false;
}
static bool gp_show_focus(void) { return !g_touch || g_nav_seen; }

/* The shell's own button a finger went down on (gp_btn, the menu's rows): a
 * drag that starts there scrolls instead of pressing it. */

/* Drag to scroll, with a fling, as an Android list does. ImGui scrolls with a
 * wheel or a scrollbar; on a touch screen the content itself is dragged. A drag
 * that starts on nothing or on one of the shell's buttons scrolls the nearest
 * window under the finger that can scroll, and the button press is cancelled so
 * lifting the finger does not click it. Sliders, text fields and the like keep
 * their drag. Called once a frame, before Render; nothing on the desktop. */
static void touch_drag_scroll(void) {
    if (!g_touch) return;
    ImGuiContext& g = *GImGui;
    const ImGuiIO& io = ImGui::GetIO();
    static ImGuiWindow* s_win = nullptr;
    static float s_vel = 0.0f;
    static bool  s_drag = false;
    if (ImGui::IsMouseDown(0)) {
        if (!s_drag) {
            s_vel = 0.0f;
            if (!ImGui::IsMouseDragging(0, 8.0f * g_ui_scale)) return;
            /* Pressing on text or empty space makes ImGui's "move this window" the
             * active id (even for a window that cannot move): that is not a widget
             * to protect, it is exactly where a finger starts a scroll. */
            const bool on_window = g.ActiveIdWindow && g.ActiveId == g.ActiveIdWindow->MoveId;
            if (g.ActiveId != 0 && g.ActiveId != g_touch_btn_id && !on_window) return;
            ImGuiWindow* w = g.HoveredWindow;
            while (w && w->ScrollMax.y <= 0.0f && (w->Flags & ImGuiWindowFlags_ChildWindow)) w = w->ParentWindow;
            if (!w || w->ScrollMax.y <= 0.0f) return;
            s_win  = w;
            s_drag = true;
            if (g.ActiveId) ImGui::ClearActiveID();
        }
        const float dy = io.MouseDelta.y;
        ImGui::SetScrollY(s_win, s_win->Scroll.y - dy);
        s_vel = 0.6f * s_vel + 0.4f * -dy;
    } else {
        s_drag = false;
        g_touch_btn_id = 0;
        if (s_win && fabsf(s_vel) > 0.3f) {
            ImGui::SetScrollY(s_win, s_win->Scroll.y + s_vel);
            s_vel *= 0.94f;
        } else {
            s_win = nullptr;
            s_vel = 0.0f;
        }
    }
}

static ImU32 gp_col(ImVec4 c, float a) { c.w *= a; return ImGui::GetColorU32(c); }

/* The emblem: the four pad glyphs on a ring. Drawn, not loaded — there is no
 * image asset in the tree, and the console maker's own logo is a registered
 * mark that a GPL project has no licence to ship. To use an asset instead,
 * this is the one function to replace. */
static void draw_zs_emblem(ImDrawList* dl, ImVec2 c, float r, float a) {
    float g  = r * 0.27f;
    float d  = r * 0.54f;
    float th = r * 0.085f; if (th < 1.3f) th = 1.3f;
    dl->AddCircleFilled(c, r, IM_COL32(10, 13, 20, (int)(235 * a)), 48);
    dl->AddCircle(c, r, gp_col(ZS_DATA, a * 0.75f), 48, th * 0.8f);
    draw_ps_triangle(dl, ImVec2(c.x, c.y - d), g, gp_col(ZS_PS_GREEN, a), th);
    draw_ps_circle  (dl, ImVec2(c.x + d, c.y), g, gp_col(ZS_PS_RED,   a), th);
    draw_ps_cross   (dl, ImVec2(c.x, c.y + d), g, gp_col(ZS_PS_BLUE,  a), th);
    draw_ps_square  (dl, ImVec2(c.x - d, c.y), g, gp_col(ZS_PS_PINK,  a), th);
}

/* Glass over the game. These sit on whatever the picture happens to be, so they
 * are dark in every theme; only the accents (a dot, a severity) come from it. */
static const ImVec4 GLASS_TEXT  = ImVec4(0.93f, 0.95f, 0.97f, 1.0f);
static const ImVec4 GLASS_MUTED = ImVec4(0.74f, 0.79f, 0.87f, 1.0f);
static ImU32 glass_bg(float a, float k = 150.0f) { return IM_COL32(10, 12, 18, (int)(k * a)); }
static ImU32 glass_edge(float a) { return IM_COL32(255, 255, 255, (int)(38.0f * a)); }

/* Shorten a string to fit a width, ending in "...". A clip rectangle cuts a word in
 * half ("No disc - BIOS sh"); this says that something was left out. */
static void fit_text(ImFont* f, float size, const char* text, float max_w, char* out, size_t n) {
    snprintf(out, n, "%s", text);
    if (f->CalcTextSizeA(size, FLT_MAX, 0.0f, out).x <= max_w) return;
    size_t len = strlen(out);
    while (len > 1) {
        len--;
        while (len > 1 && ((unsigned char)out[len] & 0xC0) == 0x80) len--;   /* never cut inside a UTF-8 sequence */
        char tmp[200];
        snprintf(tmp, sizeof(tmp), "%.*s...", (int)len, text);
        if (f->CalcTextSizeA(size, FLT_MAX, 0.0f, tmp).x <= max_w || len <= 3) { snprintf(out, n, "%s", tmp); return; }
    }
}

/* True while a key cap is drawn on one of the interface's own panels instead of on
 * the game: it then takes the theme's surface colours, which also reads on a pale
 * theme, where the glass white would vanish. */
static bool g_kc_panel = false;

/* A key cap and what it does. Returns the x after it. */
static float gp_keycap(ImDrawList* dl, ImVec2 p, const char* key, const char* label, float a) {
    ImFont* m = g_font_mono ? g_font_mono : ImGui::GetFont();
    ImFont* f = g_font_ui ? g_font_ui : ImGui::GetFont();
    float s  = g_ui_scale;
    float fs = m->LegacySize * 0.92f;
    float kw = m->CalcTextSizeA(fs, FLT_MAX, 0.0f, key).x + 12.0f * s;
    float kh = fs + 8.0f * s;
    const ImVec4 tx = g_kc_panel ? ZS_TEXT  : GLASS_TEXT;
    const ImVec4 mu = g_kc_panel ? ZS_MUTED : GLASS_MUTED;
    dl->AddRectFilled(p, ImVec2(p.x + kw, p.y + kh),
                      g_kc_panel ? gp_col(ZS_PANEL2, a) : IM_COL32(255, 255, 255, (int)(26 * a)), 6.0f * s);
    dl->AddRect(p, ImVec2(p.x + kw, p.y + kh), g_kc_panel ? gp_col(ZS_LINE, a) : glass_edge(a * 1.3f), 6.0f * s);
    dl->AddText(m, fs, ImVec2(p.x + 6.0f * s, p.y + 4.0f * s), gp_col(tx, a), key);
    float x = p.x + kw + 7.0f * s;
    float ls = f->LegacySize * 0.9f;
    dl->AddText(f, ls, ImVec2(x, p.y + (kh - ls) * 0.5f), gp_col(mu, a), label);
    return x + f->CalcTextSizeA(ls, FLT_MAX, 0.0f, label).x + 16.0f * s;
}

/* One-shot requests for the host loop: the shell does not own the machine, it
 * asks. debug_ui_take_* hand them over and clear them. */
static bool g_req_quit        = false;
static bool g_req_state       = false;
static bool g_req_state_save  = false;
static char g_req_state_path[192] = {0};

/* The pending graphics-backend change, and the device list it is chosen from.
 *
 * The list is enumerated once and cached because asking costs a whole
 * VkInstance — created, queried and destroyed — which is not something to do
 * every frame a panel is visible. It cannot change during a session anyway:
 * hot-plugging a GPU is not a case this emulator has. */
static bool             g_req_gfx = false;
static GfxDeviceRequest g_req_gfx_what = { GFX_BACKEND_GL33, -1, 1 };

static GfxDeviceInfo g_gfx_devs[2][8];
static int           g_gfx_dev_count[2] = { -1, -1 };   /* -1 = not asked yet */

static const GfxDeviceInfo* gfx_devices(GfxBackendType type, int* count) {
    int idx = (int)type;
    if (idx < 0 || idx > 1) { *count = 0; return nullptr; }
    if (g_gfx_dev_count[idx] < 0)
        g_gfx_dev_count[idx] = renderer_enumerate_devices(type, g_gfx_devs[idx], 8);
    *count = g_gfx_dev_count[idx];
    return g_gfx_devs[idx];
}

/* What is running right now, so the panel can mark it rather than guess. The
 * device index is what was asked for at the last switch; -1 means the backend
 * picked, which is the honest answer at startup. */
static int g_gfx_live_device = -1;

static void gp_request_gfx(GfxBackendType type, int device_index, uint32_t scale) {
    g_req_gfx = true;
    g_req_gfx_what.type           = type;
    g_req_gfx_what.device_index   = device_index;
    g_req_gfx_what.internal_scale = scale ? scale : 1;
}

struct GpToast { char msg[96]; char sub[80]; double born; ImVec4 col; };
static GpToast g_gp_toasts[4];
static int     g_gp_toast_count = 0;

static void gp_toast(const char* msg, const char* sub, ImVec4 col) {
    if (g_gp_toast_count == 4) {
        memmove(&g_gp_toasts[0], &g_gp_toasts[1], sizeof(GpToast) * 3);
        g_gp_toast_count = 3;
    }
    GpToast& t = g_gp_toasts[g_gp_toast_count++];
    snprintf(t.msg, sizeof(t.msg), "%s", msg ? msg : "");
    snprintf(t.sub, sizeof(t.sub), "%s", sub ? sub : "");
    t.born = ImGui::GetTime();
    t.col = col;
}

static void gp_note_input(void) { g_gp_last_input_t = ImGui::GetTime(); }

static const char* gp_slot_path(int slot) {
    static char path[64];
    snprintf(path, sizeof(path), "savestates/slot%d.zst", slot);
    return path;
}

/* mtime and size of a slot file, so a slot tile can say when it was written
 * rather than claiming something. */
static bool gp_slot_info(int slot, char* out, size_t n) {
    struct stat st;
    if (stat(gp_slot_path(slot), &st) != 0) return false;
    struct tm tmv;
    if (!zs_localtime(&st.st_mtime, &tmv)) return false;
    char when[32];
    strftime(when, sizeof(when), "%d %b %H:%M", &tmv);
    snprintf(out, n, "%s  %.1f MB", when, (double)st.st_size / (1024.0 * 1024.0));
    return true;
}

/* --- slot pictures ---------------------------------------------------------
 *
 * savestate_save() leaves a 160x120 RGB picture beside each state (<slot>.thm).
 * Four textures, created the first time a picture exists and rewritten in place
 * when the file changes: a user texture is handled by the renderer backend the same
 * way the font atlas is (WantCreate, then WantUpdates), on both OpenGL and Vulkan,
 * and one that is never destroyed needs no retirement protocol. */
static ImTextureData* g_gp_thumb_tex[4]   = { nullptr, nullptr, nullptr, nullptr };
static bool           g_gp_thumb_has[4]   = { false, false, false, false };
static time_t         g_gp_thumb_mt[4]    = { 0, 0, 0, 0 };
static off_t          g_gp_thumb_sz[4]    = { 0, 0, 0, 0 };

static void gp_thumb_refresh(int slot) {
    char tp[160];
    if (!savestate_thumbnail_path(gp_slot_path(slot), tp, sizeof(tp))) return;
    struct stat st;
    if (stat(tp, &st) != 0) { g_gp_thumb_has[slot] = false; return; }
    if (g_gp_thumb_has[slot] && st.st_mtime == g_gp_thumb_mt[slot] && st.st_size == g_gp_thumb_sz[slot]) return;

    FILE* f = fopen(tp, "rb");
    if (!f) return;
    unsigned char hdr[8];
    const int W = SAVESTATE_THUMB_W, H = SAVESTATE_THUMB_H;
    static unsigned char rgb[SAVESTATE_THUMB_W * SAVESTATE_THUMB_H * 3];
    bool ok = fread(hdr, 1, 8, f) == 8 && memcmp(hdr, "ZTH1", 4) == 0 &&
              (hdr[4] | (hdr[5] << 8)) == W && (hdr[6] | (hdr[7] << 8)) == H &&
              fread(rgb, 1, sizeof(rgb), f) == sizeof(rgb);
    fclose(f);
    if (!ok) { g_gp_thumb_has[slot] = false; return; }

    ImTextureData* tex = g_gp_thumb_tex[slot];
    if (!tex) {
        tex = IM_NEW(ImTextureData)();
        tex->Create(ImTextureFormat_RGBA32, W, H);
        ImGui::RegisterUserTexture(tex);
        g_gp_thumb_tex[slot] = tex;
    }
    for (int i = 0; i < W * H; i++) {
        unsigned char* d = tex->Pixels + i * 4;
        d[0] = rgb[i * 3]; d[1] = rgb[i * 3 + 1]; d[2] = rgb[i * 3 + 2]; d[3] = 255;
    }
    if (tex->Status == ImTextureStatus_OK) {
        ImTextureRect r = { 0, 0, (unsigned short)W, (unsigned short)H };
        tex->Updates.push_back(r);
        tex->UpdateRect = r;
        tex->UsedRect = r;
        tex->Status = ImTextureStatus_WantUpdates;
    }
    g_gp_thumb_has[slot] = true;
    g_gp_thumb_mt[slot] = st.st_mtime;
    g_gp_thumb_sz[slot] = st.st_size;
}

static void gp_thumbs_release(void) {
    for (int i = 0; i < 4; i++) {
        if (!g_gp_thumb_tex[i]) continue;
        ImGui::UnregisterUserTexture(g_gp_thumb_tex[i]);
        IM_DELETE(g_gp_thumb_tex[i]);
        g_gp_thumb_tex[i] = nullptr;
        g_gp_thumb_has[i] = false;
    }
}

static void gp_request_state(bool save, int slot) {
    g_req_state = true;
    g_req_state_save = save;
    snprintf(g_req_state_path, sizeof(g_req_state_path), "%s", gp_slot_path(slot));
}

// --- HUD ---------------------------------------------------------------------

static bool g_gp_ambient   = true;    /* the side bars take their light from the frame */
static bool g_gp_pace_line = true;    /* the 3 px line along the top */

/* Everything on the Video & HUD page, in one small text file beside zs1_theme.txt
 * (the theme keeps its own). Unknown lines are ignored, so an older file loads. */
static void video_settings_save(void) {
    FILE* f = fopen(ZS_VIDEO_FILE, "w");
    if (!f) return;
    fprintf(f, "aspect=%d\ninteger=%d\nlinear=%d\nscale=%d\nrenderer=%d\n"
               "dither=%d\nhud=%d\ngraph=%d\nambient=%d\npace=%d\n",
            g_vid_aspect, g_vid_integer ? 1 : 0, g_vid_linear ? 1 : 0, g_vid_scale, g_vid_renderer,
            g_vid_dither,
            g_gp_hud_mode, g_gp_graph ? 1 : 0, g_gp_ambient ? 1 : 0, g_gp_pace_line ? 1 : 0);
    fclose(f);
}

static void video_settings_load(void) {
    g_vid_loaded = true;
    FILE* f = fopen(ZS_VIDEO_FILE, "r");
    if (!f) return;
    char line[64];
    int v;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "aspect=%d", &v) == 1 && v >= 0 && v < VID_ASPECT_COUNT) g_vid_aspect = v;
        else if (sscanf(line, "integer=%d", &v) == 1) g_vid_integer = (v != 0);
        else if (sscanf(line, "linear=%d", &v) == 1)  g_vid_linear  = (v != 0);
        else if (sscanf(line, "scale=%d", &v) == 1 && v >= 1 && v <= 16) g_vid_scale = v;
        else if (sscanf(line, "renderer=%d", &v) == 1 && v >= -1 && v <= 1) g_vid_renderer = v;
        else if (sscanf(line, "dither=%d", &v) == 1 && v >= 0 && v < VID_DITHER_COUNT) g_vid_dither = v;
        else if (sscanf(line, "hud=%d", &v) == 1 && v >= 0 && v < GP_HUD_COUNT) g_gp_hud_mode = v;
        else if (sscanf(line, "graph=%d", &v) == 1)   g_gp_graph     = (v != 0);
        else if (sscanf(line, "ambient=%d", &v) == 1) g_gp_ambient   = (v != 0);
        else if (sscanf(line, "pace=%d", &v) == 1)    g_gp_pace_line = (v != 0);
    }
    fclose(f);
}


/* Fill the bars beside the 4:3 picture with light taken from its edge. Sixteen
 * horizontal bands per side, each a single texel of the scanout stretched across
 * the bar; two quads per band whose vertex alpha rises to the band's centre and
 * falls back to zero at the neighbours, so the bands cross-fade into a smooth
 * vertical gradient. No readback and no blur pass: it samples the texture the
 * picture already uses, and costs 32 quads. */
static void gp_draw_ambient(ImDrawList* dl, ImVec2 w0, ImVec2 w1) {
    if (!g_gp_ambient || !g_scanout.valid) return;
    const ScanoutBox& b = g_scanout;
    const float ih = b.p1.y - b.p0.y;
    if (ih < 8.0f) return;
    const int   N    = 14;
    const float step = (w1.y - w0.y) / (float)N;
    const float k    = 1.0f;

    dl->PushClipRect(w0, w1, true);
    dl->PushTexture(ImTextureRef(b.tex));
    for (int side = 0; side < 2; side++) {
        const float xa = side ? b.p1.x : w0.x;        /* bar, left to right */
        const float xb = side ? w1.x   : b.p0.x;
        if (xb - xa < 6.0f) continue;
        /* Three depths into the picture, composited with alphas 1, 1/2 and 1/3, which
         * over a black ground weighs each of them about a third: an average, not the
         * single column at the edge, which in most scenes is the darkest one. */
        static const float depth[3] = { 0.05f, 0.17f, 0.32f }, layer_a[3] = { 1.0f, 0.5f, 0.34f };
        for (int layer = 0; layer < 3; layer++) {
        const float du = (b.uv1.x - b.uv0.x) * depth[layer];
        const float u  = side ? b.uv1.x - du : b.uv0.x + du;
        for (int i = 0; i < N; i++) {
            const float yc = w0.y + ((float)i + 0.5f) * step;
            float t = (yc - b.p0.y) / ih; t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
            const ImVec2 uv(u, b.uv0.y + t * (b.uv1.y - b.uv0.y));
            for (int half = 0; half < 2; half++) {
                const float ya = half ? yc : yc - step, yb = half ? yc + step : yc;
                const float va = half ? 1.0f : 0.0f, vb = half ? 0.0f : 1.0f;
                /* Alpha varies along y only: a product of two ramps is not bilinear, and
                 * split into triangles it shows as diagonal wedges. The fall-off across
                 * the bar is a separate veil below. */
                auto col = [&](float av) {
                    return IM_COL32((int)(255.0f * k), (int)(255.0f * k), (int)(255.0f * k),
                                    (int)(255.0f * av * layer_a[layer]));
                };
                dl->PrimReserve(6, 4);
                const ImDrawIdx idx = (ImDrawIdx)dl->_VtxCurrentIdx;
                dl->PrimWriteIdx(idx); dl->PrimWriteIdx((ImDrawIdx)(idx + 1)); dl->PrimWriteIdx((ImDrawIdx)(idx + 2));
                dl->PrimWriteIdx(idx); dl->PrimWriteIdx((ImDrawIdx)(idx + 2)); dl->PrimWriteIdx((ImDrawIdx)(idx + 3));
                dl->PrimWriteVtx(ImVec2(xa, ya), uv, col(va));
                dl->PrimWriteVtx(ImVec2(xb, ya), uv, col(va));
                dl->PrimWriteVtx(ImVec2(xb, yb), uv, col(vb));
                dl->PrimWriteVtx(ImVec2(xa, yb), uv, col(vb));
            }
        }
        }
    }
    dl->PopTexture();

    /* The veil: the light is held back near the picture's edge and falls away to
     * the window's. It also keeps the overlay text, which sits in the bars, readable
     * over a bright frame (a white logo sampled into the bar). */
    for (int side = 0; side < 2; side++) {
        const float xa = side ? b.p1.x : w0.x, xb = side ? w1.x : b.p0.x;
        if (xb - xa < 6.0f) continue;
        const ImU32 near_c = IM_COL32(0, 0, 0, g_theme_light ? 70 : 105);
        const ImU32 far_c  = IM_COL32(0, 0, 0, g_theme_light ? 150 : 215);
        if (side) dl->AddRectFilledMultiColor(ImVec2(xa, w0.y), ImVec2(xb, w1.y), near_c, far_c, far_c, near_c);
        else      dl->AddRectFilledMultiColor(ImVec2(xa, w0.y), ImVec2(xb, w1.y), far_c, near_c, near_c, far_c);
    }
    dl->PopClipRect();
}

/* The rhythm line: one segment per recent host loop iteration, left to right,
 * green while the field fits its budget, amber and red above it. It replaces the
 * stats card as the thing that is always there, and takes 3 px of the top edge. */
static void gp_draw_pace_line(ImDrawList* dl, ImVec2 w0, ImVec2 w1, float a) {
    if (!g_gp_pace_line || a <= 0.01f) return;
    const float h = 3.0f * g_ui_scale;
    const float seg = (w1.x - w0.x) / (float)ZS_FT_SAMPLES;
    for (int i = 0; i < ZS_FT_SAMPLES; i++) {
        const float v = g_ft[(g_ft_head + i) % ZS_FT_SAMPLES];
        ImVec4 c = ZS_FAINT;
        if (v > 0.0f && g_vit_budget_ms > 0.001) {
            const double over = (double)v / g_vit_budget_ms;
            c = over > 1.8 ? ZS_CRIT : (over > 1.35 ? ZS_WARN : ZS_OK);
        }
        dl->AddRectFilled(ImVec2(w0.x + seg * (float)i, w0.y), ImVec2(w0.x + seg * (float)(i + 1) + 0.6f, w0.y + h),
                          gp_col(c, a * 0.92f));
    }
}

static void gp_draw_hud(Interconnect* inter, float alpha) {
    float s = g_ui_scale;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImVec2 w0 = vp->WorkPos, w1 = ImVec2(w0.x + vp->WorkSize.x, w0.y + vp->WorkSize.y);
    ImDrawList* dl = ImGui::GetForegroundDrawList();

    /* The line is the one part that stays when the rest has faded. */
    const float line_a = (g_gp_menu_open || g_gp_hud_mode == GP_HUD_OFF) ? 0.0f : (alpha > 0.55f ? alpha : 0.55f);
    gp_draw_pace_line(dl, w0, w1, line_a);
    if (alpha <= 0.01f) return;

    bool   pal   = inter && inter->gpu.vmode == Pal;
    double hz    = nominal_hz(inter);
    double fps   = field_rate_hz(inter);   /* fields per real second over half a second */
    double speed = (hz > 0.1) ? (fps / hz) * 100.0 : 0.0;
    ImVec4 scol  = speed >= 98.0 ? ZS_OK : (speed >= 90.0 ? ZS_WARN : ZS_CRIT);

    SioPadMode pad = inter ? sio_get_pad_mode(&inter->sio) : SIO_PAD_DIGITAL;
    ImVec4 led = (pad == SIO_PAD_ANALOG) ? ZS_CRIT : (pad == SIO_PAD_STICK) ? ZS_OK : ZS_FAINT;

    ImFont* mono = g_font_mono ? g_font_mono : ImGui::GetFont();
    ImFont* ui   = g_font_ui   ? g_font_ui   : ImGui::GetFont();
    ImFont* h1   = g_font_h1   ? g_font_h1   : ImGui::GetFont();
    const float ms = mono->LegacySize * 1.02f;

    /* The picture is 4:3 in a wider window: the bars either side are where the
     * overlay lives. With no bar to speak of (a 4:3 window, a stretched mode) it
     * falls back to sitting on the picture, with a plate behind it. */
    const float lbar = g_scanout.valid ? g_scanout.p0.x - w0.x : 0.0f;
    const float rbar = g_scanout.valid ? w1.x - g_scanout.p1.x : 0.0f;
    const bool  bars = lbar >= 150.0f * s && rbar >= 130.0f * s;
    char b[96];

    /* --- the pill, top right: the one number that matters --- */
    snprintf(b, sizeof(b), speed >= 98.0 ? "%.1f fps" : "%.1f fps  %.0f%%", fps, speed);
    float tw = mono->CalcTextSizeA(ms, FLT_MAX, 0.0f, b).x;
    float ph = ms + 14.0f * s, pw = tw + 34.0f * s;
    ImVec2 pp0 = ImVec2(w1.x - 14.0f * s - pw, w0.y + 14.0f * s);
    ImVec2 pp1 = ImVec2(pp0.x + pw, pp0.y + ph);
    dl->AddRectFilled(pp0, pp1, glass_bg(alpha), ph * 0.5f);
    dl->AddRect(pp0, pp1, glass_edge(alpha), ph * 0.5f);
    dl->AddCircleFilled(ImVec2(pp0.x + 14.0f * s, pp0.y + ph * 0.5f), 3.6f * s, gp_col(scol, alpha), 12);
    dl->AddText(mono, ms, ImVec2(pp0.x + 24.0f * s, pp0.y + (ph - ms) * 0.5f), gp_col(GLASS_TEXT, alpha), b);

    /* Hovering it opens the detail: the old stats card, field time, region, the
     * pad and the frame-time bars. */
    ImVec2 hv0 = ImVec2(pp0.x - 6.0f * s, pp0.y - 6.0f * s), hv1 = ImVec2(pp1.x + 6.0f * s, pp1.y + 6.0f * s);
    float open = 0.0f;
    {
        static float s_open = 0.0f;
        const bool hot = ImGui::IsMouseHoveringRect(hv0, hv1, false) ||
                         (s_open > 0.5f && ImGui::IsMouseHoveringRect(ImVec2(pp0.x - 8.0f * s, pp1.y), ImVec2(w1.x, pp1.y + 200.0f * s), false));
        s_open += ((hot ? 1.0f : 0.0f) - s_open) * 0.28f;
        if (s_open < 0.01f) s_open = 0.0f;
        open = s_open;
    }
    if (open > 0.02f) {
        const float a = alpha * open;
        float pad_in = 12.0f * s, big = 28.0f * s, small = ms;
        float w = 268.0f * s;
        float gh = g_gp_graph ? 30.0f * s : 0.0f;
        float h = pad_in * 2.0f + big + 6.0f * s + small * 2.0f + 8.0f * s + (g_gp_graph ? gh + 8.0f * s : 0.0f);
        ImVec2 c1 = ImVec2(w1.x - 14.0f * s, pp1.y + 8.0f * s + h);
        ImVec2 c0 = ImVec2(c1.x - w, c1.y - h);
        dl->AddRectFilled(c0, c1, glass_bg(a, 215.0f), 14.0f * s);
        dl->AddRect(c0, c1, glass_edge(a), 14.0f * s);
        float x = c0.x + pad_in + 2.0f * s, y = c0.y + pad_in;
        snprintf(b, sizeof(b), "%.1f", fps);
        dl->AddText(h1, big, ImVec2(x, y), gp_col(GLASS_TEXT, a), b);
        float fw = h1->CalcTextSizeA(big, FLT_MAX, 0.0f, b).x;
        dl->AddText(mono, small, ImVec2(x + fw + 6.0f * s, y + big - small - 3.0f * s), gp_col(GLASS_MUTED, a), "fps");
        snprintf(b, sizeof(b), "%.0f%%", speed);
        float sfs = big * 0.72f, sw = h1->CalcTextSizeA(sfs, FLT_MAX, 0.0f, b).x;
        dl->AddText(h1, sfs, ImVec2(c1.x - pad_in - sw, y + big - sfs - 1.0f * s), gp_col(scol, a), b);
        y += big + 6.0f * s;
        snprintf(b, sizeof(b), "%.1f of %.1f ms", g_vit_frame_ema, g_vit_budget_ms);
        dl->AddText(mono, small, ImVec2(x, y), gp_col(GLASS_MUTED, a), b);
        y += small + 2.0f * s;
        snprintf(b, sizeof(b), "%s %.2f Hz", pal ? "PAL" : "NTSC", hz);
        dl->AddText(mono, small, ImVec2(x, y), gp_col(GLASS_MUTED, a), b);
        const char* pname = inter ? sio_pad_mode_name(pad) : "pad";
        float pw2 = mono->CalcTextSizeA(small, FLT_MAX, 0.0f, pname).x;
        dl->AddText(mono, small, ImVec2(c1.x - pad_in - pw2, y), gp_col(GLASS_MUTED, a), pname);
        dl->AddCircleFilled(ImVec2(c1.x - pad_in - pw2 - 9.0f * s, y + small * 0.5f), 3.6f * s, gp_col(led, a), 12);
        y += small + 8.0f * s;
        if (g_gp_graph && g_vit_budget_ms > 0.001) {
            float gw = w - pad_in * 2.0f - 2.0f * s, bw = gw / (float)ZS_FT_SAMPLES;
            float top = (float)(g_vit_budget_ms * 2.0);
            dl->AddRectFilled(ImVec2(x, y), ImVec2(x + gw, y + gh), IM_COL32(255, 255, 255, (int)(14 * a)), 6.0f * s);
            for (int i = 0; i < ZS_FT_SAMPLES; i++) {
                float v = g_ft[(g_ft_head + i) % ZS_FT_SAMPLES];
                if (v <= 0.0f) continue;
                float r = v / top; if (r > 1.0f) r = 1.0f;
                double over = (double)v / g_vit_budget_ms;
                ImVec4 c = over > 1.8 ? ZS_CRIT : (over > 1.35 ? ZS_WARN : ZS_OK);
                dl->AddRectFilled(ImVec2(x + bw * (float)i, y + gh * (1.0f - r)),
                                  ImVec2(x + bw * (float)(i + 1), y + gh), gp_col(c, a * 0.9f));
            }
        }
    }

    /* --- what is running, top left --- */
    {
        const char* title = (g_disc_name[0] && strcmp(g_disc_name, "n/a")) ? g_disc_name : "No disc - BIOS shell";
        float ts = h1->LegacySize * 1.08f;
        float x = w0.x + 18.0f * s, y = w0.y + 20.0f * s;
        float avail_w = bars ? lbar - 32.0f * s : 360.0f * s;
        float er = 15.0f * s;
        if (!bars) {   /* on the picture: a plate so it reads over anything */
            float tw2 = h1->CalcTextSizeA(ts, FLT_MAX, 0.0f, title).x;
            if (tw2 > avail_w) tw2 = avail_w;
            dl->AddRectFilled(ImVec2(x - 10.0f * s, y - 8.0f * s),
                              ImVec2(x + er * 2.0f + 12.0f * s + tw2 + 12.0f * s, y + er * 2.0f + 8.0f * s),
                              glass_bg(alpha, 170.0f), 14.0f * s);
        }
        draw_zs_emblem(dl, ImVec2(x + er, y + er), er, alpha);
        float tx = bars ? x : x + er * 2.0f + 12.0f * s;
        float ty = bars ? y + er * 2.0f + 10.0f * s : y + er - ts * 0.5f - 7.0f * s;
        char shown[200];
        fit_text(h1, ts, title, avail_w, shown, sizeof(shown));
        dl->PushClipRect(ImVec2(tx, ty - 2.0f * s), ImVec2(tx + avail_w, ty + ts * 2.6f + 2.0f * s), true);
        dl->AddText(h1, ts, ImVec2(tx, ty), gp_col(GLASS_TEXT, alpha), shown);
        snprintf(b, sizeof(b), "SLOT %d  %s", g_gp_slot, pal ? "PAL" : "NTSC");
        dl->AddText(mono, ms * 0.92f, ImVec2(tx, ty + ts + 4.0f * s), gp_col(ZS_DATA, alpha * 0.95f), b);
        dl->PopClipRect();
    }

    /* --- the pad, bottom left, in the bar --- */
    if (bars) {
        const char* pname = inter ? sio_pad_mode_name(pad) : "pad";
        float tw3 = mono->CalcTextSizeA(ms, FLT_MAX, 0.0f, pname).x;
        float ph3 = ms + 14.0f * s, pw3 = tw3 + 34.0f * s;
        ImVec2 q0 = ImVec2(w0.x + 16.0f * s, w1.y - 16.0f * s - ph3), q1 = ImVec2(q0.x + pw3, q0.y + ph3);
        dl->AddRectFilled(q0, q1, glass_bg(alpha), ph3 * 0.5f);
        dl->AddRect(q0, q1, glass_edge(alpha), ph3 * 0.5f);
        dl->AddCircleFilled(ImVec2(q0.x + 14.0f * s, q0.y + ph3 * 0.5f), 3.6f * s, gp_col(led, alpha), 12);
        dl->AddText(mono, ms, ImVec2(q0.x + 24.0f * s, q0.y + (ph3 - ms) * 0.5f), gp_col(GLASS_TEXT, alpha), pname);
    }

    /* --- what the keys do (a touch screen has none to list) --- */
    if (!g_gp_menu_open && !g_touch) {
        static const char* const keys[8]   = { "Esc", "F5", "F8", "F6 F7", "F10", "F11", "F2", "~" };
        static const char* const labels[8] = { "Menu", "Save", "Load", "Slot", "Pause", "Full", "HUD", "Debug" };
        if (bars) {   /* a column in the right bar */
            float rowh = ms + 8.0f * s + 7.0f * s;
            float x = g_scanout.p1.x + 16.0f * s;
            float y = w1.y - 16.0f * s - rowh * 8.0f + 7.0f * s;
            for (int i = 0; i < 8; i++) gp_keycap(dl, ImVec2(x, y + rowh * (float)i), keys[i], labels[i], alpha);
        } else {      /* a strip along the bottom, on a plate */
            float fsz = ms * 0.86f / 0.92f, lsz = ui->LegacySize * 0.9f, tot = 0.0f;
            for (int i = 0; i < 8; i++)
                tot += mono->CalcTextSizeA(fsz, FLT_MAX, 0.0f, keys[i]).x + 12.0f * s + 7.0f * s +
                       ui->CalcTextSizeA(lsz, FLT_MAX, 0.0f, labels[i]).x + 16.0f * s;
            ImVec2 p = ImVec2(w0.x + 20.0f * s, w1.y - 20.0f * s - (fsz + 8.0f * s));
            dl->AddRectFilled(ImVec2(p.x - 12.0f * s, p.y - 8.0f * s), ImVec2(p.x + tot - 6.0f * s, p.y + fsz + 16.0f * s),
                              glass_bg(alpha, 170.0f), 14.0f * s);
            for (int i = 0; i < 8; i++) p.x = gp_keycap(dl, p, keys[i], labels[i], alpha);
        }
    }
}

/* The machine is stopped and the menu is not the reason: say so, and say how
 * to start it again. Without this a pause taken in the workspace reads as a
 * hang from the gameplay shell. */
static void gp_draw_paused(void) {
    float s = g_ui_scale;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* h1 = g_font_h1 ? g_font_h1 : ImGui::GetFont();
    float fs = h1->LegacySize * 0.95f;
    const char* t = "Paused";
    float tw = h1->CalcTextSizeA(fs, FLT_MAX, 0.0f, t).x;
    float w = tw + 168.0f * s, h = fs + 20.0f * s;
    ImVec2 p0 = ImVec2(vp->WorkPos.x + (vp->WorkSize.x - w) * 0.5f, vp->WorkPos.y + 26.0f * s);
    ImVec2 p1 = ImVec2(p0.x + w, p0.y + h);
    dl->AddRectFilled(p0, p1, glass_bg(1.0f, 225.0f), h * 0.5f);
    dl->AddRect(p0, p1, gp_col(ZS_WARN, 0.8f), h * 0.5f, 0, 1.4f * s);
    float bx = p0.x + 20.0f * s, by = p0.y + 10.0f * s;
    dl->AddRectFilled(ImVec2(bx, by + 1.0f * s), ImVec2(bx + 4.0f * s, by + fs - 1.0f * s), gp_col(ZS_WARN, 1.0f), 2.0f * s);
    dl->AddRectFilled(ImVec2(bx + 9.0f * s, by + 1.0f * s), ImVec2(bx + 13.0f * s, by + fs - 1.0f * s), gp_col(ZS_WARN, 1.0f), 2.0f * s);
    dl->AddText(h1, fs, ImVec2(bx + 24.0f * s, by), gp_col(GLASS_TEXT, 1.0f), t);
    if (!g_touch) gp_keycap(dl, ImVec2(bx + 38.0f * s + tw, by + 1.0f * s), "F10", "Resume", 1.0f);
}

static void gp_draw_toasts(void) {
    if (!g_gp_toast_count) return;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* f = g_font_ui ? g_font_ui : ImGui::GetFont();
    ImFont* m = g_font_mono ? g_font_mono : f;
    float s = g_ui_scale;
    double now = ImGui::GetTime();

    float y = vp->WorkPos.y + vp->WorkSize.y - 28.0f * s;
    for (int i = g_gp_toast_count - 1; i >= 0; i--) {
        GpToast& t = g_gp_toasts[i];
        double age = now - t.born;
        if (age > 3.0) {
            memmove(&g_gp_toasts[i], &g_gp_toasts[i + 1], sizeof(GpToast) * (size_t)(g_gp_toast_count - i - 1));
            g_gp_toast_count--;
            continue;
        }
        float a_out = (age > 2.4) ? (float)(1.0 - (age - 2.4) / 0.6) : 1.0f;
        float a_in  = age < 0.18 ? (float)(age / 0.18) : 1.0f;
        float a = a_out * a_in;
        float lift = (1.0f - a_in) * 10.0f * s;

        float fs = f->LegacySize, ss = m->LegacySize * 0.86f;
        float msg_w = f->CalcTextSizeA(fs, FLT_MAX, 0.0f, t.msg).x;
        float sub_w = t.sub[0] ? m->CalcTextSizeA(ss, FLT_MAX, 0.0f, t.sub).x : 0.0f;
        float w = (msg_w > sub_w ? msg_w : sub_w) + 52.0f * s;
        float h = fs + (t.sub[0] ? ss + 4.0f * s : 0.0f) + 20.0f * s;

        ImVec2 p0 = ImVec2(vp->WorkPos.x + (vp->WorkSize.x - w) * 0.5f, y - h + lift);
        ImVec2 p1 = ImVec2(p0.x + w, p0.y + h);
        dl->AddRectFilled(p0, p1, glass_bg(a, 225.0f), 16.0f * s);
        dl->AddRect(p0, p1, glass_edge(a), 16.0f * s);
        ImVec4 lc = t.col; lc.w = a;
        dl->AddCircleFilled(ImVec2(p0.x + 18.0f * s, p0.y + h * 0.5f), 4.0f * s, ImGui::GetColorU32(lc), 12);
        dl->AddText(f, fs, ImVec2(p0.x + 32.0f * s, p0.y + 10.0f * s), gp_col(GLASS_TEXT, a), t.msg);
        if (t.sub[0])
            dl->AddText(m, ss, ImVec2(p0.x + 32.0f * s, p0.y + 10.0f * s + fs + 3.0f * s), gp_col(GLASS_MUTED, a), t.sub);
        y = p0.y - 8.0f * s;
    }
}

// --- quick menu ---------------------------------------------------------------

/* Menu icons, drawn like the rest of the set: centre, radius, colour, stroke. */
static void draw_icon_resume(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    dl->PathClear();
    dl->PathLineTo(ImVec2(c.x - r * 0.55f, c.y - r * 0.8f));
    dl->PathLineTo(ImVec2(c.x + r * 0.8f,  c.y));
    dl->PathLineTo(ImVec2(c.x - r * 0.55f, c.y + r * 0.8f));
    dl->PathStroke(col, ImDrawFlags_Closed | ImDrawFlags_RoundCornersAll, th);
}
static void draw_icon_save(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    /* a memory card: a body with one clipped corner and a label */
    const float x0 = c.x - r * 0.8f, x1 = c.x + r * 0.8f, y0 = c.y - r, y1 = c.y + r, k = r * 0.5f;
    dl->PathClear();
    dl->PathLineTo(ImVec2(x0, y0)); dl->PathLineTo(ImVec2(x1 - k, y0)); dl->PathLineTo(ImVec2(x1, y0 + k));
    dl->PathLineTo(ImVec2(x1, y1)); dl->PathLineTo(ImVec2(x0, y1));
    dl->PathStroke(col, ImDrawFlags_Closed, th);
    dl->AddRect(ImVec2(c.x - r * 0.42f, c.y + r * 0.05f), ImVec2(c.x + r * 0.42f, c.y + r * 0.62f), col, r * 0.12f, 0, th);
}
static void draw_icon_load(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    /* an arrow dropping into a tray */
    dl->PathClear();
    dl->PathLineTo(ImVec2(c.x - r, c.y + r * 0.1f)); dl->PathLineTo(ImVec2(c.x - r, c.y + r));
    dl->PathLineTo(ImVec2(c.x + r, c.y + r));        dl->PathLineTo(ImVec2(c.x + r, c.y + r * 0.1f));
    dl->PathStroke(col, 0, th);
    dl->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r * 0.45f), col, th);
    dl->PathClear();
    dl->PathLineTo(ImVec2(c.x - r * 0.5f, c.y - r * 0.05f)); dl->PathLineTo(ImVec2(c.x, c.y + r * 0.5f));
    dl->PathLineTo(ImVec2(c.x + r * 0.5f, c.y - r * 0.05f));
    dl->PathStroke(col, 0, th);
}
static void draw_icon_power(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    const float pi = 3.14159265f, gap = 0.62f;
    dl->PathClear();
    dl->PathArcTo(c, r * 0.92f, -pi * 0.5f + gap, -pi * 0.5f + 2.0f * pi - gap, 24);
    dl->PathStroke(col, 0, th);
    dl->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y - r * 0.05f), col, th);
}
static void draw_icon_code(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th) {
    dl->PathClear();
    dl->PathLineTo(ImVec2(c.x - r * 0.45f, c.y - r * 0.6f)); dl->PathLineTo(ImVec2(c.x - r, c.y));
    dl->PathLineTo(ImVec2(c.x - r * 0.45f, c.y + r * 0.6f));
    dl->PathStroke(col, 0, th);
    dl->PathClear();
    dl->PathLineTo(ImVec2(c.x + r * 0.45f, c.y - r * 0.6f)); dl->PathLineTo(ImVec2(c.x + r, c.y));
    dl->PathLineTo(ImVec2(c.x + r * 0.45f, c.y + r * 0.6f));
    dl->PathStroke(col, 0, th);
    dl->AddLine(ImVec2(c.x + r * 0.2f, c.y - r * 0.85f), ImVec2(c.x - r * 0.2f, c.y + r * 0.85f), col, th);
}

struct GpMenuItem { const char* label; const char* key; bool danger; ZsIconFn icon; };

/* Named, because the pane below and the navigation both switch on the index
 * and a bare number breaks silently the moment an entry is inserted. */
enum {
    GP_RESUME = 0, GP_SAVE, GP_LOAD, GP_PADS,
    GP_VIDEO, GP_MACHINE, GP_WORKSPACE, GP_QUIT
};

static const GpMenuItem g_gp_items[] = {
    { "Resume",           "Esc",  false, draw_icon_resume },
    { "Save state",       "F5",   false, draw_icon_save   },
    { "Load state",       "F8",   false, draw_icon_load   },
    { "Controllers",      "",     false, draw_icon_pad    },
    { "Video & HUD",      "",     false, draw_icon_screen },
    { "Machine",          "",     false, draw_icon_cpu    },
    { "Debug workspace",  "~",    false, draw_icon_code   },
    { "Quit",             "",     true,  draw_icon_power  },
};
static const int GP_ITEM_COUNT = (int)(sizeof(g_gp_items) / sizeof(g_gp_items[0]));

static void gp_open_menu(void) {
    g_gp_menu_open = true;
    g_gp_menu_idx  = 0;
    g_gp_focus     = 0;
    g_gp_arm_kind  = 0;
    gp_note_input();
}

static void gp_close_menu(void) {
    g_gp_menu_open = false;
    g_gp_focus     = 0;
    g_gp_arm_kind  = 0;
    g_pad_hold     = true;
    gp_note_input();
}

static bool gp_mouse_moved(void) {
    ImVec2 d = ImGui::GetIO().MouseDelta;
    return d.x != 0.0f || d.y != 0.0f;
}

/* A pane control. It takes the next index in the pane, shows the focus ring
 * when the navigation is on it, and fires on a click or on confirm — one
 * widget, so nothing in a pane is reachable by the mouse alone. A disabled
 * control still takes focus (the cursor has to be able to cross it) and never
 * fires. `on` marks the live choice of a group. */
/* Set just before a gp_btn call to put a picture over its text: a slot tile. The
 * height is what the picture takes of the tile; a null texture draws an empty frame.
 * gp_btn clears both. */
static bool           g_gp_scroll_focus = false;   /* set when the navigation moves; gp_btn scrolls to the focus */
static float          g_btn_pic_h   = 0.0f;
static ImTextureData* g_btn_pic_tex = nullptr;
static bool           g_btn_pic_blank = false;   /* an empty slot: a plain frame, no caption */

static bool gp_btn(const char* label, const char* sub, ImVec2 size, bool disabled, bool on, ImVec4 accent) {
    float s = g_ui_scale;
    const float pic_h = g_btn_pic_h;
    ImTextureData* pic = g_btn_pic_tex;
    const bool pic_blank = g_btn_pic_blank;
    g_btn_pic_h = 0.0f; g_btn_pic_tex = nullptr; g_btn_pic_blank = false;
    int idx = g_gp_pane_next++;
    if (size.x <= 0.0f) size.x = ImGui::GetContentRegionAvail().x;

    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 p1 = ImVec2(p0.x + size.x, p0.y + size.y);
    ImGui::PushID(idx);
    bool clicked = ImGui::InvisibleButton("##gpb", size);
    bool hov = ImGui::IsItemHovered();
    if (ImGui::IsItemActivated()) g_touch_btn_id = ImGui::GetItemID();
    const bool pressed_now = ImGui::IsItemActive();
    ImGui::PopID();
    /* A pointer selects by moving over a control; a finger has no hover. */
    if (!g_touch && hov && gp_mouse_moved()) { g_gp_focus = 1; g_gp_pane_idx = idx; }
    if (g_touch && clicked) { g_gp_focus = 1; g_gp_pane_idx = idx; }
    bool focused = (g_gp_focus == 1 && g_gp_pane_idx == idx);
    const bool ring_shown = focused && gp_show_focus();
    /* A pane taller than the window scrolls, and the arrow keys or the D-pad
     * can move to a control below its edge: bring that one into view. */
    if (focused && g_gp_scroll_focus) {
        ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
        g_gp_scroll_focus = false;
    }

    /* The live choice of a group is a filled accent with the theme's on-accent
     * text (13.8:1 on the default theme); it used to be a dim tint of the accent
     * on the panel, which read worse than the choices that were not selected. A
     * control that cannot act right now (a device that needs a restart) is drawn
     * quieter but stays legible: its sub line says why. */
    ImDrawList* dl = ImGui::GetWindowDrawList();
    /* Touch: a one-line control is a fully rounded Material button, a taller
     * one (a list row, a slot tile) a 16 dp card. */
    const float rr = !g_touch ? 11.0f * s
                   : (pic_h <= 0.0f && size.y <= 52.0f * s) ? size.y * 0.5f : 16.0f * s;
    const float a  = disabled && !on ? 0.72f : 1.0f;
    const bool ring = on && pic_h > 0.0f;   /* a tile with a picture is marked by an outline: a filled one is too loud */
    if (ring) {
        dl->AddRectFilled(p0, p1, gp_col(zs_mix(ZS_PANEL2, accent, 0.14f), 1.0f), rr);
        dl->AddRect(p0, p1, gp_col(accent, 1.0f), rr, 0, 2.2f * s);
    } else if (on) {
        dl->AddRectFilled(p0, p1, gp_col(accent, focused ? 1.0f : 0.94f), rr);
    } else if (g_touch) {
        /* Tonal, no outline; the press is Material's state layer. */
        dl->AddRectFilled(p0, p1, gp_col(ZS_PANEL2, 1.0f), rr);
        if (pressed_now) dl->AddRectFilled(p0, p1, gp_col(ZS_TEXT, 0.10f), rr);
    } else {
        dl->AddRectFilled(p0, p1, gp_col(focused ? zs_mix(ZS_PANEL2, ZS_LINE, 0.35f) : ZS_PANEL2, 1.0f), rr);
        dl->AddRect(p0, p1, gp_col(ZS_LINE, 1.0f), rr);
    }
    if (ring_shown)
        dl->AddRect(ImVec2(p0.x - 2.0f * s, p0.y - 2.0f * s), ImVec2(p1.x + 2.0f * s, p1.y + 2.0f * s),
                    gp_col(on ? ZS_TEXT : accent, 0.95f), rr + 2.0f * s, 0, 2.0f * s);

    ImFont* f = g_font_ui ? g_font_ui : ImGui::GetFont();
    ImFont* m = g_font_mono ? g_font_mono : f;
    float fs = f->LegacySize, ss = m->LegacySize * 0.88f;
    float th = fs + ((sub && sub[0]) ? ss + 3.0f * s : 0.0f);
    /* one inset for pills and cards on touch, so a column of both lines up */
    float tx = p0.x + (g_touch ? 20.0f : 16.0f) * s, ty = p0.y + (size.y - th) * 0.5f;
    if (pic_h > 0.0f) {
        ImVec2 t0 = ImVec2(p0.x + 5.0f * s, p0.y + 5.0f * s), t1 = ImVec2(p1.x - 5.0f * s, p0.y + pic_h);
        if (pic && pic->Status != ImTextureStatus_WantCreate && pic->TexID != ImTextureID_Invalid) {
            dl->AddImageRounded(pic->GetTexRef(), t0, t1, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 8.0f * s);
        } else {
            dl->AddRectFilled(t0, t1, gp_col(ZS_GROUND, 0.7f), 8.0f * s);
            if (!pic_blank) {
                const char* none = pic ? "loading" : "no picture";
                ImVec2 sz = m->CalcTextSizeA(ss, FLT_MAX, 0.0f, none);
                dl->AddText(m, ss, ImVec2((t0.x + t1.x - sz.x) * 0.5f, (t0.y + t1.y - sz.y) * 0.5f),
                            gp_col(ZS_FAINT, 0.9f), none);
            }
        }
        ty = p0.y + pic_h + (size.y - pic_h - th) * 0.5f;
    }
    const bool filled = on && !ring;
    const ImVec4 label_c = filled ? ZS_ON_ACCENT : (ring ? accent : ZS_TEXT);
    const ImVec4 sub_c   = filled ? ZS_ON_ACCENT : ZS_MUTED;
    dl->PushClipRect(p0, p1, true);
    dl->AddText(f, fs, ImVec2(tx, ty), gp_col(label_c, a), label);
    if (sub && sub[0])
        dl->AddText(m, ss, ImVec2(tx, ty + fs + 3.0f * s), gp_col(sub_c, filled ? 0.78f : a), sub);
    dl->PopClipRect();

    if (focused && g_nav.ok) clicked = true;
    return clicked && !disabled;
}

static void gp_pane_text(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0, 6.0f * g_ui_scale));
}

static void gp_draw_slots(bool save_mode) {
    float s = g_ui_scale;
    g_gp_pane_cols = 2;
    gp_pane_text(save_mode
        ? (g_touch ? "Writes the whole machine: CPU, RAM, VRAM, SPU RAM, the drive. Tap a slot; "
                     "overwriting asks twice."
                   : "Writes the whole machine: CPU, RAM, VRAM, SPU RAM, the drive. F5 and F8 use the "
                     "highlighted slot; F6 and F7 change it. Overwriting asks twice.")
        : "Loading replaces the running session, so it asks twice. States written by an older "
          "format are refused rather than loaded.");

    double now = ImGui::GetTime();
    if (g_gp_arm_kind && now - g_gp_arm_t > 4.0) g_gp_arm_kind = 0;

    float gap = 10.0f * s;
    float bw = (ImGui::GetContentRegionAvail().x - gap) * 0.5f;
    /* The pictures are looked for twice a second, not every frame. */
    {
        static double s_last = -10.0;
        if (ImGui::GetTime() - s_last > 0.5) { for (int i = 0; i < 4; i++) gp_thumb_refresh(i); s_last = ImGui::GetTime(); }
    }
    const float pic_h = (bw - 10.0f * s) * 0.75f + 5.0f * s;
    for (int i = 0; i < 4; i++) {
        if (i % 2) ImGui::SameLine(0, gap);
        char info[80];
        bool exists = gp_slot_info(i, info, sizeof(info));
        bool armed  = (g_gp_arm_kind == (save_mode ? 1 : 2)) && g_gp_arm_slot == i;
        char label[48];
        snprintf(label, sizeof(label), "Slot %d%s", i, (i == g_gp_slot && !g_touch) ? "   F5 / F8" : "");
        const char* sub = armed ? (save_mode ? "Press again to overwrite" : "Press again to load")
                                : (exists ? info : "empty");
        g_btn_pic_h   = pic_h;
        g_btn_pic_tex = (exists && g_gp_thumb_has[i]) ? g_gp_thumb_tex[i] : nullptr;
        g_btn_pic_blank = !exists;
        if (gp_btn(label, sub, ImVec2(bw, pic_h + 56.0f * s), !save_mode && !exists,
                   i == g_gp_slot, armed ? ZS_WARN : ZS_DATA)) {
            if (save_mode && (!exists || armed)) {
                g_gp_slot = i; g_gp_arm_kind = 0;
                gp_request_state(true, i);
            } else if (!save_mode && armed) {
                g_gp_slot = i;
                gp_request_state(false, i);
                gp_close_menu();
            } else {
                g_gp_arm_kind = save_mode ? 1 : 2;
                g_gp_arm_slot = i;
                g_gp_arm_t    = now;
            }
        }
        if (i % 2) ImGui::Dummy(ImVec2(0, 2.0f * s));
    }
}

/* How far the quick menu's sheet has slid in, 0 to 1. The picture shrinks into the
 * space the sheet leaves (draw_gameplay_shell), so the game stays visible beside it
 * and a change to the video settings shows. Opens eased, closes at once. */
static float g_gp_sheet_t = 0.0f;

static float gp_sheet_width(void) {
    const float s = g_ui_scale;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    if (g_touch) {
        /* A phone held sideways: a Material side sheet wide enough for the
         * navigation column and a pane, the picture keeping the rest. It runs
         * to the window's edge; its content stays inside the safe area. */
        float w = vp->WorkSize.x * 0.64f;
        if (w < 520.0f * s) w = 520.0f * s;
        if (w > 760.0f * s) w = 760.0f * s;
        if (w > vp->WorkSize.x * 0.94f) w = vp->WorkSize.x * 0.94f;
        return w;
    }
    float w = vp->WorkSize.x * 0.36f;
    if (w < 560.0f * s) w = 560.0f * s;
    if (w > 700.0f * s) w = 700.0f * s;
    if (w > vp->WorkSize.x * 0.94f) w = vp->WorkSize.x * 0.94f;
    return w;
}

/* The Video & HUD page: renderer, internal resolution, picture, theme, overlay.
 * The quick menu shows it as a pane and the start screen as its Settings page,
 * so every setting can be read and changed from either, by mouse, keyboard or
 * pad. With no machine yet (inter NULL, the start screen) the live figures are
 * left out and a renderer change is carried out by main.c's start-screen loop. */
static void gp_video_settings(Interconnect* inter, bool start_screen) {
    (void)start_screen;
    const float s = g_ui_scale;
    char buf[192];
    const ImVec2 bsz = ImVec2((ImGui::GetContentRegionAvail().x - 10.0f * s) * 0.5f, 38.0f * s);
    /* This reports what the machine says and offers the controls that
     * exist. What cannot change under a running process is marked, not
     * hidden — a GL device row that says "next launch" is worth more
     * than a control that looks live and does nothing. */
    const HostInfo* host = host_info_get();
    card_header_icon("Video & HUD", ZS_DATA, draw_icon_screen);

    if (inter && ImGui::BeginTable("gp_video_now", 2, ImGuiTableFlags_SizingStretchProp)) {
        gp_row("GPU", host->gl_renderer[0] ? host->gl_renderer : "unknown",
               host->gpu_request[0] && !host->gpu_request_honoured ? ZS_CRIT : ZS_TEXT);
        snprintf(buf, sizeof(buf), "%ux%u  %s",
                 inter ? inter->gpu.crtc.display_width  : 0,
                 inter ? inter->gpu.crtc.display_height : 0,
                 inter && inter->gpu.display_depth == D24Bits ? "24bpp" : "15bpp");
        gp_row("Output", buf, ZS_TEXT);
        ImGui::EndTable();
    }
    ImGui::Dummy(ImVec2(0, 6.0f * s));

    micro_label("Theme");
    {
        /* One row of five: the choice is visible without scrolling. */
        const int cols = ImGui::GetContentRegionAvail().x < 430.0f * s ? 2 : 3;   /* "Ambient Light" needs ~140 px */
        float gap = 8.0f * s;
        float tw = (ImGui::GetContentRegionAvail().x - gap * (float)(cols - 1)) / (float)cols;
        for (int i = 0; i < ZS_THEME_COUNT; i++) {
            if (i % cols) ImGui::SameLine(0, gap);
            if (gp_btn(g_themes[i].name, g_theme == i ? "active" : "", ImVec2(tw, 50.0f * s), false,
                       g_theme == i, g_themes[i].data)) {
                theme_set(i, true);
                gp_toast(g_themes[i].name, g_themes[i].blurb, g_themes[i].data);
            }
        }
    }
    ImGui::Dummy(ImVec2(0, 6.0f * s));

    micro_label("Renderer");
    const char* vk_why = gfx_backend_unavailable_reason(GFX_BACKEND_VULKAN);
    struct { const char* label; GfxBackendType type; } backends[2] = {
        { "OpenGL 3.3", GFX_BACKEND_GL33 },
        { "Vulkan 1.3", GFX_BACKEND_VULKAN },
    };
    for (int i = 0; i < 2; i++) {
        bool live    = (s_gfx_backend == (int)backends[i].type);
        bool blocked = (backends[i].type == GFX_BACKEND_VULKAN) && vk_why;
        if (i) ImGui::SameLine(0, 10.0f * s);
        if (gp_btn(backends[i].label, live ? "running" : (blocked ? "unavailable" : "switch"),
                   ImVec2(bsz.x, 50.0f * s), live || blocked || g_req_gfx, live, ZS_OK))
            gp_request_gfx(backends[i].type, -1, (uint32_t)g_vid_scale);
    }
    if (vk_why) {
        ImGui::PushStyleColor(ImGuiCol_Text, ZS_WARN);
        ImGui::TextWrapped("Vulkan: %s", vk_why);
        ImGui::PopStyleColor();
    }

    int ndev = 0;
    const GfxDeviceInfo* devs = gfx_devices((GfxBackendType)s_gfx_backend, &ndev);
    for (int i = 0; i < ndev; i++) {
        bool live = (i == g_gfx_live_device);
        if (gp_btn(devs[i].name, live ? "running" : (devs[i].live_switchable ? "switch" : "next launch"),
                   ImVec2(0, 46.0f * s), live || !devs[i].live_switchable || g_req_gfx, live, ZS_OK))
            gp_request_gfx((GfxBackendType)s_gfx_backend, i, (uint32_t)g_vid_scale);
    }
    if (g_req_gfx) {
        ImGui::PushStyleColor(ImGuiCol_Text, ZS_WARN);
        ImGui::TextUnformatted("Switching at the end of this frame...");
        ImGui::PopStyleColor();
    }
    ImGui::Dummy(ImVec2(0, 6.0f * s));

    /* How the picture sits in the window. Host presentation only; the
     * emulated frame is the same whatever is picked (draw_scanout). */
    micro_label("Picture");
    {
        const float gap = 8.0f * s;
        const float tw = (ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f;
        for (int i = 0; i < VID_ASPECT_COUNT; i++) {
            if (i) ImGui::SameLine(0, gap);
            if (gp_btn(g_vid_aspect_names[i], g_vid_aspect_subs[i], ImVec2(tw, 50.0f * s),
                       false, g_vid_aspect == i, ZS_DATA)) {
                g_vid_aspect = i;
                video_settings_save();
            }
        }
    }
    /* Internal resolution: how many image pixels the renderer draws per
     * PS1 pixel. Vulkan only; a change rebuilds the Vulkan backend through
     * the renderer switch, which carries VRAM across, so the game goes on. */
    micro_label("Internal resolution");
    {
        /* Every integer from 1x to 9x. The sub-label is the picture a 320x240
         * game is drawn at, and the target display it fills: 240 lines times
         * the scale is 720 at 3x, 1080 at 4.5x (so 5x), 1440 at 6x, 2160 at 9x.
         * The one marked "this window" is the smallest scale whose picture is
         * at least as tall as the window, past which more only supersamples. */
        static const char* names[9] = { "1x", "2x", "3x", "4x", "5x", "6x", "7x", "8x", "9x" };
        static const char* subs[9]  = { "native 320x240", "640x480", "960x720 - 720p",
                                        "1280x960", "1600x1200 - 1080p", "1920x1440 - 1440p",
                                        "2240x1680", "2560x1920", "2880x2160 - 4K" };
        const ImGuiIO& io = ImGui::GetIO();
        const float win_px = io.DisplaySize.y * io.DisplayFramebufferScale.y;
        int fit = (int)((win_px + 239.0f) / 240.0f);
        if (fit < 1) fit = 1;
        if (fit > 9) fit = 9;
        const bool vk = (s_gfx_backend == GFX_BACKEND_VULKAN);
        /* A drop-down built from the menu's own buttons, not an ImGui combo:
         * the quick menu is driven by six inputs from the keyboard or the pad
         * through gp_btn, and a combo popup would answer only to the mouse.
         * The header shows the current scale; activating it opens the list
         * under it and moves the focus onto the current entry. */
        static bool open = false;
        if (!vk || g_req_gfx) open = false;
        char head[32], sub[80];
        const int cur = g_vid_scale >= 1 && g_vid_scale <= 9 ? g_vid_scale : 0;
        snprintf(head, sizeof(head), "%dx", g_vid_scale);
        if (!vk)       snprintf(sub, sizeof(sub), "Vulkan only");
        else if (cur)  snprintf(sub, sizeof(sub), "%s%s  -  %s", subs[cur - 1],
                                cur == fit ? ", this window" : "", open ? "close" : "change");
        else           snprintf(sub, sizeof(sub), "set outside the menu  -  %s", open ? "close" : "change");
        const int head_idx = g_gp_pane_next;
        if (gp_btn(head, sub, ImVec2(0, 50.0f * s), !vk || g_req_gfx, false, ZS_OK)) {
            open = !open;
            if (open && g_gp_focus == 1) {
                g_gp_pane_idx = head_idx + (cur ? cur : 1);
                g_gp_scroll_focus = true;
            }
        }
        if (open) {
            for (int i = 0; i < 9; i++) {
                snprintf(sub, sizeof(sub), "%s%s", subs[i], i + 1 == fit ? ", this window" : "");
                if (gp_btn(names[i], sub, ImVec2(0, 40.0f * s), false, g_vid_scale == i + 1, ZS_OK)) {
                    open = false;
                    g_gp_pane_idx = head_idx;
                    if (g_vid_scale != i + 1) {
                        g_vid_scale = i + 1;
                        video_settings_save();
                        gp_request_gfx(GFX_BACKEND_VULKAN, g_gfx_live_device, (uint32_t)g_vid_scale);
                    }
                }
            }
        }
        if (!vk)
            gp_pane_text("OpenGL draws at the PS1's own resolution. Switch the renderer to "
                         "Vulkan above to draw at 2x to 9x.");
    }
    /* Dither: the PS1 dithers shaded and blended primitives with a 4x4 pattern
     * before cutting colour to 15 bits. At 1x that is the console's look; at a
     * higher internal resolution the same pattern in PS1 pixels becomes a coarse
     * grid of scale x scale blocks on every gradient. */
    micro_label("Dither");
    {
        static const char* names[VID_DITHER_COUNT] = { "Auto", "Console", "Fine", "Off" };
        static const char* subs[VID_DITHER_COUNT]  = { "console at 1x, off above", "4x4 in PS1 pixels",
                                                       "4x4 in screen pixels", "true colour, no banding cut" };
        const float gap = 8.0f * s;
        const float tw = (ImGui::GetContentRegionAvail().x - gap * 3.0f) / 4.0f;
        for (int i = 0; i < VID_DITHER_COUNT; i++) {
            if (i) ImGui::SameLine(0, gap);
            if (gp_btn(names[i], subs[i], ImVec2(tw, 50.0f * s), false, g_vid_dither == i, ZS_DATA)) {
                g_vid_dither = i;
                video_settings_save();
            }
        }
    }
    ImGui::Dummy(ImVec2(0, 4.0f * s));
    if (gp_btn(g_vid_integer ? "Integer scale: on" : "Integer scale: off",
               g_vid_aspect == VID_ASPECT_FILL ? "has no effect with Fill"
                                               : "every scanline the same height, no uneven rows",
               ImVec2(0, 46.0f * s), false, g_vid_integer, ZS_DATA)) {
        g_vid_integer = !g_vid_integer;
        video_settings_save();
    }
    if (gp_btn(g_vid_linear ? "Filter: smooth (bilinear)" : "Filter: sharp (nearest)",
               g_vid_linear ? "softer edges when the picture is scaled"
                            : "every PS1 pixel a hard block",
               ImVec2(0, 46.0f * s), false, g_vid_linear, ZS_DATA)) {
        g_vid_linear = !g_vid_linear;
        video_settings_save();
    }
    ImGui::Dummy(ImVec2(0, 6.0f * s));

    micro_label("Screen");
    if (gp_btn("Fullscreen", g_touch ? "" : "F11 or Alt+Enter", ImVec2(0, 46.0f * s), false, false, ZS_DATA))
        g_req_fullscreen = true;
    snprintf(buf, sizeof(buf), "Overlay: %s", g_gp_hud_names[g_gp_hud_mode]);
    if (gp_btn(buf, g_touch ? "auto-hide, always on, off" : "F2 cycles auto-hide, always on, off", ImVec2(0, 46.0f * s), false, false, ZS_DATA))
        { g_gp_hud_mode = (g_gp_hud_mode + 1) % GP_HUD_COUNT; video_settings_save(); }
    if (gp_btn(g_gp_graph ? "Frame-time graph: on" : "Frame-time graph: off",
               "one bar per field against the budget", ImVec2(0, 46.0f * s), false, g_gp_graph, ZS_DATA))
        { g_gp_graph = !g_gp_graph; video_settings_save(); }
    if (gp_btn(g_gp_ambient ? "Ambient bars: on" : "Ambient bars: off",
               "light from the frame fills the side bars", ImVec2(0, 46.0f * s), false, g_gp_ambient, ZS_DATA))
        { g_gp_ambient = !g_gp_ambient; video_settings_save(); }
    if (gp_btn(g_gp_pace_line ? "Rhythm line: on" : "Rhythm line: off",
               "3 px along the top, one segment per field", ImVec2(0, 46.0f * s), false, g_gp_pace_line, ZS_DATA))
        { g_gp_pace_line = !g_gp_pace_line; video_settings_save(); }
}

static void gp_draw_menu(Cpu* cpu, Interconnect* inter) {
    (void)cpu;
    float s = g_ui_scale;
    ImFont* h1   = g_font_h1 ? g_font_h1 : ImGui::GetFont();
    ImFont* mono = g_font_mono ? g_font_mono : ImGui::GetFont();
    ImFont* ui   = g_font_ui ? g_font_ui : ImGui::GetFont();

    const float full = gp_sheet_width();
    const float ease = 1.0f - powf(1.0f - g_gp_sheet_t, 3.0f);
    ImVec2 sa0, sa1;
    safe_work_rect(&sa0, &sa1);   /* the whole viewport on the desktop */
    ImVec2 size = ImVec2(full, sa1.y - sa0.y);
    ImGui::SetNextWindowPos(ImVec2(sa1.x - full * ease, sa0.y));
    ImGui::SetNextWindowSize(size);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(ZS_PANEL.x, ZS_PANEL.y, ZS_PANEL.z, 0.985f));
    bool open = ImGui::Begin("##gp_menu", nullptr,
                      ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                      ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(3);
    if (!open) { ImGui::End(); return; }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 w0 = ImGui::GetWindowPos();
    ImVec2 w1 = ImVec2(w0.x + size.x, w0.y + size.y);
    /* Touch: a Material small top app bar (64 dp) and no footer, since there
     * are no keys to name. */
    float hh = (g_touch ? 64.0f : 84.0f) * s, fh = g_touch ? 0.0f : 46.0f * s;
    bool pal = inter && inter->gpu.vmode == Pal;
    char buf[192];

    if (!g_touch) dl->AddLine(ImVec2(w0.x, w0.y), ImVec2(w0.x, w1.y), gp_col(ZS_LINE, 1.0f));

    /* Header: the emblem, what is running, and the state of the machine. */
    draw_zs_emblem(dl, ImVec2(w0.x + 22.0f * s + 20.0f * s, w0.y + hh * 0.5f), 20.0f * s, 1.0f);
    {
        const char* title = (g_disc_name[0] && strcmp(g_disc_name, "n/a")) ? g_disc_name
                                                                            : "No disc - BIOS shell";
        float ts = h1->LegacySize * 1.12f;
        float tx = w0.x + 22.0f * s + 40.0f * s + 16.0f * s;
        const char* st = "Paused";
        float ss = mono->LegacySize * 0.92f;
        float sw = mono->CalcTextSizeA(ss, FLT_MAX, 0.0f, st).x;
        float pw = sw + 36.0f * s, ph = ss + 14.0f * s;
        ImVec2 c0 = ImVec2(w1.x - 22.0f * s - pw, w0.y + (hh - ph) * 0.5f), c1 = ImVec2(c0.x + pw, c0.y + ph);

        char shown[200];
        fit_text(h1, ts, title, c0.x - 14.0f * s - tx, shown, sizeof(shown));
        dl->PushClipRect(ImVec2(tx, w0.y), ImVec2(c0.x - 10.0f * s, w0.y + hh), true);
        const float ty = g_touch ? w0.y + (hh - ts - mono->LegacySize * 0.9f - 4.0f * s) * 0.5f : w0.y + 17.0f * s;
        dl->AddText(h1, ts, ImVec2(tx, ty), gp_col(ZS_TEXT, 1.0f), shown);
        snprintf(buf, sizeof(buf), "%s   %s", pal ? "PAL" : "NTSC", g_bios_name);
        dl->AddText(mono, mono->LegacySize * 0.9f, ImVec2(tx, ty + 4.0f * s + ts), gp_col(ZS_MUTED, 1.0f), buf);
        dl->PopClipRect();

        dl->AddRectFilled(c0, c1, gp_col(ZS_WARN, 0.14f), ph * 0.5f);
        dl->AddRect(c0, c1, gp_col(ZS_WARN, 0.55f), ph * 0.5f);
        dl->AddCircleFilled(ImVec2(c0.x + 14.0f * s, c0.y + ph * 0.5f), 3.6f * s, gp_col(ZS_WARN, 1.0f), 12);
        dl->AddText(mono, ss, ImVec2(c0.x + 24.0f * s, c0.y + (ph - ss) * 0.5f), gp_col(ZS_WARN, 1.0f), st);
    }
    if (!g_touch) dl->AddLine(ImVec2(w0.x, w0.y + hh), ImVec2(w1.x, w0.y + hh), gp_col(ZS_LINE, 1.0f));

    /* --- the list --- */
    bool list_ok = (g_gp_focus == 0 && g_nav.ok);
    float list_w = (g_touch ? 212.0f : 228.0f) * s;
    float body_h = size.y - hh - fh;
    ImGui::SetCursorScreenPos(ImVec2(w0.x, w0.y + hh + 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * s, 14.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 3.0f * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##gp_list", ImVec2(list_w, body_h - 1.0f), ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    {
        ImDrawList* ldl = ImGui::GetWindowDrawList();
        /* The row pitch is the style's own item spacing, read here: the 3 px pushed
         * around BeginChild above is gone by the time the rows are laid out, and a
         * pill moved by a guessed pitch drifts further from its row at every step. */
        /* Touch: 48 dp rows 4 dp apart, so the eight entries need the least room
         * a finger allows; a landscape phone still scrolls the last ones in. */
        if (g_touch) ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 4.0f * s));
        const float rh = (g_touch ? 48.0f : 42.0f) * s, rgap = ImGui::GetStyle().ItemSpacing.y;
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const float  rw = ImGui::GetContentRegionAvail().x;

        /* The selection is one pill that slides between rows, not a fill that
         * switches: the row index it is drawn at chases the selected one. */
        static float s_pill = 0.0f;
        s_pill += ((float)g_gp_menu_idx - s_pill) * 0.4f;
        if (fabsf(s_pill - (float)g_gp_menu_idx) < 0.004f) s_pill = (float)g_gp_menu_idx;
        {
            const bool  danger = g_gp_items[g_gp_menu_idx].danger;
            const ImVec4 acc = danger ? ZS_CRIT : ZS_DATA;
            const float k = (g_gp_focus == 0) ? 1.0f : 0.5f;
            ImVec2 q0 = ImVec2(origin.x, origin.y + s_pill * (rh + rgap));
            ImVec2 q1 = ImVec2(q0.x + rw, q0.y + rh);
            /* Touch: Material's navigation-drawer indicator, a full pill in the
             * secondary container tone. */
            const float pr = g_touch ? rh * 0.5f : 12.0f * s;
            ldl->AddRectFilled(q0, q1, g_touch && !danger ? gp_col(ZS_MODE_ON, 1.0f) : gp_col(acc, 0.17f * k), pr);
            if (g_gp_focus == 0 && gp_show_focus()) ldl->AddRect(q0, q1, gp_col(acc, 0.6f), pr, 0, 1.2f * s);
        }
        for (int i = 0; i < GP_ITEM_COUNT; i++) {
            ImVec2 p0 = ImGui::GetCursorScreenPos();
            ImVec2 p1 = ImVec2(p0.x + rw, p0.y + rh);
            ImGui::PushID(i);
            bool click = ImGui::InvisibleButton("##it", ImVec2(rw, rh));
            bool hov = ImGui::IsItemHovered() && !g_touch;
            if (ImGui::IsItemActivated()) g_touch_btn_id = ImGui::GetItemID();
            ImGui::PopID();
            /* The pointer selects only when it moves: a cursor left resting on
             * the list must not fight the arrow keys. */
            if ((hov && gp_mouse_moved() && g_gp_menu_idx != i) || click) {
                if (g_gp_menu_idx != i) g_gp_arm_kind = 0;
                g_gp_menu_idx = i;
                g_gp_focus = 0;
            }
            if (click) list_ok = true;

            bool sel = (i == g_gp_menu_idx);
            const bool danger = g_gp_items[i].danger;
            ImVec4 ic = sel ? (danger ? ZS_CRIT : ZS_DATA) : (danger ? zs_mix(ZS_MUTED, ZS_CRIT, 0.5f) : ZS_MUTED);
            if (g_gp_items[i].icon)
                g_gp_items[i].icon(ldl, ImVec2(p0.x + 24.0f * s, p0.y + rh * 0.5f), 8.0f * s, gp_col(ic, 1.0f), 1.6f * s);
            float fs = ui->LegacySize;
            ldl->AddText(ui, fs, ImVec2(p0.x + 46.0f * s, p0.y + (rh - fs) * 0.5f),
                         gp_col(sel ? (danger ? ZS_CRIT : ZS_TEXT) : ZS_MUTED, 1.0f), g_gp_items[i].label);
            if (g_gp_items[i].key[0] && !g_touch) {
                float ks = mono->LegacySize * 0.84f;
                float kw = mono->CalcTextSizeA(ks, FLT_MAX, 0.0f, g_gp_items[i].key).x + 12.0f * s;
                ImVec2 k0 = ImVec2(p1.x - kw - 10.0f * s, p0.y + (rh - ks - 8.0f * s) * 0.5f);
                ImVec2 k1 = ImVec2(k0.x + kw, k0.y + ks + 8.0f * s);
                ldl->AddRect(k0, k1, gp_col(ZS_LINE, 1.0f), 6.0f * s);
                ldl->AddText(mono, ks, ImVec2(k0.x + 6.0f * s, k0.y + 4.0f * s), gp_col(ZS_FAINT, 1.0f), g_gp_items[i].key);
            }
        }
        if (g_touch) ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    if (!g_touch)
        dl->AddLine(ImVec2(w0.x + list_w, w0.y + hh), ImVec2(w0.x + list_w, w1.y - fh), gp_col(ZS_LINE_SOFT, 1.0f));

    /* --- the pane --- */
    ImGui::SetCursorScreenPos(ImVec2(w0.x + list_w + 1.0f, w0.y + hh + 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * s, 16.0f * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##gp_pane", ImVec2(size.x - list_w - 2.0f, body_h - 1.0f),
                      ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoNav);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    g_gp_pane_next = 0;
    g_gp_pane_cols = 1;
    ImVec2 bsz = ImVec2((ImGui::GetContentRegionAvail().x - 10.0f * s) * 0.5f, 38.0f * s);   /* two to a row, whatever the pane's width */

    switch (g_gp_menu_idx) {
        case GP_RESUME: {  /* the session, from counters that already exist */
            card_header_icon("This session", ZS_DATA, draw_icon_clock);
            if (ImGui::BeginTable("gp_sess", 2, ImGuiTableFlags_SizingStretchProp)) {
                double hz = nominal_hz(inter), fps = field_rate_hz(inter);
                double speed = (hz > 0.1) ? (fps / hz) * 100.0 : 0.0;
                /* The menu stops the machine, so a rate and a drained audio queue
                 * are the expected state here, not a fault: say so in the
                 * quiet colour instead of the warning one. */
                bool halted = inter && inter->debugger.paused;
                if (halted) snprintf(buf, sizeof(buf), "paused  (%.2f fields/s nominal)", hz);
                else        snprintf(buf, sizeof(buf), "%.0f%%  (%.1f of %.2f fields/s)", speed, fps, hz);
                gp_row("Speed", buf, halted ? ZS_MUTED : (speed >= 98.0 ? ZS_OK : ZS_WARN));
                int secs = (int)ImGui::GetTime();
                snprintf(buf, sizeof(buf), "%d:%02d:%02d", secs / 3600, (secs / 60) % 60, secs % 60);
                gp_row("Session", buf, ZS_TEXT);
                snprintf(buf, sizeof(buf), "%.1f ms of %.1f ms", g_vit_frame_ema, g_vit_budget_ms);
                gp_row("Field time", buf, ZS_TEXT);
                snprintf(buf, sizeof(buf), "%u sectors read, %s",
                         inter ? inter->cdrom.sectors_read_total : 0u,
                         inter && inter->cdrom.double_speed ? "2x" : "1x");
                gp_row("Disc", buf, ZS_TEXT);
                if (halted) snprintf(buf, sizeof(buf), "paused  (%d samples queued)", g_vit_aq);
                else        snprintf(buf, sizeof(buf), "%d / %d samples queued", g_vit_aq, g_vit_aq_target);
                gp_row("Audio", buf, halted ? ZS_MUTED : ZS_TEXT);
                snprintf(buf, sizeof(buf), "Slot %d", g_gp_slot);
                gp_row("Quick state", buf, ZS_DATA);
                ImGui::EndTable();
            }
            ImGui::Dummy(ImVec2(0, 10.0f * s));
            gp_pane_text("The machine is paused while this menu is open and picks up where it "
                         "stopped when it closes.");
            break;
        }
        case GP_SAVE:
            card_header_icon("Save state", ZS_OK, draw_icon_disc);
            gp_draw_slots(true);
            break;
        case GP_LOAD:
            card_header_icon("Load state", ZS_DATA, draw_icon_disc);
            gp_draw_slots(false);
            break;
        case GP_PADS: {
            card_header_icon("Controllers", ZS_DATA, draw_icon_pad);
            g_gp_pane_cols = 3;
            SioPadMode mode = inter ? sio_get_pad_mode(&inter->sio) : SIO_PAD_DIGITAL;
            const char* names[3] = { "Digital", "Analog", "Stick" };
            const char* subs[3]  = { "LED off", "LED red", "LED green" };
            SioPadMode modes[3]  = { SIO_PAD_DIGITAL, SIO_PAD_ANALOG, SIO_PAD_STICK };
            float gap = 10.0f * s;
            float bw = (ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f;
            for (int i = 0; i < 3; i++) {
                if (i) ImGui::SameLine(0, gap);
                if (gp_btn(names[i], subs[i], ImVec2(bw, 56.0f * s), inter == nullptr,
                           mode == modes[i], ZS_DATA) && inter) {
                    sio_set_pad_mode(&inter->sio, modes[i]);
                    gp_toast(sio_pad_mode_name(modes[i]), "pad mode", ZS_OK);
                }
            }
            ImGui::Dummy(ImVec2(0, 6.0f * s));
            if (gp_btn("Mapping editor", "opens in the debug workspace",
                       ImVec2(bw * 2.0f + gap, 50.0f * s), false, false, ZS_DATA)) {
                g_show_controller_mapping = true;
                g_shell = SHELL_DEBUG;
                gp_close_menu();
            }
            ImGui::Dummy(ImVec2(0, 8.0f * s));
            gp_pane_text(g_touch
                ? "Digital is the boot mode, as on hardware; the modes above stand in for the Analog "
                  "button. A controller works too: in this menu its D-pad moves, Cross confirms, "
                  "Circle goes back, and Select + Start opens it from a game."
                : "Digital is the boot mode, as on hardware. F12 or the DS4 touchpad click "
                  "is the Analog button. In this menu the pad navigates: D-pad to move, "
                  "Cross to confirm, Circle to go back; Select + Start opens it from a game.");
            android_ui_touch_settings();   /* the touch pad's own settings; nothing off Android */
            break;
        }
        case GP_VIDEO:
            gp_video_settings(inter, false);
            break;
        case GP_MACHINE: {
            const HostInfo* host = host_info_get();
            host_info_sample();
            card_header_icon("Machine", ZS_OK, draw_icon_cpu);
            if (ImGui::BeginTable("gp_machine", 2, ImGuiTableFlags_SizingStretchProp)) {
                gp_row("BIOS", g_bios_name, ZS_TEXT);
                gp_row("Disc", g_disc_name, ZS_TEXT);
                snprintf(buf, sizeof(buf), "%ux%u  %s  %s",
                         inter ? inter->gpu.crtc.display_width : 0,
                         inter ? inter->gpu.crtc.display_height : 0,
                         inter && inter->gpu.display_depth == D24Bits ? "24bpp" : "15bpp",
                         inter && inter->gpu.display_disabled ? "(display off)" : "");
                gp_row("Output", buf, ZS_DATA);
                gp_row("Renderer", s_gfx_backend == GFX_BACKEND_VULKAN ? "Vulkan 1.3" : "OpenGL 3.3", ZS_DATA);
                gp_row("GPU context", host->gl_renderer,
                       host->gpu_request[0] && !host->gpu_request_honoured ? ZS_CRIT : ZS_DATA);
                gp_row("Driver", host->gl_version[0] ? host->gl_version : host->gl_driver, ZS_MUTED);
                if (host->audio_freq > 0)
                    snprintf(buf, sizeof(buf), "%s  %d Hz  %.1f ms",
                             host->audio_driver, host->audio_freq, host_info_audio_latency_ms());
                else
                    snprintf(buf, sizeof(buf), "%s (no device)", host->audio_driver);
                gp_row("Audio device", buf, ZS_TEXT);
                snprintf(buf, sizeof(buf), "%.0f%% of one core, %.0f MB",
                         host->process_cpu_pct, host->rss_mb);
                gp_row("Host cost", buf, ZS_TEXT);
                ImGui::EndTable();
            }
            break;
        }
        case GP_WORKSPACE:
            card_header_icon("Debug workspace", ZS_DATA, draw_icon_cpu);
            gp_pane_text("The same window, the other shell: nine view modes, the pipeline, "
                         "the frame inspector, disassembly, VRAM and the log dock. The backquote "
                         "key switches from either side.");
            if (gp_btn("Open the workspace", "the machine resumes", ImVec2(260.0f * s, 50.0f * s),
                       false, false, ZS_DATA)) {
                g_shell = SHELL_DEBUG;
                gp_close_menu();
            }
            break;
        case GP_QUIT:
            card_header_icon("Quit", ZS_CRIT, draw_icon_pin);
            g_gp_pane_cols = 2;
            gp_pane_text("The machine stops. Memory cards are written on the way out; "
                         "save states are not taken automatically.");
            if (gp_btn("Cancel", "back to the game", ImVec2(bsz.x, 50.0f * s), false, false, ZS_DATA))
                gp_close_menu();
            ImGui::SameLine(0, 10.0f * s);
            if (gp_btn("Quit now", "ends the session", ImVec2(bsz.x, 50.0f * s), false, false, ZS_CRIT))
                g_req_quit = true;
            break;
        default: break;
    }
    g_gp_pane_count = g_gp_pane_next;
    ImGui::EndChild();

    /* --- footer: the same six inputs, named for both devices --- */
    if (!g_touch) {
        dl->AddLine(ImVec2(w0.x, w1.y - fh), ImVec2(w1.x, w1.y - fh), gp_col(ZS_LINE, 1.0f));
        g_kc_panel = true;
        ImVec2 p = ImVec2(w0.x + 20.0f * s, w1.y - fh + (fh - (mono->LegacySize * 0.92f + 8.0f * s)) * 0.5f);
        p.x = gp_keycap(dl, p, "Arrows", "Move", 1.0f);
        p.x = gp_keycap(dl, p, "Enter", "Select", 1.0f);
        p.x = gp_keycap(dl, p, "Esc", "Back", 1.0f);
        p.x = gp_keycap(dl, p, "Start", "Resume", 1.0f);
        g_kc_panel = false;
    }
    ImGui::End();

    /* --- navigation, now that the pane has counted its controls --- */
    if (!g_gp_menu_open) return;   /* a control above closed the menu */
    if (g_gp_focus == 1 && g_gp_pane_count == 0) g_gp_focus = 0;
    if (g_gp_focus == 0) {
        if (g_nav.down) { g_gp_menu_idx = (g_gp_menu_idx + 1) % GP_ITEM_COUNT; g_gp_arm_kind = 0; }
        if (g_nav.up)   { g_gp_menu_idx = (g_gp_menu_idx + GP_ITEM_COUNT - 1) % GP_ITEM_COUNT; g_gp_arm_kind = 0; }
        if (g_nav.back) { gp_close_menu(); return; }
        if (!g_nav.up && !g_nav.down) {
            if (list_ok && g_gp_menu_idx == GP_RESUME) { gp_close_menu(); return; }
            if (list_ok && g_gp_menu_idx == GP_WORKSPACE) { g_shell = SHELL_DEBUG; gp_close_menu(); return; }
            if ((list_ok || g_nav.right) && g_gp_pane_count > 0) {
                g_gp_focus = 1;
                g_gp_pane_idx = 0;   /* Quit lands on Cancel, not on Quit now */
            }
        }
    } else {
        int cols = g_gp_pane_cols > 0 ? g_gp_pane_cols : 1;
        int i = g_gp_pane_idx;
        if (i >= g_gp_pane_count) i = g_gp_pane_count - 1;
        if (g_nav.back) { g_gp_focus = 0; g_gp_arm_kind = 0; }
        else if (g_nav.left)  { if (i % cols == 0) { g_gp_focus = 0; g_gp_arm_kind = 0; } else i--; }
        else if (g_nav.right) { if (i % cols != cols - 1 && i + 1 < g_gp_pane_count) i++; }
        else if (g_nav.up)    { if (i - cols >= 0) i -= cols; }
        else if (g_nav.down)  { i = (i + cols < g_gp_pane_count) ? i + cols : g_gp_pane_count - 1; }
        if (i != g_gp_pane_idx) g_gp_scroll_focus = true;
        g_gp_pane_idx = i;
    }
}

// --- the shell ----------------------------------------------------------------

/* The menu stops the machine and gives it back on the way out. Run every
 * frame in both shells, because leaving for the workspace closes the menu
 * without going through the gameplay shell again. */
static void gp_sync_pause(Interconnect* inter) {
    if (!inter) return;
    Debugger* dbg = &inter->debugger;
    bool want = g_gp_menu_open && g_shell == SHELL_GAMEPLAY;
    if (want && !dbg->paused) { dbg->paused = true; g_gp_menu_paused = true; }
    else if (!want && g_gp_menu_paused) { dbg->paused = false; g_gp_menu_paused = false; }
}

/* Keys and pad for the gameplay shell, read once per frame before anything is
 * drawn so the menu sees this frame's input. Escape arrives through
 * debug_ui_escape_pressed() and F5/F8 through debug_ui_quick_state(), because
 * the host loop sees the event first. */
static void gp_handle_keys(Interconnect* inter) {
    ImGuiIO& io = ImGui::GetIO();
    memset(&g_nav, 0, sizeof(g_nav));
    uint16_t pressed = (uint16_t)(g_pad_prev & (uint16_t)~g_pad_word);
    uint16_t down    = (uint16_t)~g_pad_word;
    g_pad_prev = g_pad_word;
    if (io.WantTextInput) return;

    if ((ImGui::IsKeyPressed(ImGuiKey_F1, false) && !io.KeyShift) ||
        ImGui::IsKeyPressed(ImGuiKey_GraveAccent, false)) {
        g_shell = SHELL_DEBUG;
        if (g_gp_menu_open) gp_close_menu();
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F11, false)) { g_req_fullscreen = true; gp_note_input(); }
    if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) {
        g_gp_hud_mode = (g_gp_hud_mode + 1) % GP_HUD_COUNT;
        gp_toast(g_gp_hud_names[g_gp_hud_mode], "overlay", ZS_DATA);
        gp_note_input();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F6, false) || ImGui::IsKeyPressed(ImGuiKey_F7, false)) {
        int step = ImGui::IsKeyPressed(ImGuiKey_F7, false) ? 1 : 3;
        g_gp_slot = (g_gp_slot + step) % 4;
        char info[80], name[24];
        snprintf(name, sizeof(name), "Slot %d", g_gp_slot);
        gp_toast(name, gp_slot_info(g_gp_slot, info, sizeof(info)) ? info : "empty", ZS_DATA);
        gp_note_input();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F12, false) && inter) {
        /* The host also cycles the pad on F12; this only reports what it did. */
        gp_toast(sio_pad_mode_name(sio_get_pad_mode(&inter->sio)), "pad mode", ZS_OK);
        gp_note_input();
    }

    if (!g_gp_menu_open) {
        if (inter && (ImGui::IsKeyPressed(ImGuiKey_F10, false) || ImGui::IsKeyPressed(ImGuiKey_Pause, false))) {
            inter->debugger.paused = !inter->debugger.paused;
            gp_note_input();
        }
        /* Select + Start: both held, one of them just pressed. */
        if ((down & 0x0009) == 0x0009 && (pressed & 0x0009)) gp_open_menu();
        return;
    }

    const uint16_t PAD_START = 1u << 3, PAD_UP = 1u << 4, PAD_RIGHT = 1u << 5, PAD_DOWN = 1u << 6,
                   PAD_LEFT = 1u << 7, PAD_CIRCLE = 1u << 13, PAD_CROSS = 1u << 14;
    g_nav.up    = ImGui::IsKeyPressed(ImGuiKey_UpArrow)    || (pressed & PAD_UP);
    g_nav.down  = ImGui::IsKeyPressed(ImGuiKey_DownArrow)  || (pressed & PAD_DOWN);
    g_nav.left  = ImGui::IsKeyPressed(ImGuiKey_LeftArrow)  || (pressed & PAD_LEFT);
    g_nav.right = ImGui::IsKeyPressed(ImGuiKey_RightArrow) || (pressed & PAD_RIGHT);
    g_nav.ok    = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
                  (pressed & PAD_CROSS);
    g_nav.back  = ImGui::IsKeyPressed(ImGuiKey_Backspace, false) || (pressed & PAD_CIRCLE);
    gp_nav_note();
    if (pressed & PAD_START) { gp_close_menu(); memset(&g_nav, 0, sizeof(g_nav)); }
    gp_note_input();
}

static void draw_gameplay_shell(Cpu* cpu, Interconnect* inter) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::SetNextWindowViewport(vp->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 1));
    ImGui::Begin("##GameplayShell", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
                 ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
                 ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);

    GfxTexHandle tex_id = inter ? renderer_get_display_texture(&inter->gpu.renderer) : 0;
    /* The quick menu is a sheet on the right: the picture shrinks into what is left,
     * so the game stays visible beside it. Opens eased, closes at once. */
    if (g_gp_menu_open) { g_gp_sheet_t += (1.0f - g_gp_sheet_t) * 0.30f; if (g_gp_sheet_t > 0.995f) g_gp_sheet_t = 1.0f; }
    else                  g_gp_sheet_t = 0.0f;
    const float sheet_e = 1.0f - powf(1.0f - g_gp_sheet_t, 3.0f);
    const float sheet_w = gp_sheet_width() * sheet_e;
    ImVec2 scan_avail = ImGui::GetContentRegionAvail();
    scan_avail.x -= sheet_w;
    draw_scanout(tex_id, inter, scan_avail);
    {
        ImVec2 a = ImGui::GetWindowPos();
        gp_draw_ambient(ImGui::GetWindowDrawList(), a,
                        ImVec2(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight()));
    }

    /* The veil goes on this window's own draw list. Not the foreground one,
     * which is painted over every window and would put the menu itself in
     * shadow; not the background one, which this window's opaque black covers.
     * Here it lands above the picture and below the menu window. */
    if (g_gp_menu_open) {
        ImVec2 a = ImGui::GetWindowPos();
        ImVec2 b = ImVec2(a.x + ImGui::GetWindowWidth() - sheet_w, a.y + ImGui::GetWindowHeight());
        ImGui::GetWindowDrawList()->AddRectFilled(a, b, IM_COL32(4, 6, 10, 96));
    }

    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);

    /* The overlay comes back for the pointer and for the shell's own keys, and
     * fades after a few idle seconds. Game keys do not wake it: someone playing
     * on the keyboard would otherwise never see it go. */
    /* Not on a touch screen: there every thumb on the touch pad moves the
     * pointer, and the overlay would never fade while playing. */
    ImVec2 mouse = ImGui::GetIO().MousePos;
    if (!g_touch && (fabsf(mouse.x - g_gp_last_mouse.x) > 1.0f || fabsf(mouse.y - g_gp_last_mouse.y) > 1.0f)) {
        g_gp_last_mouse = mouse;
        gp_note_input();
    }
    double idle = ImGui::GetTime() - g_gp_last_input_t;
    float wake = (idle < 3.2) ? 1.0f
               : (idle < 3.9) ? (float)(1.0 - (idle - 3.2) / 0.7)
               : 0.0f;
    float alpha = g_gp_menu_open ? 0.0f
                : g_gp_hud_mode == GP_HUD_ALWAYS ? 1.0f
                : g_gp_hud_mode == GP_HUD_OFF    ? 0.0f
                : wake;

    /* An idle pointer over the picture goes away with the overlay. */
    if (!g_gp_menu_open && wake <= 0.0f) ImGui::SetMouseCursor(ImGuiMouseCursor_None);

    gp_draw_hud(inter, alpha);
    if (inter && inter->debugger.paused && !g_gp_menu_open) gp_draw_paused();
    gp_draw_toasts();

    if (g_gp_menu_open) gp_draw_menu(cpu, inter);
}

// --- start screen ---------------------------------------------------------------
/* What the window shows when the binary is started without a BIOS on the command
 * line: a double-click, a shortcut, a file manager. It runs before the machine
 * exists — main.c has the window and the renderer up and nothing else — so it
 * cannot reset or swap anything; it only decides what the machine will be built
 * with, and main.c builds it.
 *
 * Same parts as the quick menu: gp_btn() controls, the same six inputs from the
 * keyboard or the pad, the same key caps along the bottom. Two columns: the BIOS
 * images on the left (with the quit), the discs on the right. A BIOS is chosen,
 * a disc is started. What is listed is what is on disk, read when the screen
 * opens and again on F5: a file is a BIOS when it is exactly BIOS_SIZE bytes, and
 * a disc when it ends in .bin, .bin.ecm or .cue — the three forms the drive
 * loads (cdrom_disc.c). Nothing is listed that the machine could not open. */

struct LnEntry {
    std::string path;    /* as it will be opened */
    std::string name;    /* the file name without its image extensions */
    std::string sub;     /* the second line: kind, size, folder */
    char        region;  /* a BIOS's banner letter, 0 for discs or when unreadable */
    long long   size;
};

static bool               g_ln_active     = false;
static bool               g_ln_scanned    = false;
static bool               g_ln_focus_set  = false;
static std::vector<LnEntry> g_ln_bios;
static std::vector<LnEntry> g_ln_games;
static int                g_ln_bios_sel   = -1;
static std::string        g_ln_last_bios, g_ln_last_game;
static bool               g_ln_have_last  = false;
static char               g_ln_error[256] = {0};
static int                g_ln_nleft = 0, g_ln_nright = 0;
static int                g_ln_right_j    = 0;      /* where the right column was left */
static bool               g_ln_scroll     = false;  /* bring the focused control into view */
static bool               g_ln_settings   = false;  /* the right column shows Settings instead of the discs */
static bool               g_ln_req        = false;
static std::string        g_ln_req_bios, g_ln_req_game;

/* The system file dialog answers on a thread of its own on some platforms, so its
 * answer is parked here and picked up by the next frame. */
static std::mutex         g_ln_dlg_mutex;
static bool               g_ln_dlg_open   = false;
static bool               g_ln_dlg_ready  = false;
static int                g_ln_dlg_kind   = 0;      /* 1 BIOS, 2 disc */
static std::string        g_ln_dlg_path;
static std::string        g_ln_dlg_error;

#define LN_SETTINGS_FILE "zs1_launcher.txt"

static bool ln_ends_ci(const char* s, const char* suffix) {
    size_t n = strlen(s), k = strlen(suffix);
    return n >= k && strcasecmp(s + n - k, suffix) == 0;
}

static const char* ln_region_name(char r) {
    switch (r) {
        case 'A': return "NTSC-U  America";
        case 'E': return "PAL  Europe";
        case 'I': case 'J': return "NTSC-J  Japan";
        default:  return "region unknown";
    }
}

static std::string ln_size_text(long long bytes) {
    char b[32];
    if (bytes >= 1024LL * 1024) snprintf(b, sizeof(b), "%lld MB", bytes / (1024LL * 1024));
    else                        snprintf(b, sizeof(b), "%lld KB", bytes / 1024LL);
    return b;
}

/* The name a person gave the file: "Crash (E).bin.ecm" is "Crash (E)". */
static std::string ln_display_name(const char* file) {
    std::string n = file;
    static const char* const exts[] = { ".bin.ecm", ".bin", ".cue", ".rom" };
    for (const char* e : exts)
        if (ln_ends_ci(n.c_str(), e)) { n.resize(n.size() - strlen(e)); break; }
    return n;
}

/* The file name at the end of a path, after either separator. */
static const char* ln_file_part(const std::string& path) {
    const char* sep = zs_last_sep(path.c_str());
    return sep ? sep + 1 : path.c_str();
}

static bool ln_read_bios_region(const char* path, char* region) {
    static uint8_t buf[BIOS_SIZE];   /* once per image per scan; not a hot path */
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    size_t got = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    if (got != sizeof(buf)) return false;
    *region = bios_region_of(buf);
    return true;
}

/* One image, wherever it came from (a folder scan or the file dialog). Returns
 * its index in the list it went into, or -1 when it is neither a BIOS nor a disc.
 * The same file found twice is listed once: the working directory is usually the
 * executable's own, and "games/x.bin" and "C:\...\games/x.bin" are then the same
 * file under two spellings. Name and size together are what is compared, which
 * no path canonicalisation is needed for on either system. */
static int ln_add_file(const std::string& path, const char* file, const char* folder, int* kind = nullptr) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return -1;
    const long long size = (long long)st.st_size;
    const bool is_disc = ln_ends_ci(file, ".bin") || ln_ends_ci(file, ".bin.ecm") || ln_ends_ci(file, ".cue");

    if (kind) *kind = 0;
    if (size == BIOS_SIZE) {
        if (kind) *kind = 1;
        for (size_t i = 0; i < g_ln_bios.size(); i++)
            if (strcasecmp(g_ln_bios[i].name.c_str(), ln_display_name(file).c_str()) == 0) return (int)i;
        LnEntry e;
        e.path = path;
        e.name = ln_display_name(file);
        e.region = 0;
        e.size = size;
        if (!ln_read_bios_region(path.c_str(), &e.region)) return -1;
        e.sub = std::string(ln_region_name(e.region)) + "   " + ln_size_text(size) + "   " + folder;
        g_ln_bios.push_back(e);
        return (int)g_ln_bios.size() - 1;
    }
    if (!is_disc) return -1;
    if (kind) *kind = 2;
    for (size_t i = 0; i < g_ln_games.size(); i++)
        if (g_ln_games[i].size == size && strcasecmp(ln_file_part(g_ln_games[i].path), file) == 0)
            return (int)i;
    LnEntry e;
    e.path = path;
    e.name = ln_display_name(file);
    e.region = 0;
    e.size = size;
    const char* format = ln_ends_ci(file, ".ecm") ? "ECM image" : ln_ends_ci(file, ".cue") ? "CUE sheet" : "BIN image";
    e.sub = std::string(format) + "   " + ln_size_text(size) + "   " + folder;
    g_ln_games.push_back(e);
    return (int)g_ln_games.size() - 1;
}

static void ln_scan_dir(const std::string& dir, const char* shown) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    while (struct dirent* ent = readdir(d)) {
        if (ent->d_name[0] == '.') continue;
        ln_add_file(dir + "/" + ent->d_name, ent->d_name, shown);
    }
    closedir(d);
}

static bool ln_name_less(const LnEntry& a, const LnEntry& b) {
    return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
}

static void ln_load_settings(void) {
    FILE* f = fopen(LN_SETTINGS_FILE, "r");
    if (!f) return;
    char line[1100];
    while (fgets(line, sizeof(line), f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        if (strncmp(line, "bios=", 5) == 0) { g_ln_last_bios = line + 5; g_ln_have_last = true; }
        if (strncmp(line, "game=", 5) == 0) { g_ln_last_game = line + 5; g_ln_have_last = true; }
    }
    fclose(f);
}

static void ln_save_settings(const std::string& bios, const std::string& game) {
    FILE* f = fopen(LN_SETTINGS_FILE, "w");
    if (!f) return;
    fprintf(f, "bios=%s\ngame=%s\n", bios.c_str(), game.c_str());
    fclose(f);
}

/* Read the folders again. Discs are looked for in games/ and in roms/ (people put
 * them in either), BIOS images in both too; each folder beside the working
 * directory and beside the executable, which differ when the binary is started
 * from somewhere else. A .cue whose .bin of the same name is also listed is
 * dropped: the .bin is the form every tested disc runs from. */
static void ln_rescan(void) {
    std::string keep_bios = (g_ln_bios_sel >= 0 && g_ln_bios_sel < (int)g_ln_bios.size())
                          ? g_ln_bios[g_ln_bios_sel].path : g_ln_last_bios;
    g_ln_bios.clear();
    g_ln_games.clear();
    const char* base = SDL_GetBasePath();
    const char* dirs[] = { "roms", "games" };
    for (const char* dname : dirs) {
        ln_scan_dir(dname, dname);
        if (base && base[0]) ln_scan_dir(std::string(base) + dname, dname);
    }
    for (size_t i = 0; i < g_ln_games.size(); ) {
        const std::string& p = g_ln_games[i].path;
        bool drop = false;
        if (ln_ends_ci(p.c_str(), ".cue")) {
            std::string stem = p.substr(0, p.size() - 4);
            for (const LnEntry& o : g_ln_games)
                if (ln_ends_ci(o.path.c_str(), ".bin") &&
                    strcasecmp(o.path.substr(0, o.path.size() - 4).c_str(), stem.c_str()) == 0) { drop = true; break; }
        }
        if (drop) g_ln_games.erase(g_ln_games.begin() + (long)i); else i++;
    }
    std::sort(g_ln_bios.begin(), g_ln_bios.end(), ln_name_less);
    std::sort(g_ln_games.begin(), g_ln_games.end(), ln_name_less);

    g_ln_bios_sel = g_ln_bios.empty() ? -1 : 0;
    for (size_t i = 0; i < g_ln_bios.size(); i++)
        if (g_ln_bios[i].path == keep_bios) g_ln_bios_sel = (int)i;
    g_ln_scanned = true;
    g_ln_focus_set = false;
}

static void ln_start(const std::string& game) {
    if (g_ln_bios_sel < 0 || g_ln_bios_sel >= (int)g_ln_bios.size()) {
        snprintf(g_ln_error, sizeof(g_ln_error), "Choose a BIOS first: the console cannot start without one.");
        gp_toast("No BIOS chosen", "pick one on the left", ZS_WARN);
        g_gp_pane_idx = 0;
        return;
    }
    g_ln_req      = true;
    g_ln_req_bios = g_ln_bios[g_ln_bios_sel].path;
    g_ln_req_game = game;
    g_ln_error[0] = '\0';
}

static void SDLCALL ln_dialog_done(void* userdata, const char* const* files, int filter) {
    (void)filter;
    std::lock_guard<std::mutex> lock(g_ln_dlg_mutex);
    g_ln_dlg_kind  = (int)(intptr_t)userdata;
    g_ln_dlg_path.clear();
    g_ln_dlg_error.clear();
    if (!files)        g_ln_dlg_error = SDL_GetError();
    else if (files[0]) g_ln_dlg_path  = files[0];      /* empty list: cancelled */
    g_ln_dlg_ready = true;
}

static void ln_open_dialog(int kind) {
    {
        std::lock_guard<std::mutex> lock(g_ln_dlg_mutex);
        if (g_ln_dlg_open) return;
        g_ln_dlg_open = true;
    }
    /* SDL keeps the pointers until the callback, so these outlive the call. */
    static const SDL_DialogFileFilter bios_filters[] = { { "BIOS image", "bin;rom" }, { "All files", "*" } };
    static const SDL_DialogFileFilter disc_filters[] = { { "Disc image", "bin;ecm;cue" }, { "All files", "*" } };
    SDL_ShowOpenFileDialog(ln_dialog_done, (void*)(intptr_t)kind, g_ui_window_live,
                           kind == 1 ? bios_filters : disc_filters, 2, nullptr, false);
}

static void ln_poll_dialog(void) {
    std::string path, err;
    int kind;
    {
        std::lock_guard<std::mutex> lock(g_ln_dlg_mutex);
        if (!g_ln_dlg_ready) return;
        g_ln_dlg_ready = false;
        g_ln_dlg_open  = false;
        path = g_ln_dlg_path; err = g_ln_dlg_error; kind = g_ln_dlg_kind;
    }
    if (!err.empty()) {
        /* Linux needs a desktop portal or zenity for this; say what to do instead. */
        gp_toast("No file dialog here", "put the file in roms/ or games/ and press F5", ZS_WARN);
        LOG_SYSTEM_WARN("[UI] File dialog unavailable: %s", err.c_str());
        return;
    }
    if (path.empty()) return;   /* cancelled */
    {
        /* Android hands back a content:// URI, which fopen() cannot read: the
         * file is copied into roms/ or games/ first (0 elsewhere: unchanged). */
        char imported[1024];
        const int r = android_host_import(path.c_str(), kind == 1 ? "roms" : "games",
                                          imported, sizeof(imported));
        if (r < 0) { gp_toast("Import failed", imported, ZS_CRIT); return; }
        if (r > 0) path = imported;
    }
    const char* sep = zs_last_sep(path.c_str());
    const char* file = sep ? sep + 1 : path.c_str();
    if (kind == 1) {
        int got = 0;
        int i = ln_add_file(path, file, "chosen", &got);
        if (i < 0 || got != 1) {
            snprintf(g_ln_error, sizeof(g_ln_error), "%s is not a BIOS image: a PlayStation BIOS is exactly 512 KB.", file);
            gp_toast("Not a BIOS image", file, ZS_CRIT);
            return;
        }
        g_ln_bios_sel = i;
        g_ln_error[0] = '\0';
        gp_toast("BIOS chosen", ln_region_name(g_ln_bios[i].region), ZS_OK);
    } else {
        int got = 0;
        int i = ln_add_file(path, file, "chosen", &got);
        if (i < 0 || got != 2) {
            snprintf(g_ln_error, sizeof(g_ln_error), "%s is not a disc image the drive can load (.bin, .bin.ecm, .cue).", file);
            gp_toast("Not a disc image", file, ZS_CRIT);
            return;
        }
        g_ln_right_j = 1 + i;
        ln_start(g_ln_games[i].path);
    }
}

/* Where focus starts: on the disc played last if it is still there, else on the
 * no-disc row; on the BIOS list when there is no BIOS at all. */
static void ln_place_focus(void) {
    const int nb = (int)g_ln_bios.size();
    const int left = nb + 3;   /* BIOS rows, Browse, Settings, Quit */
    if (nb == 0) { g_gp_pane_idx = 0; return; }   /* "Browse for a BIOS" */
    int j = 0;
    for (size_t i = 0; i < g_ln_games.size(); i++)
        if (g_ln_have_last && g_ln_games[i].path == g_ln_last_game) j = 1 + (int)i;
    g_ln_right_j  = j;
    g_gp_pane_idx = left + j;
    g_ln_scroll   = true;
}

static void ln_handle_input(void) {
    memset(&g_nav, 0, sizeof(g_nav));
    const uint16_t pressed = (uint16_t)(g_pad_prev & (uint16_t)~g_pad_word);
    g_pad_prev = g_pad_word;
    if (ImGui::GetIO().WantTextInput) return;
    const uint16_t PAD_UP = 1u << 4, PAD_RIGHT = 1u << 5, PAD_DOWN = 1u << 6, PAD_LEFT = 1u << 7,
                   PAD_CIRCLE = 1u << 13, PAD_CROSS = 1u << 14;
    g_nav.up    = ImGui::IsKeyPressed(ImGuiKey_UpArrow)    || (pressed & PAD_UP);
    g_nav.down  = ImGui::IsKeyPressed(ImGuiKey_DownArrow)  || (pressed & PAD_DOWN);
    g_nav.left  = ImGui::IsKeyPressed(ImGuiKey_LeftArrow)  || (pressed & PAD_LEFT);
    g_nav.right = ImGui::IsKeyPressed(ImGuiKey_RightArrow) || (pressed & PAD_RIGHT);
    g_nav.ok    = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
                  (pressed & PAD_CROSS);
    g_nav.back  = ImGui::IsKeyPressed(ImGuiKey_Backspace, false) || (pressed & PAD_CIRCLE);
    gp_nav_note();
    if (ImGui::IsKeyPressed(ImGuiKey_F11, false)) g_req_fullscreen = true;
    if (ImGui::IsKeyPressed(ImGuiKey_F5, false)) {
        ln_rescan();
        char n[64];
        snprintf(n, sizeof(n), "%d BIOS, %d discs", (int)g_ln_bios.size(), (int)g_ln_games.size());
        gp_toast("Folders read again", n, ZS_DATA);
    }
}

static void ln_draw(void) {
    const float s = g_ui_scale;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImFont* h1   = g_font_h1 ? g_font_h1 : ImGui::GetFont();
    ImFont* mono = g_font_mono ? g_font_mono : ImGui::GetFont();

    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::SetNextWindowViewport(vp->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ZS_GROUND);
    ImGui::Begin("##launcher", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    /* The ground fills the whole window; the content keeps out of the display
     * cutout and the gesture bar (the whole viewport on the desktop). A touch
     * screen has no keys to list, so it has no footer, and a narrower header. */
    ImVec2 w0, w1;
    safe_work_rect(&w0, &w1);
    const float hh = (g_touch ? 76.0f : 104.0f) * s, fh = g_touch ? 0.0f : 52.0f * s;
    const float margin = (g_touch ? 24.0f : 40.0f) * s;
    const int nb = (int)g_ln_bios.size();

    /* --- header: the emblem, the name, and what this window is running on --- */
    if (g_touch) {
        /* Material: a tonal top bar, no rule under it, painted under the status bar too. */
        dl->AddRectFilled(vp->WorkPos, ImVec2(vp->WorkPos.x + vp->WorkSize.x, w0.y + hh), gp_col(ZS_PANEL, 1.0f));
    } else {
        dl->AddRectFilled(w0, ImVec2(w1.x, w0.y + hh), gp_col(ZS_PANEL, 1.0f));
        dl->AddLine(ImVec2(w0.x, w0.y + hh), ImVec2(w1.x, w0.y + hh), gp_col(ZS_LINE, 1.0f));
    }
    const float er = (g_touch ? 22.0f : 28.0f) * s;
    draw_zs_emblem(dl, ImVec2(w0.x + margin + er, w0.y + hh * 0.5f), er, 1.0f);
    float head_r = w1.x - margin;   /* where the header's text has to stop */
    if (g_touch) {
        /* No F5 on a phone: the folders are read again from a pill in the bar. */
        ImFont* f = g_font_ui ? g_font_ui : ImGui::GetFont();
        const char* t = "Refresh";
        const float th = f->LegacySize, tw = f->CalcTextSizeA(th, FLT_MAX, 0.0f, t).x;
        const ImVec2 sz = ImVec2(tw + 48.0f * s, 48.0f * s);
        const ImVec2 b0 = ImVec2(w1.x - margin - sz.x, w0.y + (hh - sz.y) * 0.5f);
        ImGui::SetCursorScreenPos(b0);
        const bool hit = ImGui::InvisibleButton("##ln_refresh", sz);
        if (ImGui::IsItemActivated()) g_touch_btn_id = ImGui::GetItemID();
        const ImVec2 b1 = ImVec2(b0.x + sz.x, b0.y + sz.y);
        dl->AddRectFilled(b0, b1, gp_col(ZS_DATA, ImGui::IsItemActive() ? 0.32f : 0.18f), sz.y * 0.5f);
        dl->AddText(f, th, ImVec2(b0.x + 24.0f * s, b0.y + (sz.y - th) * 0.5f), gp_col(ZS_TEXT, 1.0f), t);
        if (hit) {
            ln_rescan();
            char n[64];
            snprintf(n, sizeof(n), "%d BIOS, %d discs", (int)g_ln_bios.size(), (int)g_ln_games.size());
            gp_toast("Folders read again", n, ZS_DATA);
        }
        head_r = b0.x - 12.0f * s;
    }
    {
        const float tx = w0.x + margin + er * 2.0f + 16.0f * s;
        const float ts = h1->LegacySize * (g_touch ? 1.15f : 1.45f);
        const float ty = g_touch ? w0.y + (hh - ts - mono->LegacySize * 0.95f - 4.0f * s) * 0.5f : w0.y + 22.0f * s;
        dl->AddText(h1, ts, ImVec2(tx, ty), gp_col(ZS_TEXT, 1.0f), "ZoniStation One");
        char sub[200], fit[200];
        if (g_touch)   /* the footer that named the chosen BIOS is not there */
            snprintf(sub, sizeof(sub), "%s   %s", zs_platform_name(),
                     (g_ln_bios_sel >= 0 && g_ln_bios_sel < nb) ? g_ln_bios[g_ln_bios_sel].name.c_str()
                                                                 : "no BIOS chosen");
        else
            snprintf(sub, sizeof(sub), "Choose a BIOS and a disc   %s   %s",
                     zs_platform_name(), s_gfx_backend == GFX_BACKEND_VULKAN ? "Vulkan 1.3" : "OpenGL 3.3");
        const float ms = mono->LegacySize * 0.95f;
        fit_text(mono, ms, sub, head_r - tx, fit, sizeof(fit));
        dl->AddText(mono, ms, ImVec2(tx, ty + ts + (g_touch ? 4.0f : 6.0f) * s), gp_col(ZS_MUTED, 1.0f), fit);
    }

    /* --- the two columns --- */
    const float top = w0.y + hh + 22.0f * s;
    float body_h = (w1.y - fh) - top - 18.0f * s;
    if (g_ln_error[0]) body_h -= 44.0f * s;
    const float avail_w = (w1.x - w0.x) - margin * 2.0f;
    float left_w = avail_w * 0.38f;
    if (left_w < 340.0f * s) left_w = 340.0f * s;
    if (left_w > 520.0f * s) left_w = 520.0f * s;
    const float gap = (g_touch ? 16.0f : 28.0f) * s;
    float right_w = avail_w - left_w - gap;
    /* A phone held upright has no room for two columns: the BIOS list goes on
     * top and the discs under it, each scrolling by itself. */
    const bool stacked = g_touch && avail_w < 600.0f * s;
    float left_h = body_h, right_h = body_h;
    if (stacked) {
        left_w = right_w = avail_w;
        left_h  = body_h * 0.40f;
        right_h = body_h - left_h - gap;
    }

    if (g_ln_error[0]) {
        ImVec2 e0 = ImVec2(w0.x + margin, top), e1 = ImVec2(w1.x - margin, top + 34.0f * s);
        dl->AddRectFilled(e0, e1, gp_col(ZS_CRIT, 0.13f), 10.0f * s);
        dl->AddRect(e0, e1, gp_col(ZS_CRIT, 0.6f), 10.0f * s);
        ImFont* f = g_font_ui ? g_font_ui : ImGui::GetFont();
        dl->AddText(f, f->LegacySize, ImVec2(e0.x + 14.0f * s, e0.y + (34.0f * s - f->LegacySize) * 0.5f),
                    gp_col(ZS_TEXT, 1.0f), g_ln_error);
    }
    const float col_top = top + (g_ln_error[0] ? 44.0f * s : 0.0f);

    g_gp_focus     = 1;
    g_gp_pane_next = 0;
    const int focus_before = g_gp_pane_idx;
    char label[200];
    ImFont* uif = g_font_ui ? g_font_ui : ImGui::GetFont();

    /* Left: the BIOS images, then the dialog, then the way out. */
    ImGui::SetCursorScreenPos(ImVec2(w0.x + margin, col_top));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##ln_left", ImVec2(left_w, left_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoNav);
    {
        card_header_icon("Console BIOS", ZS_DATA, draw_icon_cpu);
        const float bw = ImGui::GetContentRegionAvail().x;
        if (nb == 0)
            gp_pane_text(g_touch
                ? "No BIOS image in roms/. A PlayStation BIOS is the 512 KB ROM of a real console, "
                  "dumped from your own; browse for it, or copy it into roms/ and tap Refresh."
                : "No BIOS image in roms/. A PlayStation BIOS is the 512 KB ROM of a real "
                  "console, dumped from your own; put it in roms/ and press F5, or browse for it.");
        for (int i = 0; i < nb; i++) {
            fit_text(uif, uif->LegacySize, g_ln_bios[i].name.c_str(), bw - 32.0f * s, label, sizeof(label));
            if (gp_btn(label, g_ln_bios[i].sub.c_str(), ImVec2(bw, 60.0f * s), false, i == g_ln_bios_sel, ZS_DATA)) {
                g_ln_bios_sel = i;
                g_ln_error[0] = '\0';
                g_gp_pane_idx = nb + 3 + g_ln_right_j;   /* chosen: on to the discs */
                g_ln_scroll = true;
                /* The Enter that chose it must not also start the disc the
                 * focus has just landed on, later in this same frame. */
                memset(&g_nav, 0, sizeof(g_nav));
            }
            ImGui::Dummy(ImVec2(0, 2.0f * s));
        }
        ImGui::Dummy(ImVec2(0, 6.0f * s));
        if (gp_btn("Browse for a BIOS...", "any 512 KB image", ImVec2(bw, 52.0f * s), false, false, ZS_DATA))
            ln_open_dialog(1);
        ImGui::Dummy(ImVec2(0, 8.0f * s));
        gp_pane_text("The BIOS has to match the disc's region, as on the real console: a PAL disc "
                     "needs a PAL BIOS. The wrong pairing stops at the BIOS menu.");
        /* Every setting of the Video & HUD page, here too, before anything runs:
         * the right column swaps the discs for it. */
        if (gp_btn(g_ln_settings ? "Settings: open" : "Settings",
                   "renderer, resolution, picture, theme, overlay",
                   ImVec2(bw, 52.0f * s), false, g_ln_settings, ZS_DATA)) {
            g_ln_settings = !g_ln_settings;
            g_ln_right_j  = 0;
            g_gp_pane_idx = nb + 3;   /* the first control of the right column */
            g_ln_scroll = g_gp_scroll_focus = true;
            memset(&g_nav, 0, sizeof(g_nav));   /* one press, one action */
        }
        ImGui::Dummy(ImVec2(0, 4.0f * s));
        if (gp_btn("Quit", "", ImVec2(bw, 44.0f * s), false, false, ZS_CRIT))
            g_req_quit = true;
    }
    ImGui::EndChild();
    g_ln_nleft = g_gp_pane_next;

    /* Right: no disc, every disc found, the dialog. The list scrolls. */
    ImGui::SetCursorScreenPos(stacked ? ImVec2(w0.x + margin, col_top + left_h + gap)
                                      : ImVec2(w0.x + margin + left_w + gap, col_top));
    ImGui::BeginChild("##ln_right", ImVec2(right_w, right_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoNav);
    if (g_ln_settings) {
        card_header_icon("Settings", ZS_DATA, draw_icon_screen);
        if (gp_btn("Back to the discs", "the settings are kept as they are", ImVec2(0, 46.0f * s),
                   false, false, ZS_AUDIO)) {
            g_ln_settings = false;
            g_ln_right_j  = 0;
            g_ln_focus_set = false;   /* back on the disc played last */
            memset(&g_nav, 0, sizeof(g_nav));
        }
        ImGui::Dummy(ImVec2(0, 6.0f * s));
        gp_video_settings(nullptr, true);
    } else {
        card_header_icon("Discs", ZS_AUDIO, draw_icon_disc);
        const float bw = ImGui::GetContentRegionAvail().x - 8.0f * s;
        auto row = [&](const char* name, const char* sub, bool last) -> bool {
            const int idx = g_gp_pane_next;
            fit_text(uif, uif->LegacySize, name, bw - 32.0f * s, label, sizeof(label));
            bool hit = gp_btn(label, sub, ImVec2(bw, 58.0f * s), false, last, ZS_AUDIO);
            if (g_ln_scroll && idx == g_gp_pane_idx) { ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY); g_ln_scroll = false; }
            ImGui::Dummy(ImVec2(0, 2.0f * s));
            return hit;
        };
        const bool last_none = g_ln_have_last && g_ln_last_game.empty();
        if (row("Start without a disc", "the BIOS menu: memory cards and CD player", last_none)) {
            g_ln_right_j = 0;
            ln_start("");
        }
        for (size_t i = 0; i < g_ln_games.size(); i++) {
            const bool last = g_ln_have_last && g_ln_games[i].path == g_ln_last_game;
            std::string sub = g_ln_games[i].sub + (last ? "   last played" : "");
            if (row(g_ln_games[i].name.c_str(), sub.c_str(), last)) {
                g_ln_right_j = 1 + (int)i;
                ln_start(g_ln_games[i].path);
            }
        }
        if (g_ln_games.empty())
            gp_pane_text(g_touch
                ? "No disc image in games/ or roms/. Browse for one, or copy .bin, .bin.ecm or .cue files "
                  "there and tap Refresh. A LibCrypt disc also needs its .sbi beside it."
                : "No disc image in games/ or roms/. Put .bin, .bin.ecm or .cue files there and "
                  "press F5, or browse for one. A LibCrypt disc also needs its .sbi beside it.");
        ImGui::Dummy(ImVec2(0, 6.0f * s));
        const int idx = g_gp_pane_next;
        if (gp_btn("Browse for a disc image...", ".bin, .bin.ecm or .cue", ImVec2(bw, 52.0f * s), false, false, ZS_AUDIO))
            ln_open_dialog(2);
        if (g_ln_scroll && idx == g_gp_pane_idx) { ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY); g_ln_scroll = false; }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    g_ln_nright = g_gp_pane_next - g_ln_nleft;

    /* --- footer: the inputs, and what will start (none on a touch screen) --- */
    if (!g_touch) {
        dl->AddLine(ImVec2(w0.x, w1.y - fh), ImVec2(w1.x, w1.y - fh), gp_col(ZS_LINE, 1.0f));
        g_kc_panel = true;
        ImVec2 p = ImVec2(w0.x + margin, w1.y - fh + (fh - (mono->LegacySize * 0.92f + 8.0f * s)) * 0.5f);
        p.x = gp_keycap(dl, p, "Arrows", "Move", 1.0f);
        p.x = gp_keycap(dl, p, "Enter", g_ln_settings ? "Select" : "Start", 1.0f);
        p.x = gp_keycap(dl, p, "F5", "Read folders again", 1.0f);
        p.x = gp_keycap(dl, p, "F11", "Fullscreen", 1.0f);
        p.x = gp_keycap(dl, p, "Esc", "Quit", 1.0f);
        g_kc_panel = false;
        if (g_ln_bios_sel >= 0 && g_ln_bios_sel < nb) {
            char who[200], fitw[200];
            snprintf(who, sizeof(who), "BIOS  %s", g_ln_bios[g_ln_bios_sel].name.c_str());
            const float ms = mono->LegacySize * 0.9f;
            const float room = w1.x - margin - p.x;
            fit_text(mono, ms, who, room, fitw, sizeof(fitw));
            const float tw = mono->CalcTextSizeA(ms, FLT_MAX, 0.0f, fitw).x;
            dl->AddText(mono, ms, ImVec2(w1.x - margin - tw, w1.y - fh + (fh - ms) * 0.5f),
                        gp_col(ZS_MUTED, 1.0f), fitw);
        }
    }
    ImGui::End();

    /* --- navigation, now that both columns have counted their controls --- */
    if (!g_ln_focus_set) { ln_place_focus(); g_ln_focus_set = true; return; }
    if (g_gp_pane_idx != focus_before) return;   /* a click or a choice above moved it */
    const int L = g_ln_nleft, R = g_ln_nright;
    int f = g_gp_pane_idx;
    if (f >= L + R) f = L + R - 1;
    if (f < 0) f = 0;
    bool right = f >= L;
    int j = right ? f - L : f;
    const int n = right ? R : L;
    bool moved = false;
    if (g_nav.up && j > 0)          { j--; moved = true; }
    else if (g_nav.down && j < n - 1) { j++; moved = true; }
    else if ((g_nav.left || g_nav.back) && right) {
        right = false; j = (g_ln_bios_sel >= 0) ? g_ln_bios_sel : 0; if (j >= L) j = L - 1; moved = true;
    } else if (g_nav.right && !right && R > 0) {
        right = true; j = g_ln_right_j < R ? g_ln_right_j : R - 1; moved = true;
    }
    if (right) g_ln_right_j = j;
    g_gp_pane_idx = right ? L + j : j;
    if (moved) g_ln_scroll = g_gp_scroll_focus = true;
}

extern "C" void debug_ui_launcher_render(void) {
    if (!g_ln_active) {
        g_ln_active = true;
        ln_load_settings();
    }
    if (!g_ln_scanned) ln_rescan();
    ln_poll_dialog();

    ui_profile_refresh();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    ln_handle_input();
    ln_draw();
    gp_draw_toasts();
    touch_drag_scroll();
    ImGui::Render();
}

extern "C" bool debug_ui_launcher_take_start(char* bios, size_t bios_size, char* game, size_t game_size) {
    if (!g_ln_req) return false;
    g_ln_req = false;
    snprintf(bios, bios_size, "%s", g_ln_req_bios.c_str());
    snprintf(game, game_size, "%s", g_ln_req_game.c_str());
    return true;
}

extern "C" void debug_ui_launcher_failed(const char* message) {
    snprintf(g_ln_error, sizeof(g_ln_error), "%s", message ? message : "The machine could not start.");
    gp_toast("Could not start", "see the message above the lists", ZS_CRIT);
}

extern "C" void debug_ui_launcher_done(void) {
    ln_save_settings(g_ln_req_bios, g_ln_req_game);
    g_ln_active = false;
    g_pad_hold  = true;   /* the press that started the disc is not the game's first */
    gp_note_input();
}

/* --- UI tour: a developer tool, not a feature ---------------------------------
 *
 * ZS1_UI_TOUR=<dir> walks the interface by itself - the gameplay HUD, every
 * page of the quick menu, every view mode of the workspace, the controller
 * window - and saves a PPM of what the window showed for each. It exists
 * because a host-side screen grab is not available on every session (a Wayland
 * compositor refuses to hand out the root window), and a layout bug is found
 * by looking at the picture, not by reading the code. The GPU thread does the
 * read-back, after ImGui has drawn and before the swap, so the picture is the
 * composed window and not a re-render. OpenGL only. */
static std::atomic<bool> g_shot_pending(false);
static char              g_shot_path[320];
static std::atomic<int>  g_shot_done(0);

extern "C" int debug_ui_shot_take(char* out, size_t n) {
    if (!g_shot_pending.load(std::memory_order_acquire)) return 0;
    snprintf(out, n, "%s", g_shot_path);
    g_shot_pending.store(false, std::memory_order_release);
    g_shot_done.fetch_add(1);
    return 1;
}

static void ui_tour_tick(void) {
    static const char* dir = getenv("ZS1_UI_TOUR");
    if (!dir || !dir[0]) return;
    static int  frame = 0, step = 0, settle = 0, shots_seen = 0;
    static bool waiting = false;
    static int  warm = -1;
    if (warm < 0) { const char* w = getenv("ZS1_UI_TOUR_WARM"); warm = w ? atoi(w) : 900; }
    frame++;
    if (frame < warm) return;

    /* Step table: 1 HUD + 8 menu pages + 9 view modes + controller window. */
    const int total = 1 + GP_ITEM_COUNT + MODE_COUNT + 1;
    if (waiting) {
        if (g_shot_done.load() > shots_seen) { shots_seen = g_shot_done.load(); waiting = false; step++; settle = 0; }
        return;
    }
    if (step >= total) { g_req_quit = true; return; }

    char name[64];
    if (step == 0) {
        g_shell = SHELL_GAMEPLAY; g_gp_menu_open = false; g_gp_hud_mode = GP_HUD_ALWAYS;
        gp_note_input();
        snprintf(name, sizeof(name), "gp_hud");
    } else if (step <= GP_ITEM_COUNT) {
        int i = step - 1;
        g_shell = SHELL_GAMEPLAY;
        if (!g_gp_menu_open) gp_open_menu();
        g_gp_menu_idx = i;
        snprintf(name, sizeof(name), "gp_menu_%d_%s", i, g_gp_items[i].label);
    } else if (step <= GP_ITEM_COUNT + MODE_COUNT) {
        int m = step - 1 - GP_ITEM_COUNT;
        if (g_gp_menu_open) gp_close_menu();
        g_shell = SHELL_DEBUG;
        if (g_mode != m) { g_mode = m; g_layout_dirty = true; }
        g_show_controller_mapping = false;
        snprintf(name, sizeof(name), "dbg_%d_%s", m, g_modes[m].name);
    } else {
        g_shell = SHELL_DEBUG; g_mode = MODE_PIPELINE;
        g_show_controller_mapping = true;
        snprintf(name, sizeof(name), "dbg_controllers");
    }
    for (char* c = name; *c; c++) if (*c == ' ' || *c == '&') *c = '_';

    /* Let the new state draw for a while - the dock layout needs a few frames
     * to rebuild, and the HUD and menu fade in. */
    if (++settle < 25) return;
    snprintf(g_shot_path, sizeof(g_shot_path), "%s/%s.ppm", dir, name);
    g_shot_pending.store(true, std::memory_order_release);
    waiting = true;
}

// ---------------------------------------------------------------------------
// The phone's debug interface (Android; g_touch only)
//
// Not the docked workspace shrunk down: a Home of cards, and one panel at a
// time on its own screen under an app bar with a back arrow, the way an Android
// settings app is built. No docking, no tab bar, no rail. The panels are the
// workspace's own windows, each placed full-size in td_page_rect.
// ---------------------------------------------------------------------------
struct TdPage { const char* title; const char* blurb; int mode; int nsub; const char* subs[3]; };
enum { TD_HOME = -1, TD_LOGS = MODE_COUNT, TD_CONTROLS = MODE_COUNT + 1, TD_PAGE_COUNT = MODE_COUNT + 2 };
static const TdPage g_td_pages[TD_PAGE_COUNT] = {
    { "Pipeline", "CD, MDEC, DMA, GPU, screen",   MODE_PIPELINE, 2, { "Pipeline", "Inspector" } },
    { "Picture",  "The emulated screen",     MODE_DISPLAY,  0, {} },
    { "Frame",    "Events inside a frame",           MODE_FRAME,    0, {} },
    { "Code",     "Disassembly, registers",     MODE_CODE,     3, { "Code", "Registers", "Breaks" } },
    { "Memory",   "RAM and the CPU registers",               MODE_MEMORY,   2, { "Memory", "Registers" } },
    { "Audio",    "SPU voices and level meters",             MODE_AUDIO,    2, { "SPU", "Meters" } },
    { "VRAM",     "The 1024 x 512 video memory",             MODE_VRAM,     0, {} },
    { "This phone", "GPU, heat, battery",    MODE_HOST,     2, { "Device", "Inspector" } },
    { "Script",   "The Lua console",                         MODE_SCRIPT,   0, {} },
    { "Logs",     "",                                         MODE_PIPELINE, 0, {} },
    { "Controller", "Pad, mapping, touch pad", MODE_PIPELINE, 0, {} },
};
static int g_td_page = TD_HOME;
static int g_td_sub  = 0;
static int g_td_log  = 0;

/* A button drawn by hand: Material's pill, filled when `tonal` is set. */
static bool td_pill(ImDrawList* dl, ImVec2 a, ImVec2 b, const char* label, bool tonal, ImVec4 accent, int id) {
    ImGui::SetCursorScreenPos(a);
    ImGui::PushID(id);
    const bool clicked = ImGui::InvisibleButton("##tdp", ImVec2(b.x - a.x, b.y - a.y));
    if (ImGui::IsItemActivated()) g_touch_btn_id = ImGui::GetItemID();
    const bool down = ImGui::IsItemActive();
    ImGui::PopID();
    const float r = (b.y - a.y) * 0.5f;
    const ImVec4 fill = tonal ? zs_mix(ZS_PANEL, accent, 0.30f) : ZS_PANEL2;
    dl->AddRectFilled(a, b, ImGui::GetColorU32(down ? zs_mix(fill, ZS_TEXT, 0.12f) : fill), r);
    if (!tonal) dl->AddRect(a, b, ImGui::GetColorU32(ZS_LINE), r);
    ImFont* ui = g_font_ui ? g_font_ui : ImGui::GetFont();
    const ImVec2 ts = ui->CalcTextSizeA(ui->LegacySize, FLT_MAX, 0.0f, label);
    dl->AddText(ui, ui->LegacySize, ImVec2((a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f),
                ImGui::GetColorU32(tonal ? ZS_TEXT : ZS_MUTED), label);
    return clicked;
}

static float td_text_w(const char* t) {
    ImFont* ui = g_font_ui ? g_font_ui : ImGui::GetFont();
    return ui->CalcTextSizeA(ui->LegacySize, FLT_MAX, 0.0f, t).x;
}

static void draw_touch_debug(Cpu* cpu, Interconnect* inter) {
    const float s = g_ui_scale;
    g_td_pos = ImVec2(0, 0);
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImVec2 w0, w1;
    safe_work_rect(&w0, &w1);
    ImGui::GetBackgroundDrawList()->AddRectFilled(vp->WorkPos,
        ImVec2(vp->WorkPos.x + vp->WorkSize.x, vp->WorkPos.y + vp->WorkSize.y), ImGui::GetColorU32(ZS_GROUND));

    const bool home = (g_td_page == TD_HOME);
    const TdPage* pg = home ? nullptr : &g_td_pages[g_td_page];
    /* The panels' own state follows the page. */
    g_mode = home ? MODE_PIPELINE : pg->mode;
    g_show_display = true;
    g_show_disasm = (g_mode == MODE_CODE && g_td_sub == 0);
    g_show_registers = (g_mode == MODE_CODE || g_mode == MODE_MEMORY);
    g_show_breakpoints = (g_mode == MODE_CODE);
    g_show_spu = (g_mode == MODE_AUDIO);
    g_show_vram_viewer = (g_mode == MODE_VRAM);
    g_show_lua_console = (g_mode == MODE_SCRIPT);
    if (g_mode != MODE_FRAME || home) frame_events_set_enabled(false);

    ImGui::SetNextWindowPos(w0);
    ImGui::SetNextWindowSize(ImVec2(w1.x - w0.x, w1.y - w0.y));
    ImGui::SetNextWindowViewport(vp->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##TdHost", nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar(3);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* ui = g_font_ui ? g_font_ui : ImGui::GetFont();
    const float bar_h = 60.0f * s, mx = 14.0f * s, btn_h = 40.0f * s;
    const bool paused = inter && inter->debugger.paused;

    // ---- app bar ----------------------------------------------------------
    dl->AddRectFilled(w0, ImVec2(w1.x, w0.y + bar_h), ImGui::GetColorU32(ZS_PANEL));
    dl->AddLine(ImVec2(w0.x, w0.y + bar_h), ImVec2(w1.x, w0.y + bar_h), ImGui::GetColorU32(ZS_LINE), 1.0f);
    const float cy = w0.y + bar_h * 0.5f;
    float x = w0.x + mx;
    if (!home) {
        /* back arrow in a round target */
        ImGui::SetCursorScreenPos(ImVec2(x, cy - btn_h * 0.5f));
        if (ImGui::InvisibleButton("##tdback", ImVec2(btn_h, btn_h))) { g_td_page = TD_HOME; g_td_sub = 0; }
        if (ImGui::IsItemActivated()) g_touch_btn_id = ImGui::GetItemID();
        if (ImGui::IsItemActive()) dl->AddCircleFilled(ImVec2(x + btn_h * 0.5f, cy), btn_h * 0.5f, ImGui::GetColorU32(ZS_PANEL2));
        const ImU32 ac = ImGui::GetColorU32(ZS_TEXT);
        const ImVec2 c(x + btn_h * 0.5f, cy);
        dl->AddLine(ImVec2(c.x + 8.0f * s, c.y), ImVec2(c.x - 8.0f * s, c.y), ac, 2.2f * s);
        dl->AddLine(ImVec2(c.x - 8.0f * s, c.y), ImVec2(c.x - 1.0f * s, c.y - 7.0f * s), ac, 2.2f * s);
        dl->AddLine(ImVec2(c.x - 8.0f * s, c.y), ImVec2(c.x - 1.0f * s, c.y + 7.0f * s), ac, 2.2f * s);
        x += btn_h + 8.0f * s;
    }
    {
        ImFont* h1 = g_font_h1 ? g_font_h1 : ui;
        const char* title = home ? "Debug" : pg->title;
        dl->AddText(h1, h1->LegacySize, ImVec2(x, cy - h1->LegacySize * 0.5f), ImGui::GetColorU32(ZS_TEXT), title);
        x += h1->CalcTextSizeA(h1->LegacySize, FLT_MAX, 0.0f, title).x + 18.0f * s;
    }
    /* right side: Gameplay, Pause/Resume, Step */
    float rx = w1.x - mx;
    const float pad = 22.0f * s;
    {
        const char* t = "Game";
        const float bw = td_text_w(t) + pad * 2.0f;
        rx -= bw;
        if (td_pill(dl, ImVec2(rx, cy - btn_h * 0.5f), ImVec2(rx + bw, cy + btn_h * 0.5f), t, true, ZS_PS_BLUE, 1)) {
            g_shell = SHELL_GAMEPLAY;
            gp_note_input();
        }
        rx -= 8.0f * s;
    }
    if (inter) {
        const char* t = paused ? "Resume" : "Pause";
        const float bw = td_text_w(t) + pad * 2.0f;
        rx -= bw;
        if (td_pill(dl, ImVec2(rx, cy - btn_h * 0.5f), ImVec2(rx + bw, cy + btn_h * 0.5f), t, paused, ZS_WARN, 2)) {
            if (inter->debugger.paused) { inter->debugger.paused = false; g_disasm_follow_pc = true; }
            else inter->debugger.paused = true;
        }
        rx -= 8.0f * s;
        if (paused) {
            const char* st = "Step";
            const float sw = td_text_w(st) + pad * 2.0f;
            rx -= sw;
            if (td_pill(dl, ImVec2(rx, cy - btn_h * 0.5f), ImVec2(rx + sw, cy + btn_h * 0.5f), st, false, ZS_TEXT, 3))
                g_step_pending = true;
            rx -= 8.0f * s;
        }
    }
    /* sub-panel chips between the title and the buttons */
    if (!home && g_td_page < MODE_COUNT && pg->nsub > 1) {
        for (int i = 0; i < pg->nsub; i++) {
            const float bw = td_text_w(pg->subs[i]) + pad * 1.4f;
            if (x + bw > rx - 8.0f * s) break;
            if (td_pill(dl, ImVec2(x, cy - btn_h * 0.5f), ImVec2(x + bw, cy + btn_h * 0.5f), pg->subs[i],
                        g_td_sub == i, g_modes[pg->mode].symbol_col, 10 + i)) g_td_sub = i;
            x += bw + 6.0f * s;
        }
    }
    if (!home && g_td_page == TD_LOGS && !g_log_components.empty()) {
        ImGui::SetCursorScreenPos(ImVec2(x, cy - btn_h * 0.5f));
        ImGui::SetNextItemWidth(std::max(120.0f * s, rx - x - 12.0f * s));
        if (g_td_log >= (int)g_log_components.size()) g_td_log = 0;
        if (ImGui::BeginCombo("##tdlog", g_log_components[g_td_log].name)) {
            for (int i = 0; i < (int)g_log_components.size(); i++)
                if (ImGui::Selectable(g_log_components[i].name, i == g_td_log)) g_td_log = i;
            ImGui::EndCombo();
        }
    }

    // ---- body -------------------------------------------------------------
    const ImVec2 b0(w0.x + mx, w0.y + bar_h + 10.0f * s), b1(w1.x - mx, w1.y - 10.0f * s);
    if (home) {
        ImGui::SetCursorScreenPos(b0);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::BeginChild("##TdHome", ImVec2(b1.x - b0.x, b1.y - b0.y), false, ImGuiWindowFlags_NoScrollbar);
        ImGui::PopStyleColor();
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        const float gap = 10.0f * s, cw_min = 200.0f * s;
        const float avail = b1.x - b0.x;
        int cols = (int)((avail + gap) / (cw_min + gap)); if (cols < 1) cols = 1;
        const float cw = (avail - gap * (cols - 1)) / cols, ch = 68.0f * s;
        uint32_t errs, warns;
        { std::lock_guard<std::mutex> lock(g_log_mutex); errs = g_log_errors; warns = g_log_warns; }
        const ImVec2 o = ImGui::GetCursorScreenPos();
        int idx = 0;
        for (int i = 0; i < TD_PAGE_COUNT; i++, idx++) {
            const ImVec2 a(o.x + (idx % cols) * (cw + gap), o.y + (idx / cols) * (ch + gap));
            const ImVec2 b(a.x + cw, a.y + ch);
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(i);
            const bool tap = ImGui::InvisibleButton("##card", ImVec2(cw, ch));
            if (ImGui::IsItemActivated()) g_touch_btn_id = ImGui::GetItemID();
            const bool down = ImGui::IsItemActive();
            ImGui::PopID();
            if (tap) {
                if (i == TD_CONTROLS) g_show_controller_mapping = true;
                else { g_td_page = i; g_td_sub = 0; }
            }
            ImVec4 col = i < MODE_COUNT ? g_modes[i].symbol_col : (i == TD_LOGS ? (errs ? ZS_CRIT : warns ? ZS_WARN : ZS_PS_BLUE) : ZS_PS_GREEN);
            cdl->AddRectFilled(a, b, ImGui::GetColorU32(down ? zs_mix(ZS_PANEL, col, 0.14f) : ZS_PANEL), 18.0f * s);
            cdl->AddRect(a, b, ImGui::GetColorU32(ZS_LINE), 18.0f * s);
            const ImVec2 ic(a.x + 14.0f * s + 19.0f * s, a.y + ch * 0.5f);
            cdl->AddCircleFilled(ic, 19.0f * s, ImGui::GetColorU32(zs_mix(ZS_PANEL, col, 0.22f)));
            if (i < MODE_COUNT) draw_mode_icon(cdl, i, ic, 8.0f * s, ImGui::GetColorU32(col), 1.8f);
            else if (i == TD_LOGS) { for (int k = 0; k < 3; k++) cdl->AddLine(ImVec2(ic.x - 8.0f * s, ic.y + (k - 1) * 6.0f * s), ImVec2(ic.x + (k == 2 ? 3.0f : 8.0f) * s, ic.y + (k - 1) * 6.0f * s), ImGui::GetColorU32(col), 1.8f * s); }
            else { cdl->AddCircle(ic, 7.0f * s, ImGui::GetColorU32(col), 0, 1.8f * s); cdl->AddCircleFilled(ImVec2(ic.x + 2.0f * s, ic.y - 2.0f * s), 2.0f * s, ImGui::GetColorU32(col)); }
            const float tx = a.x + 14.0f * s + 38.0f * s + 12.0f * s;
            cdl->AddText(ui, ui->LegacySize * 1.12f, ImVec2(tx, a.y + ch * 0.5f - ui->LegacySize * 1.15f),
                         ImGui::GetColorU32(ZS_TEXT), g_td_pages[i].title);
            char sub[96];
            if (i == TD_LOGS) snprintf(sub, sizeof(sub), "%u error%s, %u warning%s", errs, errs == 1 ? "" : "s", warns, warns == 1 ? "" : "s");
            else snprintf(sub, sizeof(sub), "%s", g_td_pages[i].blurb);
            ImFont* sm = g_font_ui ? g_font_ui : ImGui::GetFont();
            cdl->PushClipRect(ImVec2(tx, a.y), ImVec2(b.x - 8.0f * s, b.y), true);
            cdl->AddText(sm, sm->LegacySize * 0.72f, ImVec2(tx, a.y + ch * 0.5f + 3.0f * s),
                         ImGui::GetColorU32((i == TD_LOGS && errs) ? ZS_CRIT : ZS_MUTED), sub);
            cdl->PopClipRect();
        }
        const int rows = (TD_PAGE_COUNT + cols - 1) / cols;
        ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + rows * (ch + gap)));
        ImGui::Dummy(ImVec2(1, 1));
        ImGui::EndChild();
    } else {
        g_td_pos = b0;
        g_td_size = ImVec2(b1.x - b0.x, b1.y - b0.y);
        g_td_forced = true;
        GfxTexHandle tex_id = 0;
        switch (pg->mode == MODE_PIPELINE && g_td_page >= MODE_COUNT ? -1 : g_mode) {
            case MODE_PIPELINE:
                if (g_td_sub == 0) {
                    ImGui::PushStyleColor(ImGuiCol_WindowBg, ZS_GROUND);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
                    if (ws_begin("Pipeline", nullptr)) draw_pipeline_view(inter);
                    ImGui::End();
                    ImGui::PopStyleVar();
                    ImGui::PopStyleColor();
                } else draw_inspector_window(inter);
                break;
            case MODE_DISPLAY:
                if (inter) tex_id = renderer_get_display_texture(&inter->gpu.renderer);
                draw_ps1_display(tex_id, inter);
                break;
            case MODE_FRAME:
                if (ws_begin("Frame", nullptr)) draw_frame_view(inter); else frame_events_set_enabled(false);
                ImGui::End();
                break;
            case MODE_CODE:
                if (g_td_sub == 0) draw_disasm_window(cpu, inter);
                else if (g_td_sub == 1) draw_registers_window(cpu);
                else if (inter) draw_breakpoints_window(inter);
                break;
            case MODE_MEMORY:
                if (g_td_sub == 0) { if (ws_begin("Memory", nullptr)) draw_memory_view(inter); ImGui::End(); }
                else draw_registers_window(cpu);
                break;
            case MODE_AUDIO:
                if (g_td_sub == 0) { if (inter) draw_spu_debug_window(&inter->spu); }
                else { if (ws_begin("Audio Meters", nullptr)) draw_audio_meters(inter); ImGui::End(); }
                break;
            case MODE_VRAM:
                if (inter) draw_vram_viewer_window(&inter->gpu.renderer, inter);
                break;
            case MODE_HOST:
                if (g_td_sub == 0) draw_host_hw_window(inter); else draw_inspector_window(inter);
                break;
            case MODE_SCRIPT:
                draw_lua_console_window();
                break;
            default:
                if (g_td_page == TD_LOGS && !g_log_components.empty()) {
                    if (g_td_log >= (int)g_log_components.size()) g_td_log = 0;
                    LogComponent& comp = g_log_components[g_td_log];
                    comp.is_open = true;
                    draw_component_log_window(comp);
                }
                break;
        }
        g_td_forced = false;
    }
    ImGui::End();
    draw_controller_mapping_window();
}

extern "C" void debug_ui_render(void* cpu_ptr, void* interconnect_ptr) {
    Cpu* cpu = (Cpu*)cpu_ptr;
    Interconnect* inter = (Interconnect*)interconnect_ptr;

    ui_profile_refresh();
    /* ImGui_ImplOpenGL3_NewFrame() moved to GPU thread — owns GL context */
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    g_vram_viewer_drawn = false;
    ui_tour_tick();

    /* Two shells, one window. The gameplay shell draws the screen and its
     * overlay and nothing else — no dockspace, no rail, no log dock, so none of
     * the panels cost anything while it is up. */
    if (g_shell == SHELL_GAMEPLAY) {
        gp_handle_keys(inter);
        gp_sync_pause(inter);
        if (g_shell == SHELL_GAMEPLAY) draw_gameplay_shell(cpu, inter);
        /* The Android touch pad: drawn and live only over the game itself, and
         * its two interface keys act like Esc and the backquote. An empty stub
         * on other platforms. */
        const int touch = android_ui_frame(g_shell == SHELL_GAMEPLAY && !g_gp_menu_open);
        if (touch & TP_ACTION_MENU)  (void)debug_ui_escape_pressed();
        if (touch & TP_ACTION_ANALOG) sio_cycle_pad_mode(nullptr);   /* the pad's Analog button */
        if (touch & TP_ACTION_DEBUG) { g_shell = SHELL_DEBUG; g_mode = MODE_HOST; g_layout_dirty = true; }
        vram_view_publish_hidden(inter);
        touch_drag_scroll();
        ImGui::Render();
        return;
    }

    (void)android_ui_frame(false);   /* the workspace: no touch pad, every finger released */
    gp_sync_pause(inter);
    g_pad_prev = g_pad_word;   /* no stale edge when the gameplay shell returns */

    if (g_touch) {
        draw_touch_debug(cpu, inter);
    } else {
    // Mode drives which windows are live this frame (the rail replaced the
    // scattered floating panels). The screen is up in every mode.
    g_show_display     = true;
    g_show_disasm      = (g_mode == MODE_CODE);
    g_show_registers   = (g_mode == MODE_CODE || g_mode == MODE_MEMORY);
    g_show_breakpoints = (g_mode == MODE_CODE);
    g_show_spu         = (g_mode == MODE_AUDIO);
    g_show_vram_viewer = (g_mode == MODE_VRAM);
    g_show_lua_console = (g_mode == MODE_SCRIPT);

    // --- Host window: machine bar on top, the mode dockspace below it ---
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImVec2 ws0, ws1;
    safe_work_rect(&ws0, &ws1);   /* the whole work area on the desktop; a phone keeps out of the cutout */
    if (g_touch) ImGui::GetBackgroundDrawList()->AddRectFilled(viewport->WorkPos,
                     ImVec2(viewport->WorkPos.x + viewport->WorkSize.x, viewport->WorkPos.y + viewport->WorkSize.y),
                     ImGui::GetColorU32(ZS_GROUND));
    ImGui::SetNextWindowPos(ws0);
    ImGui::SetNextWindowSize(ImVec2(ws1.x - ws0.x, ws1.y - ws0.y));
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGuiWindowFlags dock_flags =
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::Begin("##DockHost", nullptr, dock_flags);
    ImGui::PopStyleVar(3);

    // One flat ground. The four-corner boot-screen gradient that used to be here
    // was dark by construction, which a pale theme cannot have under it.
    ImDrawList* bg_dl = ImGui::GetWindowDrawList();
    ImVec2 vp_p0 = ws0;
    ImVec2 vp_p1 = ws1;
    bg_dl->AddRectFilled(vp_p0, vp_p1, ImGui::GetColorU32(ZS_GROUND));

    draw_machine_bar(cpu, inter);

    ImGuiID dockspace_id = ImGui::GetID("MainDockSpace");
    draw_mode_bar();

    const float log_strip_h = (g_touch ? 34.0f : 40.0f) * g_ui_scale;
    /* The strip and the item spacing above and below the dockspace come out of its
     * height, or the host window overflows by a few pixels and grows a scrollbar. */
    const float dock_margin = 14.0f * g_ui_scale;
    const float dock_h = ImGui::GetContentRegionAvail().y - log_strip_h - ImGui::GetStyle().ItemSpacing.y * 2.0f;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + dock_margin);
    ImGui::DockSpace(dockspace_id,
                     ImVec2(ImGui::GetContentRegionAvail().x - dock_margin, dock_h),
                     ImGuiDockNodeFlags_AutoHideTabBar);   /* a lone panel is a card, not a tab */

    rebuild_layout(dockspace_id);


    // The emulated screen — pinned to the top of the stage in every mode
    GfxTexHandle tex_id = 0;
    if (inter) tex_id = renderer_get_display_texture(&inter->gpu.renderer);
    draw_ps1_display(tex_id, inter);

    // Mode-specific stage body + inspector
    switch (g_mode) {
        case MODE_PIPELINE:
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ZS_GROUND);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            if (ws_begin("Pipeline", nullptr)) draw_pipeline_view(inter);
            ImGui::End();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor();
            draw_inspector_window(inter);
            break;
        case MODE_DISPLAY:
            break;  // screen fills the stage
        case MODE_FRAME:
            if (ws_begin("Frame", nullptr)) draw_frame_view(inter);
            else                                 frame_events_set_enabled(false);
            ImGui::End();
            break;
        case MODE_CODE:
            draw_disasm_window(cpu, inter);
            draw_registers_window(cpu);
            if (inter) draw_breakpoints_window(inter);
            break;
        case MODE_MEMORY:
            if (ws_begin("Memory", nullptr)) draw_memory_view(inter);
            ImGui::End();
            draw_registers_window(cpu);
            break;
        case MODE_AUDIO:
            if (inter) draw_spu_debug_window(&inter->spu);
            if (ws_begin("Audio Meters", nullptr)) draw_audio_meters(inter);
            ImGui::End();
            break;
        case MODE_VRAM:
            if (inter) draw_vram_viewer_window(&inter->gpu.renderer, inter);
            break;
        case MODE_HOST:
            draw_host_hw_window(inter);
            draw_inspector_window(inter);
            break;
        case MODE_SCRIPT:
            draw_lua_console_window();
            draw_inspector_window(inter);
            break;
    }

    // Logs tabbed along the bottom, every mode
    for (auto& comp : g_log_components)
        draw_component_log_window(comp);

    // Controller remapping & input tester window
    draw_controller_mapping_window();

    draw_log_strip(log_strip_h);

    ImGui::End(); // DockHost
    }

    // Keyboard — F1..F8 pick the mode; F10 (or Pause) toggles pause; F11 steps.
    // Pause is NOT on Space: Space is the emulated pad's START button, and the
    // controller reads the raw SDL keyboard state, so binding both made every
    // press of START also halt the machine.
    if (!ImGui::GetIO().WantTextInput) {
        ImGuiKey mode_keys[MODE_COUNT] = {
            ImGuiKey_F1, ImGuiKey_F2, ImGuiKey_F3, ImGuiKey_F4,
            ImGuiKey_F5, ImGuiKey_F6, ImGuiKey_F7, ImGuiKey_F8, ImGuiKey_F9
        };
        /* Back to the gameplay shell: the backquote toggles from either side,
         * and Shift+F1 does the same for a keyboard that puts backquote
         * somewhere awkward. Plain F1 stays the Pipeline mode key it has always
         * been, so the rail's F1..F9 are untouched. */
        if (ImGui::IsKeyPressed(ImGuiKey_GraveAccent) ||
            (ImGui::IsKeyPressed(ImGuiKey_F1) && ImGui::GetIO().KeyShift)) {
            g_shell = SHELL_GAMEPLAY;
            gp_note_input();
        } else {
            /* Shift+F5 / Shift+F8 are the savestate keys here (the host loop
             * takes them), so a shifted function key is not a mode change. */
            for (int i = 0; i < MODE_COUNT && !ImGui::GetIO().KeyShift; i++)
                if (ImGui::IsKeyPressed(mode_keys[i]) && g_mode != i) {
                    g_mode = i; g_layout_dirty = true;
                }
        }
        if (inter) {
            Debugger* dbg = &inter->debugger;
            if (ImGui::IsKeyPressed(ImGuiKey_F10) || ImGui::IsKeyPressed(ImGuiKey_Pause)) {
                if (dbg->paused) { dbg->paused = false; g_disasm_follow_pc = true; }
                else dbg->paused = true;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_F11) && dbg->paused)
                g_step_pending = true;
        }
    }

    /* Escape asks before it ends the session. It used to quit outright, which
     * is also what cancelling a text field or closing a popup did. */
    if (g_ws_quit_confirm) {
        ImGuiViewport* qvp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(ImVec2(qvp->WorkPos.x + qvp->WorkSize.x * 0.5f,
                                       qvp->WorkPos.y + qvp->WorkSize.y * 0.5f),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowFocus();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * g_ui_scale, 18.0f * g_ui_scale));
        ImGui::Begin("##ws_quit", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove);
        if (g_font_h1) ImGui::PushFont(g_font_h1);
        ImGui::TextUnformatted("Quit ZoniStation One?");
        if (g_font_h1) ImGui::PopFont();
        ImGui::PushStyleColor(ImGuiCol_Text, ZS_MUTED);
        ImGui::TextUnformatted("Memory cards are written on the way out; no save state is taken.");
        ImGui::PopStyleColor();
        ImGui::Dummy(ImVec2(0, 8.0f * g_ui_scale));
        ImVec2 qb = ImVec2(150.0f * g_ui_scale, 34.0f * g_ui_scale);
        ImGui::PushStyleColor(ImGuiCol_Text, ZS_CRIT);
        if (ImGui::Button("Quit  (Enter)", qb) || ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
            ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
            g_req_quit = true;
            g_ws_quit_confirm = false;
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button("Cancel  (Esc)", qb)) g_ws_quit_confirm = false;
        ImGui::SameLine();
        if (ImGui::Button("Back to the game", qb)) { g_ws_quit_confirm = false; g_shell = SHELL_GAMEPLAY; }
        ImGui::End();
        ImGui::PopStyleVar();
    }

    /* Savestate and renderer results are reported here too, not only in the
     * gameplay shell. */
    gp_draw_toasts();

    vram_view_publish_hidden(inter);
    touch_drag_scroll();
    ImGui::Render();
    /* ImGui_ImplOpenGL3_RenderDrawData moved to GPU thread via imgui_render_draw_data() */
}

extern "C" void* debug_ui_get_draw_data(void) {
    return ImGui::GetDrawData();
}

#ifndef ZS1_NO_GL
/* Called from GPU thread to render ImGui onto the screen */
extern "C" void imgui_render_draw_data(void* draw_data) {
    if (draw_data)
        ImGui_ImplOpenGL3_RenderDrawData(static_cast<ImDrawData*>(draw_data));
}

/* Called from GPU thread at start of each frame (needs GL context) */
extern "C" void imgui_opengl_new_frame(void) {
    ImGui_ImplOpenGL3_NewFrame();
}
#endif

extern "C" void debug_ui_shutdown(void) {
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        for (auto& comp : g_log_components) {
            if (comp.file) {
                fflush(comp.file);
                fclose(comp.file);
                comp.file = nullptr;
            }
        }
    }
    debug_ui_backend_shutdown();
    gp_thumbs_release();
    ImGui::DestroyContext();
}

/* ---- host-loop handshake --------------------------------------------------
 * The shell asks; main.c owns the machine and does. Each of these clears the
 * request as it hands it over. */

extern "C" bool debug_ui_escape_pressed(void) {
    /* The start screen: the first Escape goes to Quit, the second quits. Nothing is
     * running yet, so there is nothing to lose, but a stray key should not close
     * the window either. */
    if (g_ln_active) {
        const int quit_idx = g_ln_nleft - 1;
        if (g_gp_pane_idx == quit_idx) g_req_quit = true;
        else { g_gp_pane_idx = quit_idx; gp_toast("Press Esc again to quit", "", ZS_MUTED); }
        return true;
    }
    if (g_shell == SHELL_GAMEPLAY) {
        /* One step back each press: pane -> list -> closed. */
        if (!g_gp_menu_open)       gp_open_menu();
        else if (g_gp_focus == 1) { g_gp_focus = 0; g_gp_arm_kind = 0; }
        else                       gp_close_menu();
        g_gp_last_input_t = ImGui::GetTime();
        return true;
    }
    /* The workspace: Escape belongs to whatever ImGui has open first — a text
     * field being edited, a popup — and only then asks about quitting. */
    if (g_ws_quit_confirm) { g_ws_quit_confirm = false; return true; }
    if (ImGui::GetIO().WantTextInput ||
        ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
        return true;
    if (g_touch) {   /* the phone's Back key: out of a screen, then out of the workspace */
        if (g_td_page != TD_HOME) { g_td_page = TD_HOME; g_td_sub = 0; }
        else g_shell = SHELL_GAMEPLAY;
        return true;
    }
    g_ws_quit_confirm = true;
    return true;
}

/* True while the keyboard is the interface's and not the machine's: a text
 * field has it, or a menu or a confirmation is up. */
extern "C" bool debug_ui_keyboard_captured(void) {
    return ImGui::GetIO().WantTextInput || g_ws_quit_confirm || g_ln_active ||
           (g_shell == SHELL_GAMEPLAY && g_gp_menu_open);
}

/* The pad word on its way to the SIO. The interface keeps a copy for its own
 * navigation and hands the game "nothing pressed" while it holds the input,
 * and afterwards until every button is released. */
extern "C" uint16_t debug_ui_filter_pad(uint16_t buttons) {
    g_pad_word = buttons;
    if (debug_ui_keyboard_captured()) { g_pad_hold = true; return 0xFFFF; }
    if (g_pad_hold) {
        if (buttons == 0xFFFF) g_pad_hold = false;
        return 0xFFFF;
    }
    return buttons;
}

/* F5 / F8 from the host loop. In the gameplay shell they act on the current
 * slot; in the workspace plain F5 and F8 are the Memory and Host HW modes, so
 * the savestate keys there are Shift+F5 and Shift+F8. Returns false when the
 * key was not a savestate request. */
extern "C" bool debug_ui_quick_state(bool save, bool shift) {
    if (ImGui::GetIO().WantTextInput || g_ws_quit_confirm) return false;
    if (g_shell == SHELL_DEBUG && !shift) return false;
    gp_request_state(save, g_gp_slot);
    gp_note_input();
    return true;
}

extern "C" bool debug_ui_take_fullscreen_request(void) {
    bool f = g_req_fullscreen;
    g_req_fullscreen = false;
    return f;
}

extern "C" bool debug_ui_take_quit_request(void) {
    bool q = g_req_quit;
    g_req_quit = false;
    return q;
}

extern "C" bool debug_ui_take_state_request(bool* out_save, char* path, size_t path_size) {
    if (!g_req_state) return false;
    g_req_state = false;
    if (out_save) *out_save = g_req_state_save;
    if (path && path_size) snprintf(path, path_size, "%s", g_req_state_path);
    return true;
}

extern "C" bool debug_ui_take_gfx_request(GfxDeviceRequest* out) {
    if (!g_req_gfx) return false;
    g_req_gfx = false;
    if (out) *out = g_req_gfx_what;
    return true;
}

/* What the host actually ended up running, after the switch — including the
 * case where it failed and the old backend was put back. The panel marks the
 * live entry from this rather than from what was asked for, so a fallback shows
 * as a fallback instead of as a change that never happened. */
extern "C" void debug_ui_notify_gfx_result(int backend, int device_index, bool ok,
                                           const char* detail) {
    s_gfx_backend     = backend;
    g_gfx_live_device = device_index;
    if (ok && g_vid_renderer != backend) { g_vid_renderer = backend; video_settings_save(); }
    gp_toast(ok ? "Renderer switched" : "Switch failed — kept the old renderer",
             detail ? detail : (backend == GFX_BACKEND_VULKAN ? "Vulkan 1.3" : "OpenGL 3.3"),
             ok ? ZS_OK : ZS_CRIT);
}

extern "C" void debug_ui_notify_state_result(bool save, bool ok, const char* path) {
    const char* base = path ? zs_last_sep(path) : nullptr;
    gp_toast(ok ? (save ? "State saved" : "State loaded")
                : (save ? "Save failed" : "Load refused"),
             base ? base + 1 : (path ? path : ""),
             ok ? ZS_OK : ZS_CRIT);
}
