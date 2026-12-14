/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
/* The Android build's part of the interface: the touch pad over the gameplay
 * shell and the Android section of the Host HW card. See include/android_ui.h.
 *
 * C++ only because ImGui is; everything it shows is read from touch_pad.c,
 * android_host.c and host_info.c, which are C. The pad is drawn with shapes
 * rather than glyphs: the bundled faces have no PlayStation symbols, and a
 * missing glyph would draw as a box on the one control a player looks for. */
#include "imgui.h"

#include "android_ui.h"
#include "android_host.h"
#include "touch_pad.h"
#include "host_info.h"

#include <SDL3/SDL.h>
#include <stdarg.h>
#include <stdio.h>

namespace {

/* Translucent so the game shows through; a press lights the control. */
const ImU32 kIdle    = IM_COL32(255, 255, 255, 46);
const ImU32 kLine    = IM_COL32(255, 255, 255, 120);
const ImU32 kPressed = IM_COL32(255, 255, 255, 150);
const ImU32 kText    = IM_COL32(255, 255, 255, 200);

/* The four symbols, in the pad's own colours, drawn inside a face button. */
void draw_symbol(ImDrawList* dl, const TouchControl& c, float th) {
    const ImVec2 p(c.x, c.y);
    const float r = 0.26f * c.w;
    switch (c.bits) {
        case TP_TRIANGLE:
            dl->AddTriangle(ImVec2(p.x, p.y - r), ImVec2(p.x + 0.87f * r, p.y + 0.5f * r),
                            ImVec2(p.x - 0.87f * r, p.y + 0.5f * r), IM_COL32(64, 226, 160, 220), th);
            break;
        case TP_CIRCLE:
            dl->AddCircle(p, r, IM_COL32(255, 102, 102, 220), 0, th);
            break;
        case TP_CROSS:
            dl->AddLine(ImVec2(p.x - r, p.y - r), ImVec2(p.x + r, p.y + r), IM_COL32(124, 178, 232, 220), th);
            dl->AddLine(ImVec2(p.x - r, p.y + r), ImVec2(p.x + r, p.y - r), IM_COL32(124, 178, 232, 220), th);
            break;
        case TP_SQUARE:
            dl->AddRect(ImVec2(p.x - 0.8f * r, p.y - 0.8f * r), ImVec2(p.x + 0.8f * r, p.y + 0.8f * r),
                        IM_COL32(255, 105, 248, 220), 0.0f, 0, th);
            break;
        default:
            break;
    }
}

void draw_label(ImDrawList* dl, const TouchControl& c) {
    const ImVec2 sz = ImGui::CalcTextSize(c.label);
    dl->AddText(ImVec2(c.x - 0.5f * sz.x, c.y - 0.5f * sz.y), kText, c.label);
}

/* The D-pad as a cross; each arm lights for its own direction, so a diagonal
 * shows two. */
void draw_dpad(ImDrawList* dl, const TouchControl& c, uint16_t held, float th) {
    const float R = 0.5f * c.w, a = 0.17f * c.w;   /* arm half-width */
    struct Arm { uint16_t bit; float x0, y0, x1, y1; } arms[] = {
        { TP_UP,    c.x - a, c.y - R, c.x + a, c.y - a },
        { TP_DOWN,  c.x - a, c.y + a, c.x + a, c.y + R },
        { TP_LEFT,  c.x - R, c.y - a, c.x - a, c.y + a },
        { TP_RIGHT, c.x + a, c.y - a, c.x + R, c.y + a },
    };
    dl->AddRectFilled(ImVec2(c.x - a, c.y - a), ImVec2(c.x + a, c.y + a), kIdle);
    for (const Arm& m : arms) {
        dl->AddRectFilled(ImVec2(m.x0, m.y0), ImVec2(m.x1, m.y1), (held & m.bit) ? kPressed : kIdle, 0.15f * a);
        dl->AddRect(ImVec2(m.x0, m.y0), ImVec2(m.x1, m.y1), kLine, 0.15f * a, 0, th);
    }
}

void draw_pad(uint16_t held) {
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float th = 2.0f * ImGui::GetIO().FontGlobalScale;
    const TouchControl* c;
    const int n = touch_pad_layout(&c);
    const bool shown = touch_pad_visible();
    for (int i = 0; i < n; i++) {
        const TouchControl& k = c[i];
        if (!shown && k.action != TP_ACTION_HIDE) continue;
        const bool on = !k.action && (held & k.bits);
        switch (k.shape) {
            case TP_SHAPE_DPAD:
                draw_dpad(dl, k, held, th);
                break;
            case TP_SHAPE_CIRCLE:
                dl->AddCircleFilled(ImVec2(k.x, k.y), 0.5f * k.w, on ? kPressed : kIdle);
                dl->AddCircle(ImVec2(k.x, k.y), 0.5f * k.w, kLine, 0, th);
                if (k.bits & (TP_TRIANGLE | TP_CIRCLE | TP_CROSS | TP_SQUARE)) draw_symbol(dl, k, th * 1.5f);
                else draw_label(dl, k);
                break;
            case TP_SHAPE_RECT: {
                const ImVec2 p0(k.x - 0.5f * k.w, k.y - 0.5f * k.h), p1(k.x + 0.5f * k.w, k.y + 0.5f * k.h);
                dl->AddRectFilled(p0, p1, on ? kPressed : kIdle, 0.3f * k.h);
                dl->AddRect(p0, p1, kLine, 0.3f * k.h, 0, th);
                draw_label(dl, k);
                break;
            }
        }
    }
}

const char* thermal_name(int s) {
    static const char* const names[] = { "none", "light", "moderate", "severe", "critical", "emergency", "shutdown" };
    return (s >= 0 && s <= 6) ? names[s] : "unknown";
}

const char* power_name(int s) {
    switch (s) {
        case SDL_POWERSTATE_ON_BATTERY: return "on battery";
        case SDL_POWERSTATE_NO_BATTERY: return "no battery";
        case SDL_POWERSTATE_CHARGING:   return "charging";
        case SDL_POWERSTATE_CHARGED:    return "charged";
        default:                        return "unknown";
    }
}

void row(const char* key, const char* fmt, ...) IM_FMTARGS(2);
void row(const char* key, const char* fmt, ...) {
    ImGui::TextDisabled("%s", key);
    ImGui::SameLine(ImGui::GetFontSize() * 9.0f);
    va_list ap;
    va_start(ap, fmt);
    ImGui::TextWrappedV(fmt, ap);
    va_end(ap);
}

}  // namespace

