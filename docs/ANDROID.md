# Android

ZoniStation One builds as an Android app (`android/`, branch `feature/android-support`, started
2026-12-14). Target device for the first version: a **Pixel 10** (Tensor G5, Imagination PowerVR
DXT-48-1536, Vulkan 1.3). Linux and Windows are unchanged: everything Android-specific is in its own
module and compiles only into the app.

## State (2026-12-14)

- Written: the Android module (`src/android/`), the Gradle/CMake project (`android/`), three generic
  Vulkan robustness fixes the phone needs (below), a unit test for the touch pad.
- Checked: the desktop build after the change (`make`, no new warning from project sources; `make
  test` 12 of 12, `touch_pad_test` 24 checks); the desktop Vulkan backend still starts under the
  validation layer (llvmpipe, Xvfb, no VUID); the shader-to-header script against `xxd -i` (identical
  bytes); the `ZS1_NO_GL` paths of `main.c`, `renderer.c` and `debug_ui.cpp` compile.
- **Not checked yet**: the Android build itself (the Android SDK and NDK were not installed when this
  was written), the APK on a phone, performance, the touch pad by hand, a pad over Bluetooth, the
  file picker import, the background/foreground cycle.

## Layout

| Path | What |
|---|---|
| `src/android/android_host.c` | The platform layer: working directory, folders, bundled fonts, logcat, `zs1_env.txt`, Back key, file import, device/thermal/battery info. |
| `src/android/touch_pad.c` | The on-screen pad's logic: layout, multi-touch hit test, button word. Portable C, unit-tested on any host (`tests/touch_pad_test.c`). |
| `src/android/android_ui.cpp` | ImGui: draws the touch pad over the gameplay shell, and the Android section of the Host HW card. |
| `include/android_host.h`, `include/android_ui.h`, `include/touch_pad.h` | Their interfaces. On non-Android builds the host and UI calls are empty inline stubs. |
| `android/` | Gradle project: `app/build.gradle`, the manifest, `ZoniStationActivity.java`, resources, `app/jni/CMakeLists.txt` (native build), `app/jni/bin2h.cmake` (SPIR-V to C array, same bytes as `xxd -i`). |

The rest of the emulator calls the module at fixed points and nowhere else:

- `main.c`: `android_host_init()` right after `log_init()`; `android_host_window_hints()` and
  `android_host_window_flags()` at window creation; `android_host_process_event()` first in both
  event loops; `android_host_filter_pad()` around `controller_update()`.
- `debug_ui.cpp`: `android_ui_frame()` once per interface frame (the touch pad is live only in the
  gameplay shell with the quick menu closed); `android_ui_host_section()` at the end of the Host HW
  card; `android_host_import()` when the file picker returns a path.
- `ZS1_NO_GL` (set by the Android CMake build): no GLEW, no `renderer_gl.c`, no ImGui OpenGL backend;
  `renderer.c` reports OpenGL as "not compiled in" exactly as it reports Vulkan on a build without
  its headers, and `pick_backend()` returns Vulkan.

## Building

Requirements: JDK 17 or later, the Android SDK (platform 35, build tools), NDK **27.2.12479018**,
CMake 3.22.1 from the SDK, and the SDL3 source tree at the version the desktop uses:

```sh
git clone --depth 1 --branch release-3.2.24 https://github.com/libsdl-org/SDL.git third_party/SDL
cd android
./gradlew assembleDebug          # app/build/outputs/apk/debug/app-debug.apk
./gradlew installDebug           # straight onto a phone connected with USB debugging on
```

`-Pzs1.sdl3.dir=<path>` (or `ZS1_SDL3_DIR`) uses an SDL tree elsewhere. `-Pzs1.abis=arm64-v8a,x86_64`
adds the Android emulator's ABI. The native code is built optimised (`-O3`) in the debug APK too:
the emulator is an interpreter, and an unoptimised build cannot keep the machine's pace. The SPIR-V
is compiled with `glslangValidator` if the host has it, otherwise with the NDK's `glslc`.

