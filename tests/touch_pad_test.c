/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
/* src/android/touch_pad.c, the on-screen pad of the Android build.
 *
 * Portable C, so it is checked here on any host: the layout lands inside the
 * view, a finger on a control presses exactly that control, the D-pad reads
 * diagonals and has a dead centre, a sliding thumb changes the press without
 * lifting, the interface keys fire once per touch, and an inactive or hidden
 * pad presses nothing — the case that would leak a held button into the game
 * when the quick menu opens. */
#include "../src/android/touch_pad.c"

#include <stdio.h>

static int g_checks, g_failed;
#define CHECK(cond, msg) do { g_checks++; if (!(cond)) { g_failed++; \
    printf("FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)

static const TouchControl* find_label(const char* label) {
    const TouchControl* c;
    int n = touch_pad_layout(&c);
    for (int i = 0; i < n; i++)
        if (strcmp(c[i].label, label) == 0) return &c[i];
    return NULL;
}

int main(void) {
    const float W = 2424.0f / 2.6f, H = 1080.0f / 2.6f;   /* a phone held sideways, in points */

    touch_pad_init();
    touch_pad_finger_down(1, 10, 10);
    CHECK(touch_pad_buttons() == 0, "nothing is pressed before a view exists");

    touch_pad_set_view(W, H, true);
    const TouchControl* c;
    int n = touch_pad_layout(&c);
    CHECK(n == 14, "fourteen controls: D-pad, four face, four shoulders, Select, Start, three keys");
    bool inside = true;
    for (int i = 0; i < n; i++)
        if (c[i].x - 0.5f * c[i].w < 0 || c[i].x + 0.5f * c[i].w > W ||
            c[i].y - 0.5f * c[i].h < 0 || c[i].y + 0.5f * c[i].h > H) inside = false;
    CHECK(inside, "every control lies inside the view");

    const TouchControl* cross = find_label("Cross");
    const TouchControl* circle = find_label("Circle");
    const TouchControl* dpad = find_label("D-pad");
    const TouchControl* start = find_label("Start");
    const TouchControl* menu = find_label("Menu");
    const TouchControl* hide = find_label("Pad");
    CHECK(cross && circle && dpad && start && menu && hide, "the named controls exist");
    if (!(cross && circle && dpad && start && menu && hide)) goto done;

    touch_pad_release_all();
    touch_pad_finger_down(7, cross->x, cross->y);
    CHECK(touch_pad_buttons() == TP_CROSS, "a finger on Cross presses Cross only");
    touch_pad_finger_move(7, circle->x, circle->y);
    CHECK(touch_pad_buttons() == TP_CIRCLE, "sliding onto Circle moves the press without lifting");
    touch_pad_finger_down(8, start->x, start->y);
    CHECK(touch_pad_buttons() == (TP_CIRCLE | TP_START), "two fingers press two buttons");
    touch_pad_finger_up(7);
    CHECK(touch_pad_buttons() == TP_START, "lifting one finger releases only its button");
    touch_pad_finger_up(8);
    CHECK(touch_pad_buttons() == 0, "all fingers up, nothing pressed");

    const float r = 0.4f * dpad->w;
    touch_pad_finger_down(3, dpad->x, dpad->y);
    CHECK(touch_pad_buttons() == 0, "the D-pad's centre is dead");
    touch_pad_finger_move(3, dpad->x, dpad->y - r);
    CHECK(touch_pad_buttons() == TP_UP, "above the centre is Up (screen y grows down)");
    touch_pad_finger_move(3, dpad->x + r, dpad->y);
    CHECK(touch_pad_buttons() == TP_RIGHT, "right of the centre is Right");
    touch_pad_finger_move(3, dpad->x + 0.7f * r, dpad->y + 0.7f * r);
    CHECK(touch_pad_buttons() == (TP_RIGHT | TP_DOWN), "the lower-right diagonal is Right+Down");
    touch_pad_finger_move(3, dpad->x - 0.7f * r, dpad->y - 0.7f * r);
    CHECK(touch_pad_buttons() == (TP_LEFT | TP_UP), "the upper-left diagonal is Left+Up");
    touch_pad_finger_up(3);

    (void)touch_pad_take_actions();
    touch_pad_finger_down(4, menu->x, menu->y);
    CHECK(touch_pad_take_actions() == TP_ACTION_MENU, "a tap on Menu asks for the menu");
    CHECK(touch_pad_take_actions() == 0, "the action is taken once, not while held");
    CHECK(touch_pad_buttons() == 0, "the interface keys press no pad button");
    touch_pad_finger_up(4);

    touch_pad_finger_down(5, cross->x, cross->y);
    touch_pad_set_view(W, H, false);
    CHECK(touch_pad_buttons() == 0, "an inactive pad presses nothing");
    touch_pad_set_view(W, H, true);
    CHECK(touch_pad_buttons() == 0, "a finger held across the menu does not come back pressed");
    CHECK(touch_pad_finger_count() == 0, "going inactive released every finger");

    touch_pad_set_visible(false);
    touch_pad_finger_down(6, cross->x, cross->y);
    CHECK(touch_pad_buttons() == 0, "a hidden pad presses nothing");
    touch_pad_finger_up(6);
    touch_pad_finger_down(9, hide->x, hide->y);
    CHECK(touch_pad_take_actions() == TP_ACTION_HIDE, "the Pad key still answers while hidden");
    touch_pad_finger_up(9);
    touch_pad_finger_down(10, menu->x, menu->y);
    CHECK(touch_pad_take_actions() == 0, "the other keys are gone while hidden");

    touch_pad_set_view(H, W, true);
    n = touch_pad_layout(&c);
    inside = true;
    for (int i = 0; i < n; i++)
        if (c[i].x - 0.5f * c[i].w < 0 || c[i].x + 0.5f * c[i].w > H ||
            c[i].y - 0.5f * c[i].h < 0 || c[i].y + 0.5f * c[i].h > W) inside = false;
    CHECK(inside, "held upright, the layout is recomputed and still fits");

done:
    printf("touch_pad_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