extern "C" int android_ui_frame(bool active) {
    const ImVec2 view = ImGui::GetIO().DisplaySize;
    touch_pad_set_view(view.x, view.y, active);
    if (active) draw_pad(touch_pad_buttons());
    const int actions = touch_pad_take_actions();
    if (actions & TP_ACTION_HIDE) touch_pad_set_visible(!touch_pad_visible());
    return active ? actions : 0;
}

extern "C" void android_ui_host_section(void) {
    const AndroidHostInfo* a = android_host_info();
    const HostInfo* h = host_info_get();

    ImGui::SeparatorText("Android");
    row("Device",  "%s %s (%s)", a->manufacturer, a->model, a->device);
    row("System",  "Android %s, API %d, build %s", a->release, a->sdk, a->build_id);
    row("SoC",     "%s", a->soc[0] ? a->soc : "unknown");
    row("Vulkan",  "%s | %s", h->gl_renderer[0] ? h->gl_renderer : "not up",
                               h->gl_version[0] ? h->gl_version : "?");

    /* Throttling is the first thing to rule out on a phone before blaming a
     * slow field on the emulator: the same scene runs at a different clock once
     * the SoC is hot. Headroom 1.0 is where the platform starts throttling. */
    const ImVec4 col = a->thermal_status >= 3 ? ImVec4(1.0f, 0.35f, 0.35f, 1.0f)
                     : a->thermal_status >= 1 ? ImVec4(1.0f, 0.8f, 0.3f, 1.0f)
                     : ImGui::GetStyleColorVec4(ImGuiCol_Text);
    ImGui::TextDisabled("Thermal");
    ImGui::SameLine(ImGui::GetFontSize() * 9.0f);
    if (a->thermal_headroom >= 0.0f)
        ImGui::TextColored(col, "%s, headroom %.2f", thermal_name(a->thermal_status), (double)a->thermal_headroom);
    else
        ImGui::TextColored(col, "%s", thermal_name(a->thermal_status));
    if (a->battery_pct >= 0) row("Battery", "%d%%, %s", a->battery_pct, power_name(a->battery_state));
    else                     row("Battery", "%s", power_name(a->battery_state));

    row("Folder",  "%s%s", a->storage_dir, a->storage_external ? "" : " (internal)");
    row("Env file", "%s", a->env_keys[0] ? a->env_keys : "zs1_env.txt absent or empty");

    ImGui::SeparatorText("Touch pad");
    bool shown = touch_pad_visible();
    if (ImGui::Checkbox("Show the touch pad", &shown)) touch_pad_set_visible(shown);
    const uint16_t held = touch_pad_buttons();
    row("Fingers", "%d down, buttons %04X", touch_pad_finger_count(), (unsigned)held);
    ImGui::TextDisabled("Logs: logcat tag \"ZoniStation\", and logs/ in the folder above.");
}
