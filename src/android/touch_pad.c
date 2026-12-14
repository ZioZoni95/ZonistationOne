/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
/* The touch pad's logic: layout, multi-touch hit test, button word, settings.
 * See include/touch_pad.h. Portable C on purpose — it is built into the Android
 * app and into tests/touch_pad_test.c on any host. */
#include "touch_pad.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What a finger belongs to: nothing yet (tested against every control each
 * time), the D-pad (captured until it lifts), or the touch that brought an
 * auto-hidden pad back (presses nothing until it lifts). */
enum { OWN_FREE = 0, OWN_DPAD, OWN_SWALLOWED };

typedef struct {
    bool     used;
    uint64_t id;
    float    x, y;
    int      owner;
} Finger;

static Finger         s_fingers[TOUCH_PAD_MAX_FINGERS];
static TouchControl   s_ctl[TOUCH_PAD_MAX_CONTROLS];
static int            s_ctl_n;
static float          s_w, s_h;
static float          s_safe[4];          /* left, top, right, bottom, fractions */
static bool           s_active;
static bool           s_visible = true;
static bool           s_auto_hidden;
static int            s_actions;
static uint16_t       s_prev_pressed;
static TouchPadConfig s_cfg;

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

static bool is_face(const TouchControl* c) {
    return c->bits == TP_TRIANGLE || c->bits == TP_CIRCLE || c->bits == TP_CROSS || c->bits == TP_SQUARE;
}

/* --- layout ----------------------------------------------------------------
 * Everything is in fractions of the safe area's short side `u`; the game
 * controls are sized by k = u * scale, and the margins and the interface keys
 * by u alone, so a larger pad does not push the keys off the screen. `k` is
 * reduced where the view is too narrow for the chosen scale, so the controls
 * never cover one another: that is what tests/touch_pad_test.c checks across
 * phone, tablet and split-screen shapes. Thumbs rest at the bottom corners. */

#define ADD(shape_, x_, y_, w_, h_, bits_, action_, label_) \
    s_ctl[s_ctl_n++] = (TouchControl){ (shape_), (x_), (y_), (w_), (h_), (uint16_t)(bits_), (action_), (label_) }

