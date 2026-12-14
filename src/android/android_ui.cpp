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
extern "C" {   /* a C header without its own guard, as in debug_ui.cpp */
#include "host_info.h"
#include "sio.h"
}

#include <SDL3/SDL.h>
#include <float.h>
#include <stdarg.h>
#include <stdio.h>

namespace {

/* Material 3 as a Pixel draws it (the dark baseline the system uses): a tonal
 * surface for each control, the primary tone for a press, on-surface text. All
 * scaled by the player's opacity so the game shows through. Recomputed each
 * frame from touch_pad_config(): cheap, and a change in the settings shows at
 * once. */
ImU32 kIdle, kLine, kPressed, kText;

ImU32 tone(int r, int g, int b, float a) {
    const int ai = (int)(a * 255.0f + 0.5f);
    return IM_COL32(r, g, b, ai < 0 ? 0 : (ai > 255 ? 255 : ai));
}

void set_palette(void) {
    const float o = touch_pad_config()->opacity;
    kIdle    = tone(0x28, 0x2A, 0x2C, 0.80f * o);   /* surface container high */
    kLine    = tone(0x8E, 0x91, 0x8F, 0.70f * o);   /* outline */
    kPressed = tone(0xA8, 0xC7, 0xFA, 0.95f * o + 0.05f);   /* primary */
    kText    = tone(0xE3, 0xE3, 0xE3, 0.60f + 0.40f * o);   /* on surface */
}

/* The four symbols, in the pad's own colours, drawn inside a face button. */
void draw_symbol(ImDrawList* dl, const TouchControl& c, float th) {
    const ImVec2 p(c.x, c.y);
    const float r = 0.26f * c.w;
    const float sa = 0.55f + 0.45f * touch_pad_config()->opacity;
    switch (c.bits) {
        case TP_TRIANGLE:
            dl->AddTriangle(ImVec2(p.x, p.y - r), ImVec2(p.x + 0.87f * r, p.y + 0.5f * r),
                            ImVec2(p.x - 0.87f * r, p.y + 0.5f * r), tone(64, 226, 160, sa), th);
            break;
        case TP_CIRCLE:
            dl->AddCircle(p, r, tone(255, 102, 102, sa), 0, th);
            break;
        case TP_CROSS:
            dl->AddLine(ImVec2(p.x - r, p.y - r), ImVec2(p.x + r, p.y + r), tone(124, 178, 232, sa), th);
            dl->AddLine(ImVec2(p.x - r, p.y + r), ImVec2(p.x + r, p.y - r), tone(124, 178, 232, sa), th);
            break;
        case TP_SQUARE:
            dl->AddRect(ImVec2(p.x - 0.8f * r, p.y - 0.8f * r), ImVec2(p.x + 0.8f * r, p.y + 0.8f * r),
                        tone(255, 105, 248, sa), 0.15f * r, 0, th);
            break;
        default:
            break;
    }
}

void draw_label(ImDrawList* dl, const TouchControl& c, const char* text = nullptr, ImU32 col = 0) {
    if (!text) text = c.label;
    const ImVec2 sz = ImGui::CalcTextSize(text);
    dl->AddText(ImVec2(c.x - 0.5f * sz.x, c.y - 0.5f * sz.y), col ? col : kText, text);
}

/* An analog stick: the ring is the full travel, the knob sits where the finger
 * is. The knob's offset is the same one the machine gets (touch_pad_analog),
 * so what is drawn is what the game reads. */
void draw_stick(ImDrawList* dl, const TouchControl& c, bool held, float th, int16_t vx, int16_t vy) {
    const float R = 0.5f * c.w;
    dl->AddCircleFilled(ImVec2(c.x, c.y), R, kIdle);
    dl->AddCircle(ImVec2(c.x, c.y), R, kLine, 0, 0.75f * th);
    const float kr = 0.42f * R;
    const float kx = held ? c.x + (float)vx / 32767.0f * (R - kr) : c.x;
    const float ky = held ? c.y + (float)vy / 32767.0f * (R - kr) : c.y;
    dl->AddCircleFilled(ImVec2(kx, ky), kr, held ? kPressed : kLine);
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
    (void)th;
    dl->AddRectFilled(ImVec2(c.x - a, c.y - a), ImVec2(c.x + a, c.y + a), kIdle);
    for (const Arm& m : arms)
        dl->AddRectFilled(ImVec2(m.x0, m.y0), ImVec2(m.x1, m.y1), (held & m.bit) ? kPressed : kIdle, 0.5f * a);
    /* A ring where the thumb rests: the dead centre. */
    dl->AddCircle(ImVec2(c.x, c.y), 0.55f * a, kLine, 0, 1.5f);
}

void draw_pad(uint16_t held) {
    set_palette();
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
    const int analog_mask = touch_pad_analog(&lx, &ly, &rx, &ry);
    const SioPadMode mode = sio_get_pad_mode(nullptr);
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
                if (k.bits & (TP_TRIANGLE | TP_CIRCLE | TP_CROSS | TP_SQUARE)) draw_symbol(dl, k, th * 1.5f);
                else draw_label(dl, k);
                break;
            case TP_SHAPE_STICK: {
                const int bit = 1 << k.stick;
                draw_stick(dl, k, (analog_mask & bit) != 0, th, k.stick ? rx : lx, k.stick ? ry : ly);
                break;
            }
            case TP_SHAPE_RECT: {
                const ImVec2 p0(k.x - 0.5f * k.w, k.y - 0.5f * k.h), p1(k.x + 0.5f * k.w, k.y + 0.5f * k.h);
                /* Fully rounded, as Material's buttons; the interface keys are
                 * outlined buttons, the shoulders tonal ones. */
                dl->AddRectFilled(p0, p1, on ? kPressed : kIdle, 0.5f * k.h);
                if (k.action) dl->AddRect(p0, p1, kLine, 0.5f * k.h, 0, 0.75f * th);
                if (k.action == TP_ACTION_ANALOG) {
                    /* The key shows the mode it is in, in the LED's own colour:
                     * off, red, green (DOCS/controllersandmemorycards.md:369-372). */
                    const float sa = 0.55f + 0.45f * touch_pad_config()->opacity;
                    const char* name = mode == SIO_PAD_ANALOG ? "Analog" : mode == SIO_PAD_STICK ? "Stick" : "Digital";
                    const ImU32 col = mode == SIO_PAD_ANALOG ? tone(255, 120, 110, sa)
                                    : mode == SIO_PAD_STICK  ? tone(110, 230, 140, sa) : 0;
                    draw_label(dl, k, name, col);
                } else {
                    draw_label(dl, k);
                }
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

extern "C" void android_ui_profile(UiProfile* out) {
    out->touch = true;
    android_host_safe_area(out->safe);
    out->default_theme = "Pixel";
}

extern "C" void android_ui_touch_settings(void) {
    TouchPadConfig cfg = *touch_pad_config();
    bool changed = false, save = false;
    ImGui::SeparatorText("Touch controls");
    ImGui::SetNextItemWidth(-FLT_MIN);
    changed |= ImGui::SliderFloat("##tp_scale", &cfg.scale, TOUCH_PAD_SCALE_MIN, TOUCH_PAD_SCALE_MAX,
                                  "Size %.2fx", ImGuiSliderFlags_AlwaysClamp);
    save |= ImGui::IsItemDeactivatedAfterEdit();   /* written when the finger lifts, not per step */
    ImGui::SetNextItemWidth(-FLT_MIN);
    float pct = cfg.opacity * 100.0f;
    if (ImGui::SliderFloat("##tp_opacity", &pct, TOUCH_PAD_OPACITY_MIN * 100.0f, 100.0f,
                           "Opacity %.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
        cfg.opacity = pct / 100.0f;
        changed = true;
    }
    save |= ImGui::IsItemDeactivatedAfterEdit();
    if (ImGui::Checkbox("Vibrate on press", &cfg.haptics)) changed = save = true;
    if (ImGui::Checkbox("Hide when a controller is used", &cfg.hide_on_gamepad)) changed = save = true;
    if (ImGui::Checkbox("Swap Cross / Circle", &cfg.swap_cross_circle)) changed = save = true;
    bool shown = touch_pad_visible();
    if (ImGui::Checkbox("Show the touch pad", &shown)) touch_pad_set_visible(shown);
    if (changed) touch_pad_set_config(&cfg);
    if (save) (void)android_host_save_touch_config();
    ImGui::TextDisabled("Saved in %s. The touch that brings a hidden pad back presses nothing.",
                        TOUCH_PAD_CONFIG_FILE);
}

extern "C" int android_ui_frame(bool active) {
    const ImVec2 view = ImGui::GetIO().DisplaySize;
    touch_pad_set_analog_mode(sio_get_pad_mode(nullptr) != SIO_PAD_DIGITAL);
    touch_pad_set_view(view.x, view.y, active);
    if (active) draw_pad(touch_pad_buttons());
    const int actions = touch_pad_take_actions();
    if (actions & TP_ACTION_HIDE) touch_pad_set_visible(!touch_pad_visible());
    /* One tick per new press or key, like the Pixel's own keyboard. */
    const uint16_t fresh = touch_pad_take_new_presses();
    if (touch_pad_config()->haptics && (fresh || actions)) android_host_haptic_tick();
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

    float safe[4];
    android_host_safe_area(safe);
    row("Safe area", "L %.1f%%  T %.1f%%  R %.1f%%  B %.1f%%",
        (double)(safe[0] * 100.0f), (double)(safe[1] * 100.0f), (double)(safe[2] * 100.0f), (double)(safe[3] * 100.0f));

    android_ui_touch_settings();
    const uint16_t held = touch_pad_buttons();
    row("Fingers", "%d down, buttons %04X%s", touch_pad_finger_count(), (unsigned)held,
        touch_pad_auto_hidden() ? ", hidden for a controller" : "");
    ImGui::TextDisabled("Logs: logcat tag \"ZoniStation\", and logs/ in the folder above.");
}
