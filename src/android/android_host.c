/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
/* The Android platform layer. See include/android_host.h for what it covers and
 * why each piece is here rather than in the code it serves. Built only into the
 * Android app (android/app/jni/CMakeLists.txt); the desktop Makefile never sees
 * this file. */
#define _POSIX_C_SOURCE 200112L

#include "android_host.h"
#include "touch_pad.h"
#include "platform.h"
#include "rxi_log.h"
#include "log.h"

#include <android/log.h>
/* <android/thermal.h> in NDK r27 does not compile as C (it names its enum and
 * struct without their tags), so the three calls used here are declared from
 * the NDK's own documented signatures (libandroid, API 30/30/31). */
typedef struct AThermalManager AThermalManager;
AThermalManager* AThermal_acquireManager(void);
int AThermal_getCurrentThermalStatus(AThermalManager* manager);
float AThermal_getThermalHeadroom(AThermalManager* manager, int forecastSeconds);
#include <sys/system_properties.h>
#include <jni.h>

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LOGCAT_TAG "ZoniStation"

static AndroidHostInfo s_info;
static AThermalManager* s_thermal;
static uint64_t s_next_sample_ms;
static float s_safe[4];

/* --- logcat ---------------------------------------------------------------- */

/* Every line the emulator logs passes through rxi_log_log() (log.c's
 * dispatch_line), sinks or no sinks, so a callback there sees the startup lines
 * too — the ones that explain a failed Vulkan bring-up, which is the case logcat
 * exists for. The level gate has already run in log_print(). */
static void logcat_callback(rxi_log_Event* ev) {
    static const int prio[] = {
        ANDROID_LOG_VERBOSE, ANDROID_LOG_DEBUG, ANDROID_LOG_INFO,
        ANDROID_LOG_WARN, ANDROID_LOG_ERROR, ANDROID_LOG_FATAL
    };
    char line[1024];
    vsnprintf(line, sizeof(line), ev->fmt, ev->ap);
    int lv = (ev->level >= 0 && ev->level <= RXI_LOG_FATAL) ? ev->level : RXI_LOG_INFO;
    __android_log_write(prio[lv], LOGCAT_TAG, line);
}

/* --- storage --------------------------------------------------------------- */

/* The fonts the interface loads from assets/fonts/ (debug_ui.cpp). They are APK
 * assets on Android, readable through SDL_IOFromFile but not through the
 * fopen() ImGui uses, so they are copied into the working directory. Add a file
 * here when one is added to assets/fonts/. */
static const char* const k_bundled[] = {
    "fonts/Inter-Regular.otf",
    "fonts/Inter-SemiBold.otf",
    "fonts/JetBrainsMono-Regular.ttf",
    "fonts/LICENSE-Inter.txt",
    "fonts/LICENSE-JetBrainsMono.txt",
};

/* Streams `src` (anything SDL_IOFromFile opens: an APK asset, a content:// URI,
 * a path) to `dst` through a temporary file and a rename, so an interrupted copy
 * never leaves a short file under the real name. Skipped when `dst` already has
 * the source's size. */
static bool copy_stream(const char* src, const char* dst, char* err, size_t err_n) {
    SDL_IOStream* in = SDL_IOFromFile(src, "rb");
    if (!in) {
        snprintf(err, err_n, "cannot open %s: %s", src, SDL_GetError());
        return false;
    }
    const Sint64 size = SDL_GetIOSize(in);
    FILE* old = fopen(dst, "rb");
    if (old) {
        fseek(old, 0, SEEK_END);
        long have = ftell(old);
        fclose(old);
        if (size >= 0 && (Sint64)have == size) {
            SDL_CloseIO(in);
            return true;
        }
    }
    char tmp[1100];
    snprintf(tmp, sizeof(tmp), "%s.part", dst);
    FILE* out = fopen(tmp, "wb");
    if (!out) {
        snprintf(err, err_n, "cannot write %s: %s", tmp, strerror(errno));
        SDL_CloseIO(in);
        return false;
    }
    static unsigned char buf[1 << 20];
    bool ok = true;
    for (;;) {
        size_t got = SDL_ReadIO(in, buf, sizeof(buf));
        if (got == 0) {
            if (SDL_GetIOStatus(in) != SDL_IO_STATUS_EOF) {
                snprintf(err, err_n, "read failed: %s", SDL_GetError());
                ok = false;
            }
            break;
        }
        if (fwrite(buf, 1, got, out) != got) {
            snprintf(err, err_n, "write failed: %s", strerror(errno));
            ok = false;
            break;
        }
    }
    SDL_CloseIO(in);
    if (fclose(out) != 0 && ok) {
        snprintf(err, err_n, "write failed: %s", strerror(errno));
        ok = false;
    }
    if (ok && !zs_rename_replace(tmp, dst)) {
        snprintf(err, err_n, "cannot rename %s", tmp);
        ok = false;
    }
    if (!ok) remove(tmp);
    return ok;
}