static void layout(void) {
    s_ctl_n = 0;
    const float L = s_w * s_safe[0], T = s_h * s_safe[1];
    const float R = s_w - s_w * s_safe[2], B = s_h - s_h * s_safe[3];
    const float aw = R - L, ah = B - T;
    if (aw <= 0.0f || ah <= 0.0f) return;
    const bool  portrait = ah > aw;
    const float u  = portrait ? aw : ah;
    const float m  = 0.04f * u;
    const float g  = 0.03f * u;                 /* gap between rows */
    const float cx = L + 0.5f * aw;

    /* The largest k that still fits, from where each control can be touched
     * (hit(), a little wider than it is drawn): the D-pad and the face diamond
     * side by side; in landscape also the shoulders beside the centred
     * Select/Start row and beside the interface keys, and the shoulder stack
     * above the D-pad; upright, the whole stack in the height. */
    float k = u * s_cfg.scale;
    float kmax = (aw - 0.16f * u) / 0.87f;
    if (!portrait) {
        const float k_ss   = (0.5f * aw - 0.06f * u) / 0.455f;
        const float k_keys = (0.5f * aw - 0.307f * u) / 0.273f;
        const float k_vert = (ah - 0.16f * u) / 0.68f;
        if (k_ss < kmax)   kmax = k_ss;
        if (k_keys < kmax) kmax = k_keys;
        if (k_vert < kmax) kmax = k_vert;
    } else {
        const float k_vert = (ah - 0.33f * u) / 0.74f;
        if (k_vert < kmax) kmax = k_vert;
    }
    if (k > kmax) k = kmax;
    if (k < 0.3f * u) k = 0.3f * u;

    /* D-pad bottom left, face diamond bottom right, on one baseline. */
    const float dpad_d = 0.40f * k;
    const float base_y = B - m - 0.5f * dpad_d - 0.02f * u;
    const float dpad_x = L + m + 0.04f * u + 0.5f * dpad_d;
    ADD(TP_SHAPE_DPAD, dpad_x, base_y, dpad_d, dpad_d, TP_UP | TP_DOWN | TP_LEFT | TP_RIGHT, 0, "D-pad");

    const float face_d = 0.13f * k, face_o = 0.135f * k;
    const float face_x = R - m - 0.02f * u - face_o - 0.5f * face_d;
    ADD(TP_SHAPE_CIRCLE, face_x, base_y - face_o, face_d, face_d, TP_TRIANGLE, 0, "Triangle");
    ADD(TP_SHAPE_CIRCLE, face_x + face_o, base_y, face_d, face_d, TP_CIRCLE, 0, "Circle");
    ADD(TP_SHAPE_CIRCLE, face_x, base_y + face_o, face_d, face_d, TP_CROSS, 0, "Cross");
    ADD(TP_SHAPE_CIRCLE, face_x - face_o, base_y, face_d, face_d, TP_SQUARE, 0, "Square");

    const float sh_w = 0.26f * k, sh_h = 0.11f * k;
    const float ss_d = 0.10f * k, ss_o = 0.12f * k;
    const float ik_w = 0.14f * u, ik_h = 0.115f * u, ik_o = 0.17f * u;   /* 48 dp tall to touch on a phone */
    float sh_y, ss_y, ik_y;

    if (!portrait) {
        /* Shoulders in the top corners, L2/R2 on the edge, L1/R1 below them;
         * the interface keys in the middle of the top edge. Select and Start
         * sit at the bottom centre when the D-pad's reach leaves room there,
         * otherwise in a row under the keys. */
        sh_y = T + m + 0.5f * sh_h;
        ik_y = T + m + 0.5f * ik_h;
        const float dpad_reach = dpad_x + 0.575f * dpad_d;            /* hit radius, see hit() */
        const float face_reach = face_x - face_o - 0.75f * face_d;
        const bool bottom = cx - ss_o - 0.6f * ss_d >= dpad_reach + 0.02f * u &&
                            cx + ss_o + 0.6f * ss_d <= face_reach - 0.02f * u;
        ss_y = bottom ? B - m - 0.5f * ss_d : T + m + ik_h + g + 0.5f * ss_d;
    } else {
        /* Upright: everything stacks up from the bottom, under the picture —
         * Select/Start above the D-pad row, the shoulders above them, the keys
         * on top. */
        ss_y = base_y - 0.5f * dpad_d - g - 0.6f * ss_d;
        sh_y = ss_y - 0.6f * ss_d - g - 1.5f * sh_h - 0.02f * u;
        ik_y = sh_y - 0.5f * sh_h - g - 0.5f * ik_h;
    }

    ADD(TP_SHAPE_RECT, L + m + 0.5f * sh_w, sh_y, sh_w, sh_h, TP_L2, 0, "L2");
    ADD(TP_SHAPE_RECT, L + m + 0.5f * sh_w, sh_y + sh_h + 0.02f * u, sh_w, sh_h, TP_L1, 0, "L1");
    ADD(TP_SHAPE_RECT, R - m - 0.5f * sh_w, sh_y, sh_w, sh_h, TP_R2, 0, "R2");
    ADD(TP_SHAPE_RECT, R - m - 0.5f * sh_w, sh_y + sh_h + 0.02f * u, sh_w, sh_h, TP_R1, 0, "R1");

    ADD(TP_SHAPE_CIRCLE, cx - ss_o, ss_y, ss_d, ss_d, TP_SELECT, 0, "Select");
    ADD(TP_SHAPE_CIRCLE, cx + ss_o, ss_y, ss_d, ss_d, TP_START, 0, "Start");

    ADD(TP_SHAPE_RECT, cx - ik_o, ik_y, ik_w, ik_h, 0, TP_ACTION_MENU,  "Menu");
    ADD(TP_SHAPE_RECT, cx,        ik_y, ik_w, ik_h, 0, TP_ACTION_HIDE,  "Pad");
    ADD(TP_SHAPE_RECT, cx + ik_o, ik_y, ik_w, ik_h, 0, TP_ACTION_DEBUG, "Debug");
}
#undef ADD

