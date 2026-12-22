/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
/* src/android/touch_pad.c, the on-screen pad of the Android build.
 *
 * Portable C, so it is checked here on any host. There is no document for a
 * touch pad the way psx-spx documents the console; what is checked is the
 * behaviour the established Android emulators' overlays agree on (PPSSPP,
 * DuckStation, RetroArch — behaviour only, nothing taken from their code):
 *   - a finger presses exactly the control under it, slides between controls
 *     without lifting, and two fingers press two buttons;
 *   - a thumb that lands on the D-pad keeps steering it when it drifts off;
 *     the D-pad has a dead centre and reads diagonals;
 *   - a thumb between two neighbouring face buttons presses both;
 *   - no point of the screen reaches two controls otherwise, and every control
 *     lies inside the area the system bars and the camera cutout leave free,
 *     on phone, tablet, ultrawide and split-screen shapes, at every size;
 *   - every target is at least 48 dp on a Pixel 10 (Material's minimum);
 *   - size, opacity, vibration and auto-hide are settings kept in a file;
 *   - a physical controller hides the pad, and the touch that brings it back
 *     presses nothing;
 *   - interface keys fire once per touch, an inactive or hidden pad presses
 *     nothing, and a finger held across the menu does not come back pressed;
 *   - a vibration tick is owed once per new press, not while held. */
#include "../src/android/touch_pad.c"

#include <stdio.h>