static void read_prop(const char* name, char* out, size_t n) {
    char v[PROP_VALUE_MAX] = "";
    __system_property_get(name, v);
    snprintf(out, n, "%s", v);
}

static void read_static_info(void) {
    read_prop("ro.product.manufacturer", s_info.manufacturer, sizeof(s_info.manufacturer));
    read_prop("ro.product.model",        s_info.model,        sizeof(s_info.model));
    read_prop("ro.product.device",       s_info.device,       sizeof(s_info.device));
    read_prop("ro.build.version.release", s_info.release,     sizeof(s_info.release));
    read_prop("ro.build.id",             s_info.build_id,     sizeof(s_info.build_id));
    char sdk[16];
    read_prop("ro.build.version.sdk", sdk, sizeof(sdk));
    s_info.sdk = atoi(sdk);
    char soc_mf[48], soc_model[48];
    read_prop("ro.soc.manufacturer", soc_mf, sizeof(soc_mf));
    read_prop("ro.soc.model",        soc_model, sizeof(soc_model));
    if (soc_model[0]) snprintf(s_info.soc, sizeof(s_info.soc), "%s %s", soc_mf, soc_model);
    else              read_prop("ro.hardware", s_info.soc, sizeof(s_info.soc));
}

/* zs1_env.txt: NAME=value lines applied with setenv() before anything reads
 * them. Blank lines and '#' comments are skipped; surrounding spaces trimmed. */
static void load_env_file(void) {
    FILE* f = fopen("zs1_env.txt", "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\0' || *p == '\n' || *p == '\r') continue;
        char* eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char* val = eq + 1;
        for (char* e = eq - 1; e >= p && (*e == ' ' || *e == '\t'); e--) *e = '\0';
        while (*val == ' ' || *val == '\t') val++;
        size_t vl = strlen(val);
        while (vl && (val[vl - 1] == '\n' || val[vl - 1] == '\r' || val[vl - 1] == ' ')) val[--vl] = '\0';
        if (!*p) continue;
        zs_setenv(p, val, 1);
        size_t kl = strlen(s_info.env_keys);
        snprintf(s_info.env_keys + kl, sizeof(s_info.env_keys) - kl, "%s%s", kl ? ", " : "", p);
    }
    fclose(f);
}

/* --- touch pad settings ---------------------------------------------------- */

static void load_touch_config(void) {
    TouchPadConfig cfg;
    touch_pad_config_default(&cfg);
    FILE* f = fopen(TOUCH_PAD_CONFIG_FILE, "rb");
    if (f) {
        char text[1024];
        const size_t n = fread(text, 1, sizeof(text) - 1, f);
        text[n] = '\0';
        fclose(f);
        (void)touch_pad_config_parse(text, &cfg);
    }
    touch_pad_set_config(&cfg);
}

bool android_host_save_touch_config(void) {
    char text[512];
    const int n = touch_pad_config_format(touch_pad_config(), text, sizeof(text));
    if (n <= 0 || (size_t)n >= sizeof(text)) return false;
    /* Temp file and rename, like every other settings file here: a write cut
     * short by the app being killed must not leave half a file. */
    static const char tmp[] = TOUCH_PAD_CONFIG_FILE ".tmp";
    FILE* f = fopen(tmp, "wb");
    if (!f) return false;
    const bool ok = fwrite(text, 1, (size_t)n, f) == (size_t)n;
    if (fclose(f) != 0 || !ok) return false;
    return zs_rename_replace(tmp, TOUCH_PAD_CONFIG_FILE) == 0;
}

/* --- haptics ----------------------------------------------------------------- */

void android_host_haptic_tick(void) {
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    jobject activity = (jobject)SDL_GetAndroidActivity();
    if (!env || !activity) return;
    jclass cls = (*env)->GetObjectClass(env, activity);
    jmethodID mid = cls ? (*env)->GetStaticMethodID(env, cls, "hapticTick", "()V") : NULL;
    if (mid) (*env)->CallStaticVoidMethod(env, cls, mid);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (cls) (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, activity);
}

/* --- safe area ----------------------------------------------------------------- */

static void update_safe_area(SDL_Window* win) {
    int w = 0, h = 0;
    SDL_Rect r;
    if (!win || !SDL_GetWindowSize(win, &w, &h) || w <= 0 || h <= 0 ||
        !SDL_GetWindowSafeArea(win, &r)) return;
    s_safe[0] = (float)r.x / (float)w;
    s_safe[1] = (float)r.y / (float)h;
    s_safe[2] = (float)(w - r.x - r.w) / (float)w;
    s_safe[3] = (float)(h - r.y - r.h) / (float)h;
    touch_pad_set_safe_area(s_safe[0], s_safe[1], s_safe[2], s_safe[3]);
}

