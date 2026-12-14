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
 * touch pad drawn over the gameplay shell, and the Android section of the
 * debug workspace's Host HW card. debug_ui.cpp calls these at two points; on
 * every other platform they are empty inline stubs.
 *
 * The pad's logic is touch_pad.c and its input comes through
 * android_host_process_event(); this file only draws it, tells it the view it
 * is drawn on, and hands back the taps meant for the interface. */

#include <stdbool.h>
#include "touch_pad.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __ANDROID__

/* Once per interface frame, in either shell. `active` is true while the
 * gameplay shell shows the game with no menu open: only then is the pad drawn
 * and fed to the machine. Returns the TP_ACTION_* taps since the last frame. */
int android_ui_frame(bool active);

/* The Android section, drawn inside the Host HW card. */
void android_ui_host_section(void);

#else

static inline int android_ui_frame(bool active) { (void)active; return 0; }
static inline void android_ui_host_section(void) {}

#endif

#ifdef __cplusplus
}
#endif

#endif /* ANDROID_UI_H */