/* --- settings -------------------------------------------------------------- */

void touch_pad_config_default(TouchPadConfig* cfg) {
    cfg->scale           = 1.0f;
    cfg->opacity         = 0.45f;
    cfg->haptics         = true;
    cfg->hide_on_gamepad = true;
    cfg->swap_cross_circle = false;
}

static void clamp_config(TouchPadConfig* cfg) {
    cfg->scale   = clampf(cfg->scale, TOUCH_PAD_SCALE_MIN, TOUCH_PAD_SCALE_MAX);
    cfg->opacity = clampf(cfg->opacity, TOUCH_PAD_OPACITY_MIN, 1.0f);
}

static bool parse_float(const char* v, float* out) {
    char* end;
    const float f = strtof(v, &end);
    if (end == v || f != f) return false;           /* nothing read, or NaN */
    while (*end == ' ' || *end == '\t') end++;
    if (*end) return false;
    *out = f;
    return true;
}

static bool parse_bool(const char* v, bool* out) {
    if (!strcmp(v, "1") || !strcmp(v, "true") || !strcmp(v, "on") || !strcmp(v, "yes"))  { *out = true;  return true; }
    if (!strcmp(v, "0") || !strcmp(v, "false") || !strcmp(v, "off") || !strcmp(v, "no")) { *out = false; return true; }
    return false;
}

int touch_pad_config_parse(const char* text, TouchPadConfig* cfg) {
    int applied = 0;
    while (text && *text) {
        char line[128];
        size_t n = strcspn(text, "\n");
        const size_t take = n < sizeof(line) - 1 ? n : sizeof(line) - 1;
        memcpy(line, text, take);
        line[take] = '\0';
        text += n + (text[n] == '\n');

        char* hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char* key = line;
        char* val = eq + 1;
        while (*key && isspace((unsigned char)*key)) key++;
        while (*val && isspace((unsigned char)*val)) val++;
        for (char* e = key + strlen(key); e > key && isspace((unsigned char)e[-1]); ) *--e = '\0';
        for (char* e = val + strlen(val); e > val && isspace((unsigned char)e[-1]); ) *--e = '\0';

        bool ok = false;
        if (!strcmp(key, "scale"))                ok = parse_float(val, &cfg->scale);
        else if (!strcmp(key, "opacity"))         ok = parse_float(val, &cfg->opacity);
        else if (!strcmp(key, "haptics"))         ok = parse_bool(val, &cfg->haptics);
        else if (!strcmp(key, "hide_on_gamepad")) ok = parse_bool(val, &cfg->hide_on_gamepad);
        else if (!strcmp(key, "swap_cross_circle")) ok = parse_bool(val, &cfg->swap_cross_circle);
        applied += ok ? 1 : 0;
    }
    clamp_config(cfg);
    return applied;
}

int touch_pad_config_format(const TouchPadConfig* cfg, char* buf, size_t size) {
    return snprintf(buf, size,
                    "# ZoniStation One touch pad (Android)\n"
                    "scale=%.2f\nopacity=%.2f\nhaptics=%d\nhide_on_gamepad=%d\nswap_cross_circle=%d\n",
                    (double)cfg->scale, (double)cfg->opacity,
                    cfg->haptics ? 1 : 0, cfg->hide_on_gamepad ? 1 : 0, cfg->swap_cross_circle ? 1 : 0);
}

