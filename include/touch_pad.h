/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
#ifndef TOUCH_PAD_H
#define TOUCH_PAD_H

#include <stdbool.h>
#include <stdint.h>

/* A PlayStation pad drawn on a touch screen: the layout, the multi-touch hit
 * test and the button word, with no SDL, no ImGui and no Android in it. The
 * Android module feeds it finger positions and draws what touch_pad_layout()
 * returns; tests/touch_pad_test.c drives it on any host.
 *
 * Coordinates are in the units of the view it is given (ImGui display points on
 * Android), origin top-left. Every finger down is tested against every control
 * each time the word is asked for, so a thumb that slides from one D-pad
 * direction to the next, or from Cross onto Circle, changes the press without
 * lifting — what a real pad's rocker does. */

/* PSX button bits, as in controller.h (bit set here = pressed; the SIO word is
 * the inverse, 0 = pressed). */
enum {
    TP_SELECT = 1u << 0,  TP_L3 = 1u << 1,  TP_R3 = 1u << 2,  TP_START = 1u << 3,
    TP_UP     = 1u << 4,  TP_RIGHT = 1u << 5, TP_DOWN = 1u << 6, TP_LEFT = 1u << 7,
    TP_L2     = 1u << 8,  TP_R2 = 1u << 9,  TP_L1 = 1u << 10, TP_R1 = 1u << 11,
    TP_TRIANGLE = 1u << 12, TP_CIRCLE = 1u << 13, TP_CROSS = 1u << 14, TP_SQUARE = 1u << 15
};

/* Things a tap asks of the interface rather than of the game. Edge-triggered:
 * one per finger-down, collected by touch_pad_take_actions(). */
enum {
    TP_ACTION_MENU  = 1 << 0,   /* open the quick menu (Esc) */
    TP_ACTION_DEBUG = 1 << 1,   /* switch to the debug workspace */
    TP_ACTION_HIDE  = 1 << 2    /* hide or show the pad itself */
};

typedef enum {
    TP_SHAPE_DPAD = 0,          /* the cross; direction from the angle */
    TP_SHAPE_CIRCLE,            /* face buttons, Start, Select */
    TP_SHAPE_RECT               /* shoulders, the two interface keys */
} TouchShape;

typedef struct {
    TouchShape  shape;
    float       x, y;           /* centre */
    float       w, h;           /* RECT: size; CIRCLE/DPAD: w = h = diameter */
    uint16_t    bits;           /* buttons it presses (DPAD: all four directions) */
    int         action;         /* TP_ACTION_* for the interface keys, else 0 */
    const char* label;
} TouchControl;

#define TOUCH_PAD_MAX_FINGERS  10
#define TOUCH_PAD_MAX_CONTROLS 16

/* Starts empty, enabled and with no view: nothing is pressed until a view
 * exists, so a frame drawn before the first layout cannot press anything. */
void touch_pad_init(void);

/* The size of the surface the pad is drawn on and whether it is in use this
 * frame (gameplay shell, menu closed). An inactive pad releases every finger:
 * a thumb resting on Cross while the menu opens must not reach the game when
 * it closes. The layout is recomputed when the size changes. */
void touch_pad_set_view(float w, float h, bool active);

/* The view last set, so a caller holding normalised finger positions (SDL gives
 * 0..1) can turn them into view units. 0 x 0 before the first view. */
void touch_pad_get_view(float* w, float* h);

/* Shows or hides the controls; hidden still answers the HIDE key so it can come
 * back, and presses nothing else. */
void touch_pad_set_visible(bool visible);
bool touch_pad_visible(void);

/* One finger event, position already in view units. `id` is the platform's
 * finger id (SDL_FingerID truncated); up to TOUCH_PAD_MAX_FINGERS at once, the
 * rest ignored. */
void touch_pad_finger_down(uint64_t id, float x, float y);
void touch_pad_finger_move(uint64_t id, float x, float y);
void touch_pad_finger_up(uint64_t id);
void touch_pad_release_all(void);

/* Buttons held right now, bit set = pressed (TP_*). */
uint16_t touch_pad_buttons(void);

/* Interface actions since the last call (TP_ACTION_*), then cleared. */
int touch_pad_take_actions(void);

/* The controls as laid out for the current view, for drawing. Returns the count. */
int touch_pad_layout(const TouchControl** out);

/* Fingers down right now (for the debug panel). */
int touch_pad_finger_count(void);

#endif /* TOUCH_PAD_H */