void android_host_safe_area(float out[4]) {
    memcpy(out, s_safe, sizeof(s_safe));
}

bool android_host_init(void) {
    rxi_log_add_callback(logcat_callback, NULL, RXI_LOG_TRACE);
    memset(&s_info, 0, sizeof(s_info));
    s_info.thermal_status   = -1;
    s_info.thermal_headroom = -1.0f;
    s_info.battery_pct      = -1;
    read_static_info();

    /* The app's external files directory (/storage/emulated/0/Android/data/<id>/files):
     * private to the app, needs no permission, and reachable from a computer
     * over USB, which is how BIOS images and discs get there. Internal storage
     * is the fallback when the external volume is not mounted; it works but
     * cannot be filled from outside except through the file picker. */
    const char* dir = NULL;
    if (SDL_GetAndroidExternalStorageState() & SDL_ANDROID_EXTERNAL_STORAGE_WRITE)
        dir = SDL_GetAndroidExternalStoragePath();
    s_info.storage_external = dir != NULL;
    if (!dir) dir = SDL_GetAndroidInternalStoragePath();
    if (!dir || chdir(dir) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, LOGCAT_TAG, "No writable directory (%s): %s",
                            dir ? dir : "none", SDL_GetError());
        return false;
    }
    snprintf(s_info.storage_dir, sizeof(s_info.storage_dir), "%s", dir);

    static const char* const folders[] = { "roms", "games", "logs", "savestates", "assets", "assets/fonts" };
    for (size_t i = 0; i < sizeof(folders) / sizeof(folders[0]); i++) zs_mkdir(folders[i]);

    for (size_t i = 0; i < sizeof(k_bundled) / sizeof(k_bundled[0]); i++) {
        char dst[256], err[256];
        snprintf(dst, sizeof(dst), "assets/%s", k_bundled[i]);
        if (!copy_stream(k_bundled[i], dst, err, sizeof(err)))
            __android_log_print(ANDROID_LOG_WARN, LOGCAT_TAG, "Bundled asset not copied: %s", err);
    }

    load_env_file();
    s_thermal = AThermal_acquireManager();
    touch_pad_init();
    load_touch_config();

    /* No sink is registered yet (debug_ui_init() comes later in main), so these
     * lines wait in the log's early backlog and reach the interface too. */
    LOG_SYSTEM_INFO("[ANDROID] %s %s (%s), Android %s (API %d), SoC %s",
                    s_info.manufacturer, s_info.model, s_info.device,
                    s_info.release, s_info.sdk, s_info.soc[0] ? s_info.soc : "?");
    LOG_SYSTEM_INFO("[ANDROID] Working directory: %s%s", s_info.storage_dir,
                    s_info.storage_external ? "" : " (internal: not reachable over USB)");
    if (s_info.env_keys[0])
        LOG_SYSTEM_INFO("[ANDROID] zs1_env.txt set: %s", s_info.env_keys);
    return true;
}

void android_host_window_hints(void) {
    /* Landscape either way up; the pad and the 4:3 picture are laid out for it. */
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    /* Back arrives as a key instead of finishing the activity: it is the quick
     * menu's Esc (android_host_process_event). */
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
}

SDL_WindowFlags android_host_window_flags(void) {
    /* Immersive: the navigation and status bars give the picture back, and a
     * swipe from the edge still brings them in. */
    return SDL_WINDOW_FULLSCREEN;
}

/* --- input ----------------------------------------------------------------- */