void touch_pad_set_config(const TouchPadConfig* cfg) {
    s_cfg = *cfg;
    clamp_config(&s_cfg);
    if (!s_cfg.hide_on_gamepad) s_auto_hidden = false;
    layout();
}

const TouchPadConfig* touch_pad_config(void) { return &s_cfg; }

/* --- state ----------------------------------------------------------------- */

void touch_pad_init(void) {
    memset(s_fingers, 0, sizeof(s_fingers));
    memset(s_safe, 0, sizeof(s_safe));
    s_ctl_n        = 0;
    s_w = s_h      = 0.0f;
    s_active       = false;
    s_visible      = true;
    s_auto_hidden  = false;
    s_actions      = 0;
    s_prev_pressed = 0;
    touch_pad_config_default(&s_cfg);
}

void touch_pad_release_all(void) {
    memset(s_fingers, 0, sizeof(s_fingers));
}

void touch_pad_set_view(float w, float h, bool active) {
    if (w != s_w || h != s_h) {
        s_w = w;
        s_h = h;
        layout();
    }
    if (!active && s_active) touch_pad_release_all();
    s_active = active;
}

void touch_pad_get_view(float* w, float* h) {
    if (w) *w = s_w;
    if (h) *h = s_h;
}

void touch_pad_set_safe_area(float left, float top, float right, float bottom) {
    const float v[4] = { clampf(left, 0.0f, 0.45f), clampf(top, 0.0f, 0.45f),
                         clampf(right, 0.0f, 0.45f), clampf(bottom, 0.0f, 0.45f) };
    if (memcmp(v, s_safe, sizeof v) == 0) return;
    memcpy(s_safe, v, sizeof v);
    layout();
}

void touch_pad_set_visible(bool visible) { s_visible = visible; }
bool touch_pad_visible(void) { return s_visible && !s_auto_hidden; }

void touch_pad_note_gamepad(void) {
    if (!s_cfg.hide_on_gamepad || s_auto_hidden) return;
    s_auto_hidden = true;
    /* Whatever the thumbs were holding goes: the player has switched pads. */
    touch_pad_release_all();
}

bool touch_pad_auto_hidden(void) { return s_auto_hidden; }

/* A control is live when the pad is shown, or when it is the key that shows it. */
static bool control_live(const TouchControl* c) {
    if (s_auto_hidden) return false;
    return s_visible || c->action == TP_ACTION_HIDE;
}

static bool hit(const TouchControl* c, float x, float y) {
    const float dx = x - c->x, dy = y - c->y;
    switch (c->shape) {
        case TP_SHAPE_DPAD: {
            /* A little past the drawn edge: a thumb pushing hard drifts out. */
            const float r = 0.5f * c->w * 1.15f;
            return dx * dx + dy * dy <= r * r;
        }
        case TP_SHAPE_CIRCLE: {
            /* Face buttons reach further, so their reaches overlap in the gap
             * between two neighbours and one thumb there presses both. */
            const float r = (is_face(c) ? 0.75f : 0.6f) * c->w;
            return dx * dx + dy * dy <= r * r;
        }
        case TP_SHAPE_RECT:
        default:
            return fabsf(dx) <= 0.55f * c->w && fabsf(dy) <= 0.55f * c->h;
    }
}

/* Eight sectors of 45 degrees, with a dead centre so a resting thumb presses
 * nothing. Screen y grows downwards. */
static uint16_t dpad_bits(const TouchControl* c, float x, float y) {
    const float dx = x - c->x, dy = y - c->y;
    const float dead = 0.15f * 0.5f * c->w;
    if (dx * dx + dy * dy < dead * dead) return 0;
    const float a = atan2f(-dy, dx);              /* 0 = right, +pi/2 = up */
    const float s = 3.14159265f / 8.0f;           /* half a sector */
    uint16_t b = 0;
    if (a > -3.0f * s && a <  3.0f * s)            b |= TP_RIGHT;
    if (a >  1.0f * s && a <  7.0f * s)            b |= TP_UP;
    if (a >  5.0f * s || a < -5.0f * s)            b |= TP_LEFT;
    if (a < -1.0f * s && a > -7.0f * s)            b |= TP_DOWN;
    return b;
}

