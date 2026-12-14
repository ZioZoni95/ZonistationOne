/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
#ifndef ANDROID_HOST_H
#define ANDROID_HOST_H

/* The Android platform layer (src/android/android_host.c).
 *
 * Everything the app needs from Android and that the desktop builds do not have
 * is here, behind a handful of calls the host shell (main.c) and the interface
 * make at fixed points. On every other platform each call is an empty inline
 * stub, so the callers carry no #ifdef and the Linux and Windows builds compile
 * exactly what they compiled before.
 *
 *   storage   The whole emulator works in paths relative to the current
 *             directory (roms/, games/, logs/, savestates/, memcard*.mcd,
 *             zs1_*.txt, imgui.ini). android_host_init() moves the process into
 *             the app's external files directory and creates those folders, so
 *             none of that code changes. The bundled fonts are inside the APK,
 *             where fopen() cannot read them, and are copied out once.
 *   logcat    Every log line also goes to logcat, tag "ZoniStation", from the
 *             first line on (rxi_log callback, so before any ImGui sink exists).
 *   input     The Back key is the quick menu's Esc; finger events drive the
 *             touch pad (touch_pad.h), whose buttons are merged into the pad word.
 *             A physical controller or keyboard hides the pad; the window's
 *             safe area keeps it clear of the camera cutout and system bars; a
 *             new press ticks the vibration motor. Settings in zs1_touch.txt.
 *   files     The system file picker returns content:// URIs; they are copied
 *             into roms/ or games/ so the drive and the BIOS loader can fopen()
 *             them like any other file.
 *   env       There is no shell to put ZS1_* variables in front of the app, so
 *             zs1_env.txt in the working directory is read at start, one
 *             NAME=value per line ('#' starts a comment). ZS1_LOG_LEVEL,
 *             ZS1_FRAME_PROFILE, ZS1_VK_VALIDATE, ZS1_SCALE... all work as on
 *             the desktop.
 *   device    Model, Android release, SoC, thermal status and headroom, battery,
 *             for the Android debug panel. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <SDL3/SDL.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char  manufacturer[64];
    char  model[64];
    char  device[64];
    char  soc[96];              /* ro.soc.manufacturer + ro.soc.model, or ro.hardware */
    char  release[32];          /* Android version, e.g. "16" */
    char  build_id[64];
    int   sdk;                  /* API level */
    char  storage_dir[512];     /* where roms/, games/... live (the working directory) */
    bool  storage_external;     /* false: fell back to internal storage, not reachable over USB */
    int   thermal_status;       /* AThermalStatus 0..6, -1 unknown */
    float thermal_headroom;     /* 1.0 = throttling starts; < 0 unknown */
    int   battery_pct;          /* -1 unknown */
    int   battery_state;        /* SDL_PowerState */
    char  env_keys[256];        /* names set from zs1_env.txt, comma-separated; "" if none */
} AndroidHostInfo;

#ifdef __ANDROID__

/* First thing in main(), before the log or the window: working directory,
 * folders, bundled assets, logcat. False only when no writable directory exists. */
bool android_host_init(void);

/* Before the window is created: landscape, the hints SDL reads at creation. */
void android_host_window_hints(void);

/* Extra SDL_CreateWindow flags: fullscreen, so the system bars stay hidden. */
SDL_WindowFlags android_host_window_flags(void);

/* Every SDL event, before anything else sees it. Feeds the touch pad and turns
 * the Back key into Escape. */
void android_host_process_event(SDL_Event* ev);

/* The pad word (0 = pressed) with the touch pad's buttons merged in. */
uint16_t android_host_filter_pad(uint16_t word);

/* The four stick values about to go to the SIO (raw -32768..32767), with the
 * on-screen sticks laid over them: a stick under a finger overrides, the other
 * keeps what a physical pad said. */
void android_host_filter_analog(int16_t* lx, int16_t* ly, int16_t* rx, int16_t* ry);

/* A path the file picker returned. A content:// URI is copied into `dir`
 * (relative, e.g. "games") and `out` receives the new path: 1. Not a URI: 0,
 * `out` untouched, use the path as it is. The copy failed: -1, `out` holds the
 * reason. Blocks for the length of the copy. */
int android_host_import(const char* path, const char* dir, char* out, size_t out_size);

/* Refreshes the live fields (thermal, battery); rate-limited, cheap to call per frame. */
const AndroidHostInfo* android_host_info(void);

/* The touch pad's settings (touch_pad.h): read from zs1_touch.txt by
 * android_host_init(), written back by this call when the player changes them. */
bool android_host_save_touch_config(void);

/* One short tick from the phone's vibration motor, through the view's own
 * haptic feedback: it needs no permission and follows the system's touch
 * vibration setting, which is what a Pixel's own keys do. */
void android_host_haptic_tick(void);

/* The safe area (system bars, camera cutout) as fractions of the window on
 * each side: left, top, right, bottom. All 0 until the window reports one. */
void android_host_safe_area(float out[4]);

#else  /* not Android: nothing to do, and nothing compiled */

static inline bool android_host_init(void) { return true; }
static inline void android_host_window_hints(void) {}
static inline SDL_WindowFlags android_host_window_flags(void) { return 0; }
static inline void android_host_process_event(SDL_Event* ev) { (void)ev; }
static inline uint16_t android_host_filter_pad(uint16_t word) { return word; }
static inline void android_host_filter_analog(int16_t* lx, int16_t* ly, int16_t* rx, int16_t* ry) {
    (void)lx; (void)ly; (void)rx; (void)ry;
}
static inline int android_host_import(const char* path, const char* dir, char* out, size_t out_size) {
    (void)path; (void)dir; (void)out; (void)out_size; return 0;
}
static inline bool android_host_save_touch_config(void) { return false; }
static inline void android_host_haptic_tick(void) {}
static inline void android_host_safe_area(float out[4]) { out[0] = out[1] = out[2] = out[3] = 0.0f; }

#endif

#ifdef __cplusplus
}
#endif

#endif /* ANDROID_HOST_H */