void android_host_process_event(SDL_Event* ev) {
    switch (ev->type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            /* Rewritten, not duplicated: every consumer downstream (main.c's
             * Escape handling, ImGui, the quick menu) already knows Escape. */
            if (ev->key.key == SDLK_AC_BACK) {
                ev->key.key      = SDLK_ESCAPE;
                ev->key.scancode = SDL_SCANCODE_ESCAPE;
            } else if (ev->type == SDL_EVENT_KEY_DOWN && !ev->key.repeat) {
                touch_pad_note_gamepad();   /* a physical keyboard is a physical pad */
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            touch_pad_note_gamepad();
            break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            /* A stick or trigger pushed well past rest, not drift or noise. */
            if (ev->gaxis.value > 16000 || ev->gaxis.value < -16000) touch_pad_note_gamepad();
            break;
        case SDL_EVENT_WINDOW_SHOWN:
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_SAFE_AREA_CHANGED:
            update_safe_area(SDL_GetWindowFromEvent(ev));
            break;
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED: {
            float w, h;
            touch_pad_get_view(&w, &h);
            const uint64_t id = (uint64_t)ev->tfinger.fingerID;
            const float x = ev->tfinger.x * w, y = ev->tfinger.y * h;
            if (ev->type == SDL_EVENT_FINGER_DOWN)        touch_pad_finger_down(id, x, y);
            else if (ev->type == SDL_EVENT_FINGER_MOTION) touch_pad_finger_move(id, x, y);
            else                                          touch_pad_finger_up(id);
            break;
        }
        case SDL_EVENT_WILL_ENTER_BACKGROUND:
            /* A finger down when the app leaves must not stay pressed. */
            touch_pad_release_all();
            break;
        default:
            break;
    }
}

uint16_t android_host_filter_pad(uint16_t word) {
    return (uint16_t)(word & (uint16_t)~touch_pad_buttons());
}

void android_host_filter_analog(int16_t* lx, int16_t* ly, int16_t* rx, int16_t* ry) {
    (void)touch_pad_analog(lx, ly, rx, ry);
}

/* --- files ----------------------------------------------------------------- */

/* The name the user sees for a content:// URI. The URI's own text often holds
 * none (the Downloads provider hands out "msf:1234"), so the activity asks the
 * ContentResolver for OpenableColumns.DISPLAY_NAME (ZoniStationActivity.java).
 * Looked up through the activity's class: FindClass from a native thread only
 * sees the system class loader. */
static bool display_name_of(const char* uri, char* out, size_t n) {
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    jobject activity = (jobject)SDL_GetAndroidActivity();
    if (!env || !activity) return false;
    bool ok = false;
    jclass cls = (*env)->GetObjectClass(env, activity);
    jmethodID mid = cls ? (*env)->GetStaticMethodID(env, cls, "displayNameOf",
                                                    "(Ljava/lang/String;)Ljava/lang/String;") : NULL;
    if (mid) {
        jstring juri = (*env)->NewStringUTF(env, uri);
        jstring jname = (jstring)(*env)->CallStaticObjectMethod(env, cls, mid, juri);
        if (!(*env)->ExceptionCheck(env) && jname) {
            const char* s = (*env)->GetStringUTFChars(env, jname, NULL);
            if (s && *s) { snprintf(out, n, "%s", s); ok = true; }
            if (s) (*env)->ReleaseStringUTFChars(env, jname, s);
        }
        if (jname) (*env)->DeleteLocalRef(env, jname);
        (*env)->DeleteLocalRef(env, juri);
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (cls) (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, activity);
    return ok;
}

int android_host_import(const char* path, const char* dir, char* out, size_t out_size) {
    if (!path || strncmp(path, "content://", 10) != 0) return 0;

    char name[256];
    if (!display_name_of(path, name, sizeof(name))) {
        /* No name to be had: the last segment of the URI, made safe. */
        const char* seg = strrchr(path, '/');
        snprintf(name, sizeof(name), "%s", seg ? seg + 1 : "imported.bin");
    }
    for (char* p = name; *p; p++)
        if (*p == '/' || *p == '\\' || *p == ':') *p = '_';

    char dst[1024], err[512];
    snprintf(dst, sizeof(dst), "%s/%s", dir, name);
    LOG_SYSTEM_INFO("[ANDROID] Importing %s -> %s", path, dst);
    const uint64_t t0 = SDL_GetTicks();
    if (!copy_stream(path, dst, err, sizeof(err))) {
        LOG_SYSTEM_ERROR("[ANDROID] Import failed: %s", err);
        snprintf(out, out_size, "%s", err);
        return -1;
    }
    LOG_SYSTEM_INFO("[ANDROID] Imported %s in %.1f s", dst, (double)(SDL_GetTicks() - t0) / 1000.0);
    /* A .cue names its .bin by a relative path, and only the .cue came across. */
    size_t nl = strlen(name);
    if (nl > 4 && SDL_strcasecmp(name + nl - 4, ".cue") == 0)
        LOG_SYSTEM_WARN("[ANDROID] %s is a cue sheet: import the .bin it names too, or pick the .bin", name);
    snprintf(out, out_size, "%s", dst);
    return 1;
}

/* --- device ---------------------------------------------------------------- */

const AndroidHostInfo* android_host_info(void) {
    /* Twice a second at most: the thermal service asks callers not to poll
     * headroom faster than once a second, and the panel only needs a glance. */
    const uint64_t now = SDL_GetTicks();
    if (now >= s_next_sample_ms) {
        s_next_sample_ms = now + 1000;
        if (s_thermal) {
            s_info.thermal_status = (int)AThermal_getCurrentThermalStatus(s_thermal);
            float hr = AThermal_getThermalHeadroom(s_thermal, 0);
            s_info.thermal_headroom = isnan(hr) ? -1.0f : hr;
        }
        int pct = -1;
        s_info.battery_state = (int)SDL_GetPowerInfo(NULL, &pct);
        s_info.battery_pct   = pct;
    }
    return &s_info;
}