static const TouchControl* dpad_control(void) {
    for (int i = 0; i < s_ctl_n; i++)
        if (s_ctl[i].shape == TP_SHAPE_DPAD) return &s_ctl[i];
    return NULL;
}

static Finger* find(uint64_t id) {
    for (int i = 0; i < TOUCH_PAD_MAX_FINGERS; i++)
        if (s_fingers[i].used && s_fingers[i].id == id) return &s_fingers[i];
    return NULL;
}

void touch_pad_finger_down(uint64_t id, float x, float y) {
    if (!s_active) return;
    Finger* f = find(id);
    if (!f) {
        for (int i = 0; i < TOUCH_PAD_MAX_FINGERS && !f; i++)
            if (!s_fingers[i].used) f = &s_fingers[i];
        if (!f) return;
    }
    f->used  = true;
    f->id    = id;
    f->x     = x;
    f->y     = y;
    f->owner = OWN_FREE;

    if (s_auto_hidden) {
        s_auto_hidden = false;
        f->owner = OWN_SWALLOWED;
        return;
    }
    const TouchControl* d = dpad_control();
    if (d && s_visible && hit(d, x, y)) f->owner = OWN_DPAD;
    /* The interface keys act on the touch itself, once, not while held. */
    for (int i = 0; i < s_ctl_n; i++)
        if (s_ctl[i].action && control_live(&s_ctl[i]) && hit(&s_ctl[i], x, y))
            s_actions |= s_ctl[i].action;
}

void touch_pad_finger_move(uint64_t id, float x, float y) {
    Finger* f = find(id);
    if (!f) return;
    f->x = x;
    f->y = y;
}

void touch_pad_finger_up(uint64_t id) {
    Finger* f = find(id);
    if (f) f->used = false;
}

uint16_t touch_pad_buttons(void) {
    if (!s_active || !touch_pad_visible()) return 0;
    uint16_t b = 0;
    const TouchControl* d = dpad_control();
    for (int f = 0; f < TOUCH_PAD_MAX_FINGERS; f++) {
        const Finger* fg = &s_fingers[f];
        if (!fg->used || fg->owner == OWN_SWALLOWED) continue;
        if (fg->owner == OWN_DPAD) {
            if (d) b |= dpad_bits(d, fg->x, fg->y);
            continue;
        }
        for (int i = 0; i < s_ctl_n; i++) {
            const TouchControl* c = &s_ctl[i];
            if (c->action || !hit(c, fg->x, fg->y)) continue;
            b |= (c->shape == TP_SHAPE_DPAD) ? dpad_bits(c, fg->x, fg->y) : c->bits;
        }
    }
    if (s_cfg.swap_cross_circle) {
        const uint16_t cross = (uint16_t)(b & TP_CROSS), circle = (uint16_t)(b & TP_CIRCLE);
        b = (uint16_t)((b & ~(TP_CROSS | TP_CIRCLE)) | (cross ? TP_CIRCLE : 0) | (circle ? TP_CROSS : 0));
    }
    return b;
}

uint16_t touch_pad_take_new_presses(void) {
    const uint16_t now = touch_pad_buttons();
    const uint16_t fresh = (uint16_t)(now & ~s_prev_pressed);
    s_prev_pressed = now;
    return fresh;
}

int touch_pad_take_actions(void) {
    int a = s_actions;
    s_actions = 0;
    return a;
}

int touch_pad_layout(const TouchControl** out) {
    if (out) *out = s_ctl;
    return s_ctl_n;
}

int touch_pad_finger_count(void) {
    int n = 0;
    for (int i = 0; i < TOUCH_PAD_MAX_FINGERS; i++) n += s_fingers[i].used ? 1 : 0;
    return n;
}