`third_party/SDL/` and every Gradle output are gitignored. SDL's Java glue (`org.libsdl.app`) is
compiled from the same SDL tree as `libSDL3.so`; the two must match.

## Using it

- **Files.** The app works in its external files directory,
  `/storage/emulated/0/Android/data/io.github.ziozoni95.zonistation/files/` (visible from a computer
  over USB). On first start it creates `roms/`, `games/`, `logs/`, `savestates/`. Copy a BIOS into
  `roms/` and discs into `games/`, then pick them on the start screen. "Browse..." opens the system
  file picker; the chosen file is copied into `roms/` or `games/` (a disc takes a while). Pick the
  `.bin`, not a `.cue`: only the file picked is copied.
- **Touch pad.** Drawn over the game: D-pad, the four face buttons, L1/L2/R1/R2, Select, Start. Across
  the top: **Menu** (the quick menu, same as Esc), **Pad** (hide or show the pad), **Debug** (the
  debug workspace, opened on Host HW). A pad connected over Bluetooth or USB works alongside it.
- **Back** is Esc: it opens and closes the quick menu.
- **Variables.** There is no shell to set `ZS1_*` in front of the app, so `zs1_env.txt` in the same
  folder is read at start, one `NAME=value` per line, `#` for comments. For example
  `ZS1_FRAME_PROFILE=1`, `ZS1_LOG_LEVEL=debug`, `ZS1_SCALE=2`, `ZS1_VK_VALIDATE=1` (the last needs
  the validation layer packaged into the APK, which the build does not do).
- **Logs.** Every line also goes to logcat with tag `ZoniStation` (`adb logcat -s ZoniStation`), from
  the first line on, and to `logs/` in the app folder.

## The Android debug section

The debug workspace runs on the phone as on a desktop; the **Debug** key opens it on **Host HW**, whose
card ends with an Android section: device and Android version, SoC, the Vulkan device and driver,
**thermal status and headroom** (headroom 1.0 is where the platform starts throttling), battery, the
app folder, which variables `zs1_env.txt` set, and the touch pad's live state (fingers down, the
button word it adds). Throttling is the first thing to rule out before blaming a slow field on the
emulator: the same scene runs at a different clock once the SoC is hot. The workspace's Gameplay
button returns to the game.

## Vulkan changes made for the phone (generic, desktop unaffected)

- **Swapchain transform**: the identity whenever offered, instead of `currentTransform`. A phone is
  natively portrait; held sideways its surface reports a 90-degree transform, and passing that
  through promised a rotation nothing performs — the picture would have come out on its side. The
  compositor now rotates. On a desktop `currentTransform` is already the identity.
- **`VK_SUBOPTIMAL_KHR` caused only by that rotation** no longer rebuilds the swapchain
  (`vk_swapchain_needs_rebuild()`): Android reports it on every present in that case, and the old
  rebuild-and-skip would have dropped every frame.
- **Composite alpha**: the first mode the surface supports (opaque, inherit, pre-, post-multiplied).
  Android surfaces commonly offer only inherit.
- **Surface loss** (`vk_swapchain_recover()`): Android destroys the window's native surface when the
  app leaves the screen. A failed rebuild now recreates the `VkSurfaceKHR` from the window, and a
  missing swapchain skips frames until one can be made instead of acquiring from a null handle.

## Known limits of the first version

- Vulkan only. Published tests of the Pixel 10 report Vulkan performance well below OpenGL ES on its
  driver (late 2025; Google shipped a newer driver with Android 16 QPR3). If the phone cannot hold
  the field rate, an OpenGL ES backend is the next decision — to be taken on measurements
  (`ZS1_FRAME_PROFILE=1`, the thermal line), not before.
- No analog stick on the touch pad: digital pad only (a Bluetooth pad gives the sticks).
- The debug workspace is the desktop layout, scaled by the display density; it works with a finger
  but was not redesigned for a phone.
- The Vulkan validation layer is not packaged.
- A `.cue` picked in the file picker is copied alone; its `.bin` is not.
