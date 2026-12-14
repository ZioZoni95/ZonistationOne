/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
#ifndef ANDROID_UI_H
#define ANDROID_UI_H

/* The Android build's part of the interface (src/android/android_ui.cpp): the
 * touch pad drawn over the gameplay shell, its settings, the Android section of
 * the debug workspace's Host HW card, and the UI profile that tells the
 * interface it is on a touch screen. debug_ui.cpp calls these at fixed points;
 * on every other platform they are empty inline stubs and the profile is the
 * desktop's.
 *
 * The pad's logic is touch_pad.c and its input comes through
 * android_host_process_event(); this file only draws it, tells it the view it
 * is drawn on, and hands back the taps meant for the interface. */

#include <stdbool.h>
#include "touch_pad.h"

#ifdef __cplusplus
extern "C" {
#endif

/* How the interface should be built on this device. The desktop's profile is
 * all zeros: mouse and keyboard, its own theme, no insets. With `touch` the
 * interface follows Material 3 as a Pixel draws it (debug_ui.cpp): tonal
 * surfaces without outlines, fully rounded buttons, 48 dp targets, lists that
 * scroll by dragging, no keyboard hints, and one workspace panel at a time. */
typedef struct {
    bool        touch;            /* a touch screen is the main input */
    float       safe[4];          /* safe area, fractions of the window: left, top, right, bottom */
    const char* default_theme;    /* used when no theme was chosen yet; NULL = the interface's own */
} UiProfile;

#ifdef __ANDROID__

void android_ui_profile(UiProfile* out);

/* The touch pad's settings (size, opacity, vibration, hiding for a physical
 * pad), drawn inside the quick menu's Controllers pane; saved on change. */
void android_ui_touch_settings(void);

/* Once per interface frame, in either shell. `active` is true while the
 * gameplay shell shows the game with no menu open: only then is the pad drawn
 * and fed to the machine. Returns the TP_ACTION_* taps since the last frame. */
int android_ui_frame(bool active);

/* The Android section, drawn inside the Host HW card. */
void android_ui_host_section(void);

#else

static inline void android_ui_profile(UiProfile* out) {
    out->touch = false;
    out->safe[0] = out->safe[1] = out->safe[2] = out->safe[3] = 0.0f;
    out->default_theme = 0;
}
static inline void android_ui_touch_settings(void) {}
static inline int android_ui_frame(bool active) { (void)active; return 0; }
static inline void android_ui_host_section(void) {}

#endif

#ifdef __cplusplus
}
#endif

#endif /* ANDROID_UI_H */