static int g_checks, g_failed;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_failed++; \
    printf("FAIL (line %d): ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* Pixel 10, held sideways, in dp: 2424 x 1080 px at 2.625 px per dp. */
static const float W = 2424.0f / 2.625f, H = 1080.0f / 2.625f;

static const TouchControl* find_label(const char* label) {
    const TouchControl* c;
    int n = touch_pad_layout(&c);
    for (int i = 0; i < n; i++)
        if (strcmp(c[i].label, label) == 0) return &c[i];
    return NULL;
}

static void reset(void) {
    touch_pad_init();
    touch_pad_set_view(W, H, true);
}

/* --- layout across shapes -------------------------------------------------- */

static bool face_pair_adjacent(uint16_t a, uint16_t b) {
    /* Neighbours on the diamond; Triangle/Cross and Square/Circle are opposite. */
    const uint16_t m = (uint16_t)(a | b);
    return m == (TP_TRIANGLE | TP_CIRCLE) || m == (TP_CIRCLE | TP_CROSS) ||
           m == (TP_CROSS | TP_SQUARE)    || m == (TP_SQUARE | TP_TRIANGLE);
}

static void check_shape(float w, float h, float scale, const float safe[4], const char* name, bool analog) {
    touch_pad_init();
    touch_pad_set_analog_mode(analog);
    TouchPadConfig cfg;
    touch_pad_config_default(&cfg);
    cfg.scale = scale;
    touch_pad_set_config(&cfg);
    touch_pad_set_safe_area(safe[0], safe[1], safe[2], safe[3]);
    touch_pad_set_view(w, h, true);

    const TouchControl* c;
    const int n = touch_pad_layout(&c);
    const int want = analog ? 18 : 15;
    CHECK(n == want, "%s x%.1f%s: %d controls, want %d", name, (double)scale, analog ? " analog" : "", n, want);

    const float L = w * safe[0], T = h * safe[1], R = w - w * safe[2], B = h - h * safe[3];
    bool inside = true;
    for (int i = 0; i < n; i++) {
        const float hw = 0.5f * c[i].w, hh = 0.5f * c[i].h;
        if (c[i].x - hw < L - 0.01f || c[i].x + hw > R + 0.01f ||
            c[i].y - hh < T - 0.01f || c[i].y + hh > B + 0.01f) {
            inside = false;
            printf("  %s%s x%.1f: %s outside the safe area\n", name, analog ? " analog" : "", (double)scale, c[i].label);
        }
    }
    CHECK(inside, "%s x%.1f: every control inside the safe area", name, (double)scale);

    /* Sample the view: a point may reach two controls only between two
     * neighbouring face buttons. */
    const float u = (R - L) < (B - T) ? (R - L) : (B - T);
    const float step = u / 120.0f;
    int bad = 0;
    for (float y = 0; y < h && bad < 3; y += step)
        for (float x = 0; x < w && bad < 3; x += step) {
            int hits = 0, a = -1, b = -1;
            for (int i = 0; i < n; i++)
                if (hit(&c[i], x, y)) { hits++; if (a < 0) a = i; else b = i; }
            if (hits < 2) continue;
            if (hits == 2 && face_pair_adjacent(c[a].bits, c[b].bits)) continue;
            bad++;
            printf("  %s%s x%.1f: (%.0f,%.0f) reaches %s and %s\n", name, analog ? " analog" : "", (double)scale,
                   (double)x, (double)y, c[a].label, c[b].label);
        }
    CHECK(bad == 0, "%s x%.1f: no point reaches two controls except face neighbours", name, (double)scale);
}

static void test_layout_shapes(void) {
    static const struct { float w, h; const char* name; } shapes[] = {
        { 2424.0f / 2.625f, 1080.0f / 2.625f, "Pixel 10 landscape (dp)" },
        { 2424.0f, 1080.0f, "Pixel 10 landscape (px)" },
        { 1080.0f / 2.625f, 2424.0f / 2.625f, "Pixel 10 upright (dp)" },
        { 1280.0f, 800.0f, "tablet 16:10" },
        { 1024.0f, 768.0f, "tablet 4:3" },
        { 2560.0f, 1080.0f, "21:9" },
        { 1200.0f, 1080.0f, "split screen, near square" },
        { 1080.0f, 1080.0f, "square" },
        { 800.0f, 1280.0f, "tablet upright" },
        { 1080.0f, 1300.0f, "split screen, upright" },
    };
    static const float none[4]    = { 0, 0, 0, 0 };
    static const float cutout[4]  = { 0.04f, 0, 0, 0 };          /* punch hole on the left edge */
    static const float bars[4]    = { 0, 0.03f, 0, 0.05f };      /* status + gesture bar */
    static const float scales[]   = { TOUCH_PAD_SCALE_MIN, 1.0f, TOUCH_PAD_SCALE_MAX };
    for (unsigned s = 0; s < sizeof shapes / sizeof shapes[0]; s++)
        for (unsigned k = 0; k < sizeof scales / sizeof scales[0]; k++) {
            for (int an = 0; an < 2; an++) {
                check_shape(shapes[s].w, shapes[s].h, scales[k], none, shapes[s].name, an);
                check_shape(shapes[s].w, shapes[s].h, scales[k], cutout, shapes[s].name, an);
                check_shape(shapes[s].w, shapes[s].h, scales[k], bars, shapes[s].name, an);
            }
        }
}

/* Analog modes: the sticks, L3/R3 and the Analog key. */
static void test_analog(void) {
    reset();
    int16_t lx = 7, ly = 7, rx = 7, ry = 7;
    CHECK(find_label("L") == NULL && find_label("L3") == NULL, "digital mode: no sticks, no L3/R3");
    CHECK(find_label("Analog") != NULL, "the Analog key is always there");
    CHECK(touch_pad_analog(&lx, &ly, &rx, &ry) == 0, "digital mode: no stick is held");

    touch_pad_set_analog_mode(true);
    const TouchControl* l = find_label("L");
    const TouchControl* r = find_label("R");
    CHECK(l && r && l->shape == TP_SHAPE_STICK && r->shape == TP_SHAPE_STICK, "analog mode lays out two sticks");
    CHECK(l && r && l->x < r->x && l->stick == 0 && r->stick == 1, "left stick on the left");
    CHECK(find_label("L3") && find_label("R3"), "L3 and R3 appear with the sticks");

    /* At rest: nothing held, outputs untouched. */
    CHECK(touch_pad_analog(&lx, &ly, &rx, &ry) == 0 && lx == 7 && ry == 7, "no finger: outputs untouched");

    /* A finger on the left stick, pushed right by half the radius. */
    const float R = 0.5f * l->w;
    touch_pad_finger_down(1, l->x, l->y);
    CHECK(touch_pad_analog(&lx, &ly, &rx, &ry) == 1, "a finger on the left stick holds it");
    CHECK(lx == 0 && ly == 0 && rx == 7, "centre reads 0 (the dead centre), the right stick untouched");
    touch_pad_finger_move(1, l->x + 0.5f * R, l->y);
    touch_pad_analog(&lx, &ly, &rx, &ry);
    CHECK(lx > 10000 && lx < 20000 && ly == 0, "half way right: about half of the range, y 0 (lx=%d ly=%d)", lx, ly);
    touch_pad_finger_move(1, l->x + 5.0f * R, l->y - 5.0f * R);
    touch_pad_analog(&lx, &ly, &rx, &ry);
    CHECK(lx > 20000 && ly < -20000, "far up-right: clamped to the ring, y negative is up (lx=%d ly=%d)", lx, ly);
    const double len = sqrt((double)lx * lx + (double)ly * ly);
    CHECK(len > 32000.0 && len < 33500.0, "the clamp keeps full deflection at unit length (%.0f)", len);
    CHECK(touch_pad_buttons() == 0, "a finger on a stick presses no button, wherever it drifts");
    touch_pad_finger_move(1, l->x - R, l->y + 3.0f * R);
    touch_pad_analog(&lx, &ly, &rx, &ry);
    CHECK(lx < 0 && ly > 0, "down-left reads negative x, positive y");

    /* Both sticks at once, and a button with a third finger. */
    const TouchControl* cross = find_label("Cross");
    touch_pad_finger_down(2, r->x, r->y);
    touch_pad_finger_move(2, r->x, r->y + R);
    touch_pad_finger_down(3, cross->x, cross->y);
    CHECK(touch_pad_analog(&lx, &ly, &rx, &ry) == 3, "both sticks held");
    CHECK(ry > 30000 && rx == 0, "right stick pushed down (ry=%d)", ry);
    CHECK(touch_pad_buttons() == TP_CROSS, "Cross still works with both sticks held");
    touch_pad_finger_up(1);
    CHECK(touch_pad_analog(&lx, &ly, &rx, &ry) == 2, "lifting a finger lets its stick go");

    /* L3 / R3 are buttons. */
    touch_pad_finger_up(2);
    touch_pad_finger_up(3);
    touch_pad_finger_down(4, find_label("L3")->x, find_label("L3")->y);
    CHECK(touch_pad_buttons() == TP_L3, "L3 presses L3");
    touch_pad_finger_up(4);

    /* Going back to digital while a stick is held: no button appears. */
    touch_pad_finger_down(5, l->x, l->y);
    touch_pad_set_analog_mode(false);
    CHECK(touch_pad_analog(&lx, &ly, &rx, &ry) == 0, "digital again: no stick");
    CHECK(touch_pad_buttons() == 0, "the finger that held a stick presses nothing after the mode change");
    touch_pad_finger_up(5);

    /* The left stick takes the D-pad's place; the D-pad is gone until digital again. */
    touch_pad_set_analog_mode(false);
    const TouchControl* d = find_label("D-pad");
    const float dx = d->x, dy = d->y, dw = d->w;
    touch_pad_set_analog_mode(true);
    CHECK(find_label("D-pad") == NULL, "analog mode has no D-pad");
    l = find_label("L");
    CHECK(l->x == dx && l->y == dy && l->w == dw, "the left stick sits where the D-pad was, same size");
    touch_pad_finger_down(6, dx + 0.3f * dw, dy);
    CHECK(touch_pad_buttons() == 0, "a finger there presses no D-pad direction");
    CHECK(touch_pad_analog(&lx, &ly, &rx, &ry) == 1 && lx > 0, "it pushes the left stick instead (lx=%d)", lx);
    touch_pad_finger_up(6);

    /* The Analog key is an interface key. */
    const TouchControl* a = find_label("Analog");
    (void)touch_pad_take_actions();
    touch_pad_finger_down(7, a->x, a->y);
    CHECK(touch_pad_take_actions() == TP_ACTION_ANALOG, "a tap on Analog asks for the next pad mode");
    CHECK(touch_pad_buttons() == 0, "and presses no button");
    touch_pad_finger_up(7);

    /* Hidden: the sticks answer nothing. */
    touch_pad_finger_down(8, l->x, l->y);
    touch_pad_set_visible(false);
    CHECK(touch_pad_analog(&lx, &ly, &rx, &ry) == 0, "a hidden pad reports no stick");
    touch_pad_set_visible(true);
}

/* Swap Cross / Circle for the touch pad: the keyboard and pad have their own flag. */
static void test_swap_cross_circle(void) {
    touch_pad_init();
    touch_pad_set_view(2000.0f, 900.0f, true);
    const TouchControl* cross = find_label("Cross");
    const TouchControl* circle = find_label("Circle");
    const TouchControl* sq = find_label("Square");
    TouchPadConfig cfg;
    touch_pad_config_default(&cfg);
    CHECK(!cfg.swap_cross_circle, "off by default");
    cfg.swap_cross_circle = true;
    touch_pad_set_config(&cfg);
    touch_pad_release_all();
    touch_pad_finger_down(1, cross->x, cross->y);
    CHECK(touch_pad_buttons() == TP_CIRCLE, "swapped: Cross sends Circle");
    touch_pad_release_all();
    touch_pad_finger_down(1, circle->x, circle->y);
    CHECK(touch_pad_buttons() == TP_CROSS, "swapped: Circle sends Cross");
    touch_pad_release_all();
    touch_pad_finger_down(1, sq->x, sq->y);
    CHECK(touch_pad_buttons() == TP_SQUARE, "swapped: Square is untouched");
    touch_pad_release_all();
    const float mx = (cross->x + circle->x) * 0.5f, my = (cross->y + circle->y) * 0.5f;
    touch_pad_finger_down(1, mx, my);
    CHECK(touch_pad_buttons() == (TP_CROSS | TP_CIRCLE), "swapped: the pair press is still both");
    touch_pad_release_all();
    cfg.swap_cross_circle = false;
    touch_pad_set_config(&cfg);
    touch_pad_finger_down(1, cross->x, cross->y);
    CHECK(touch_pad_buttons() == TP_CROSS, "turned off again: Cross is Cross");
    touch_pad_release_all();
}

static void test_target_size(void) {
    reset();
    const TouchControl* c;
    const int n = touch_pad_layout(&c);
    for (int i = 0; i < n; i++) {
        /* The span hit() accepts, through the centre, on the narrow axis. */
        float span;
        if (c[i].shape == TP_SHAPE_RECT) span = 1.1f * (c[i].w < c[i].h ? c[i].w : c[i].h);
        else if (c[i].shape == TP_SHAPE_DPAD) span = 0.5f * c[i].w;   /* one arm */
        else if (c[i].shape == TP_SHAPE_STICK) span = 1.15f * c[i].w;
        else span = 2.0f * (is_face(&c[i]) ? 0.75f : 0.6f) * c[i].w;
        CHECK(span >= 48.0f, "%s: %.0f dp to touch, Material asks 48", c[i].label, (double)span);
    }
}

static void test_scale_and_safe_area(void) {
    reset();
    const float d1 = find_label("D-pad")->w;
    TouchPadConfig cfg;
    touch_pad_config_default(&cfg);
    cfg.scale = 1.2f;
    touch_pad_set_config(&cfg);
    CHECK(find_label("D-pad")->w > d1 * 1.15f, "scale 1.2 grows the D-pad");
    const float k1 = find_label("Menu")->h;
    cfg.scale = 0.6f;
    touch_pad_set_config(&cfg);
    CHECK(find_label("Menu")->h == k1, "the interface keys keep their size whatever the scale");

    reset();
    const float x0 = find_label("D-pad")->x;
    touch_pad_set_safe_area(0.05f, 0, 0, 0);
    CHECK(find_label("D-pad")->x - 0.5f * find_label("D-pad")->w >= 0.05f * W,
          "a left cutout moves the D-pad clear of it");
    CHECK(find_label("D-pad")->x > x0, "the D-pad moved right");
    touch_pad_set_safe_area(0.9f, 0.9f, 0.9f, 0.9f);
    CHECK(touch_pad_layout(NULL) == 15, "absurd insets are clamped, the pad still lays out");
}

/* --- input ----------------------------------------------------------------- */

static void test_basic_input(void) {
    touch_pad_init();
    touch_pad_finger_down(1, 10, 10);
    CHECK(touch_pad_buttons() == 0, "nothing is pressed before a view exists");
    touch_pad_set_view(W, H, true);

    const TouchControl* cross = find_label("Cross");
    const TouchControl* circle = find_label("Circle");
    const TouchControl* start = find_label("Start");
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

    /* a finger lifted far from where it went down still releases */
    touch_pad_finger_down(2, cross->x, cross->y);
    touch_pad_finger_move(2, 0.5f * W, 0.5f * H);
    CHECK(touch_pad_buttons() == 0, "sliding off every control releases");
    touch_pad_finger_up(2);
    CHECK(touch_pad_finger_count() == 0, "the finger is gone");

    /* more fingers than slots: the extra one is ignored, nothing breaks */
    for (int i = 0; i < TOUCH_PAD_MAX_FINGERS + 1; i++) touch_pad_finger_down(100 + i, cross->x, cross->y);
    CHECK(touch_pad_finger_count() == TOUCH_PAD_MAX_FINGERS, "at most %d fingers tracked", TOUCH_PAD_MAX_FINGERS);
    touch_pad_finger_up(100 + TOUCH_PAD_MAX_FINGERS);   /* never tracked */
    CHECK(touch_pad_buttons() == TP_CROSS, "an untracked finger's lift changes nothing");
    touch_pad_release_all();
    CHECK(touch_pad_buttons() == 0 && touch_pad_finger_count() == 0, "release_all (cancel, background)");
}

static void test_dpad(void) {
    reset();
    const TouchControl* dpad = find_label("D-pad");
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

    /* captured: drifting far off the D-pad keeps steering it */
    touch_pad_finger_move(3, dpad->x + 3.0f * dpad->w, dpad->y);
    CHECK(touch_pad_buttons() == TP_RIGHT, "a D-pad thumb drifting right stays Right");
    touch_pad_finger_move(3, dpad->x, dpad->y - 1.5f * dpad->w);
    CHECK(touch_pad_buttons() == TP_UP, "a D-pad thumb drifting up stays Up, over the shoulders or not");
    touch_pad_finger_up(3);
    CHECK(touch_pad_buttons() == 0, "lifting releases the D-pad");

    /* a free finger sliding onto the D-pad steers it only while inside */
    const TouchControl* sel = find_label("Select");
    touch_pad_finger_down(4, 0.5f * W, 0.5f * H);
    touch_pad_finger_move(4, dpad->x + r, dpad->y);
    CHECK(touch_pad_buttons() == TP_RIGHT, "sliding onto the D-pad presses its direction");
    touch_pad_finger_move(4, sel->x, sel->y);
    CHECK(touch_pad_buttons() == TP_SELECT, "and slides on to Select without keeping Right");
    touch_pad_finger_up(4);
}

static void test_face_combos(void) {
    reset();
    const TouchControl* t = find_label("Triangle");
    const TouchControl* ci = find_label("Circle");
    const TouchControl* x = find_label("Cross");
    const TouchControl* sq = find_label("Square");
    struct { const TouchControl *a, *b; uint16_t want; const char* name; } pairs[] = {
        { x, ci, TP_CROSS | TP_CIRCLE, "Cross+Circle" },
        { x, sq, TP_CROSS | TP_SQUARE, "Cross+Square" },
        { t, ci, TP_TRIANGLE | TP_CIRCLE, "Triangle+Circle" },
        { t, sq, TP_TRIANGLE | TP_SQUARE, "Triangle+Square" },
    };
    for (unsigned i = 0; i < 4; i++) {
        touch_pad_finger_down(1, 0.5f * (pairs[i].a->x + pairs[i].b->x), 0.5f * (pairs[i].a->y + pairs[i].b->y));
        CHECK(touch_pad_buttons() == pairs[i].want, "a thumb between them presses %s (got %04x)",
              pairs[i].name, touch_pad_buttons());
        touch_pad_finger_up(1);
    }
    touch_pad_finger_down(1, x->x, t->y + 0.5f * (x->y - t->y));
    CHECK(touch_pad_buttons() == 0, "the middle of the diamond presses nothing");
    touch_pad_finger_up(1);
}

static void test_keys_and_hiding(void) {
    reset();
    const TouchControl* cross = find_label("Cross");
    const TouchControl* menu = find_label("Menu");
    const TouchControl* hide = find_label("Pad");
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
    touch_pad_finger_up(10);
    touch_pad_set_visible(true);
}

static void test_auto_hide(void) {
    reset();
    const TouchControl* cross = find_label("Cross");
    const TouchControl* menu = find_label("Menu");
    touch_pad_finger_down(1, cross->x, cross->y);
    touch_pad_note_gamepad();
    CHECK(touch_pad_auto_hidden() && !touch_pad_visible(), "a physical pad's input hides the touch pad");
    CHECK(touch_pad_buttons() == 0 && touch_pad_finger_count() == 0, "and lets go of what the thumbs held");
    (void)touch_pad_take_actions();

    touch_pad_finger_down(2, menu->x, menu->y);
    CHECK(!touch_pad_auto_hidden() && touch_pad_visible(), "touching the screen brings it back");
    CHECK(touch_pad_take_actions() == 0, "the touch that brings it back fires no key");
    touch_pad_finger_up(2);
    touch_pad_finger_down(3, cross->x, cross->y);
    touch_pad_note_gamepad();
    touch_pad_finger_down(4, cross->x, cross->y);
    CHECK(touch_pad_buttons() == 0, "the revealing touch presses nothing, even on Cross");
    touch_pad_finger_down(5, cross->x, cross->y);
    CHECK(touch_pad_buttons() == TP_CROSS, "the next touch plays");
    touch_pad_release_all();

    TouchPadConfig cfg;
    touch_pad_config_default(&cfg);
    cfg.hide_on_gamepad = false;
    touch_pad_set_config(&cfg);
    touch_pad_note_gamepad();
    CHECK(!touch_pad_auto_hidden() && touch_pad_visible(), "with the setting off a physical pad changes nothing");
}

static void test_haptics(void) {
    reset();
    const TouchControl* cross = find_label("Cross");
    const TouchControl* circle = find_label("Circle");
    (void)touch_pad_take_new_presses();
    touch_pad_finger_down(1, cross->x, cross->y);
    CHECK(touch_pad_take_new_presses() == TP_CROSS, "a new press is owed one tick");
    CHECK(touch_pad_take_new_presses() == 0, "not again while held");
    touch_pad_finger_down(2, circle->x, circle->y);
    CHECK(touch_pad_take_new_presses() == TP_CIRCLE, "a second button: a tick for it alone");
    touch_pad_finger_move(1, circle->x, circle->y);
    CHECK(touch_pad_take_new_presses() == 0, "sliding onto a button already held owes nothing");
    touch_pad_release_all();
    CHECK(touch_pad_take_new_presses() == 0, "a release owes nothing");
    touch_pad_finger_down(3, cross->x, cross->y);
    CHECK(touch_pad_take_new_presses() == TP_CROSS, "pressing again after a release ticks again");
    touch_pad_release_all();
}

/* --- settings file --------------------------------------------------------- */

static void test_config(void) {
    TouchPadConfig c;
    touch_pad_config_default(&c);
    CHECK(c.scale == 1.0f && c.opacity > 0.0f && c.opacity < 1.0f && c.haptics && c.hide_on_gamepad,
          "defaults: scale 1, translucent, vibration on, auto-hide on");

    int n = touch_pad_config_parse("# comment\r\n  scale = 1.25 \r\nopacity=0.8\r\n\r\nhaptics=off\r\n"
                                   "hide_on_gamepad = 0 # trailing\r\nfuture_key=7\r\n", &c);
    CHECK(n == 4, "four keys applied, got %d", n);   /* swap_cross_circle was not in the text */
    CHECK(c.scale == 1.25f && c.opacity == 0.8f && !c.haptics && !c.hide_on_gamepad,
          "CRLF, spaces, comments and unknown keys are handled");

    touch_pad_config_default(&c);
    n = touch_pad_config_parse("scale=big\nopacity=\nhaptics=maybe\nscale\n=1\n", &c);
    CHECK(n == 0 && c.scale == 1.0f && c.haptics, "values that do not parse are skipped, defaults kept");

    n = touch_pad_config_parse("scale=9\nopacity=-1\n", &c);
    CHECK(c.scale == TOUCH_PAD_SCALE_MAX && c.opacity == TOUCH_PAD_OPACITY_MIN, "out of range is clamped");
    n = touch_pad_config_parse("scale=0.1", &c);
    CHECK(c.scale == TOUCH_PAD_SCALE_MIN, "no newline at the end, clamped low");
    n = touch_pad_config_parse("scale=nan\n", &c);
    CHECK(c.scale == TOUCH_PAD_SCALE_MIN, "NaN is not a value");
    CHECK(touch_pad_config_parse(NULL, &c) == 0, "no text, no change");

    TouchPadConfig a = { 0.85f, 0.6f, false, true, true }, b;
    char buf[256];
    const int len = touch_pad_config_format(&a, buf, sizeof buf);
    CHECK(len > 0 && (size_t)len < sizeof buf, "the file text fits");
    touch_pad_config_default(&b);
    n = touch_pad_config_parse(buf, &b);
    CHECK(n == 5 && b.scale == 0.85f && b.opacity == 0.6f && !b.haptics && b.hide_on_gamepad && b.swap_cross_circle,
          "what is written reads back the same");

    TouchPadConfig wild = { 5.0f, 0.0f, true, true, false };
    touch_pad_set_config(&wild);
    CHECK(touch_pad_config()->scale == TOUCH_PAD_SCALE_MAX && touch_pad_config()->opacity == TOUCH_PAD_OPACITY_MIN,
          "set_config clamps too");
}

int main(void) {
    test_basic_input();
    test_dpad();
    test_face_combos();
    test_keys_and_hiding();
    test_auto_hide();
    test_haptics();
    test_config();
    test_swap_cross_circle();
    test_analog();
    test_target_size();
    test_scale_and_safe_area();
    test_layout_shapes();
    printf("touch_pad_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
