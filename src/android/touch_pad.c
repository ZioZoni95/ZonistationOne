/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
/* The touch pad's logic: layout, multi-touch hit test, button word.
 * See include/touch_pad.h. Portable C on purpose — it is built into the Android
 * app and into tests/touch_pad_test.c on any host. */
#include "touch_pad.h"

#include <math.h>
#include <string.h>

typedef struct {
    bool     used;
    uint64_t id;
    float    x, y;
} Finger;

static Finger       s_fingers[TOUCH_PAD_MAX_FINGERS];
static TouchControl s_ctl[TOUCH_PAD_MAX_CONTROLS];
static int          s_ctl_n;
static float        s_w, s_h;
static bool         s_active;
static bool         s_visible = true;
static int          s_actions;

/* The layout, in fractions of the short side so it keeps its proportions from a
 * phone held sideways to a tablet. Thumbs rest at the bottom corners, the
 * shoulders sit where index fingers reach, and the three interface keys go in
 * the middle of the top edge, away from both. */
static void layout(void) {
    const float u = (s_w < s_h) ? s_w : s_h;
    const float m = 0.04f * u;
    s_ctl_n = 0;
    if (u <= 0.0f) return;

#define ADD(shape_, x_, y_, w_, h_, bits_, action_, label_) \
    s_ctl[s_ctl_n++] = (TouchControl){ (shape_), (x_), (y_), (w_), (h_), (uint16_t)(bits_), (action_), (label_) }

    /* D-pad, bottom left. */
    const float dpad_d  = 0.40f * u;
    const float base_y  = s_h - m - 0.5f * dpad_d - 0.02f * u;
    const float dpad_x  = m + 0.5f * dpad_d + 0.04f * u;
    ADD(TP_SHAPE_DPAD, dpad_x, base_y, dpad_d, dpad_d, TP_UP | TP_DOWN | TP_LEFT | TP_RIGHT, 0, "D-pad");

    /* Face buttons, bottom right, in the pad's own diamond. */
    const float face_d  = 0.13f * u;
    const float face_o  = 0.135f * u;
    const float face_x  = s_w - m - 0.22f * u;
    ADD(TP_SHAPE_CIRCLE, face_x, base_y - face_o, face_d, face_d, TP_TRIANGLE, 0, "Triangle");
    ADD(TP_SHAPE_CIRCLE, face_x + face_o, base_y, face_d, face_d, TP_CIRCLE, 0, "Circle");
    ADD(TP_SHAPE_CIRCLE, face_x, base_y + face_o, face_d, face_d, TP_CROSS, 0, "Cross");
    ADD(TP_SHAPE_CIRCLE, face_x - face_o, base_y, face_d, face_d, TP_SQUARE, 0, "Square");

    /* Shoulders: L2/R2 on the edge, L1/R1 just inside them. */
    const float sh_w = 0.26f * u, sh_h = 0.09f * u;
    ADD(TP_SHAPE_RECT, m + 0.5f * sh_w, m + 0.5f * sh_h, sh_w, sh_h, TP_L2, 0, "L2");
    ADD(TP_SHAPE_RECT, m + 0.5f * sh_w, m + 1.5f * sh_h + 0.02f * u, sh_w, sh_h, TP_L1, 0, "L1");
    ADD(TP_SHAPE_RECT, s_w - m - 0.5f * sh_w, m + 0.5f * sh_h, sh_w, sh_h, TP_R2, 0, "R2");
    ADD(TP_SHAPE_RECT, s_w - m - 0.5f * sh_w, m + 1.5f * sh_h + 0.02f * u, sh_w, sh_h, TP_R1, 0, "R1");

    /* Select and Start, bottom centre. */
    const float ss_d = 0.10f * u;
    ADD(TP_SHAPE_CIRCLE, 0.5f * s_w - 0.12f * u, s_h - m - 0.5f * ss_d, ss_d, ss_d, TP_SELECT, 0, "Select");
    ADD(TP_SHAPE_CIRCLE, 0.5f * s_w + 0.12f * u, s_h - m - 0.5f * ss_d, ss_d, ss_d, TP_START, 0, "Start");

    /* The interface's own keys, top centre. */
    const float ik_w = 0.16f * u, ik_h = 0.08f * u, ik_y = m + 0.5f * ik_h;
    ADD(TP_SHAPE_RECT, 0.5f * s_w - 0.19f * u, ik_y, ik_w, ik_h, 0, TP_ACTION_MENU,  "Menu");
    ADD(TP_SHAPE_RECT, 0.5f * s_w,             ik_y, ik_w, ik_h, 0, TP_ACTION_HIDE,  "Pad");
    ADD(TP_SHAPE_RECT, 0.5f * s_w + 0.19f * u, ik_y, ik_w, ik_h, 0, TP_ACTION_DEBUG, "Debug");
#undef ADD
}

void touch_pad_init(void) {
    memset(s_fingers, 0, sizeof(s_fingers));
    s_ctl_n   = 0;
    s_w = s_h = 0.0f;
    s_active  = false;
    s_visible = true;
    s_actions = 0;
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

void touch_pad_set_visible(bool visible) { s_visible = visible; }
bool touch_pad_visible(void) { return s_visible; }

/* A control is live when the pad is shown, or when it is the key that shows it. */
static bool control_live(const TouchControl* c) {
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
            const float r = 0.6f * c->w;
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
    f->used = true;
    f->id   = id;
    f->x    = x;
    f->y    = y;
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
    if (!s_active || !s_visible) return 0;
    uint16_t b = 0;
    for (int f = 0; f < TOUCH_PAD_MAX_FINGERS; f++) {
        if (!s_fingers[f].used) continue;
        const float x = s_fingers[f].x, y = s_fingers[f].y;
        for (int i = 0; i < s_ctl_n; i++) {
            const TouchControl* c = &s_ctl[i];
            if (c->action || !hit(c, x, y)) continue;
            b |= (c->shape == TP_SHAPE_DPAD) ? dpad_bits(c, x, y) : c->bits;
        }
    }
    return b;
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
