# Android

ZoniStation One builds as an Android app (`android/`, branch `feature/android-support`, started
2026-12-14). Target device for the first version: a **Pixel 10** (Tensor G5, Imagination PowerVR
DXT-48-1536, Vulkan 1.3). Linux and Windows are unchanged: everything Android-specific is in its own
module and compiles only into the app.

## State (2026-12-14)

- Written: the Android module (`src/android/`), the Gradle/CMake project (`android/`), three generic
  Vulkan robustness fixes the phone needs (below), a unit test for the touch pad; then, the same day,
  the touch pad's behaviour as phone emulators have it and the Pixel interface (both below).
- Checked: the desktop build after the change (`make`, no new warning from project sources; `make
  test` 18 of 18, `touch_pad_test` 348 checks); the desktop Vulkan backend still starts under the
  validation layer (llvmpipe, Xvfb, no VUID); the shader-to-header script against `xxd -i` (identical
  bytes); the `ZS1_NO_GL` paths of `main.c`, `renderer.c` and `debug_ui.cpp` compile; the three
  Android sources and `debug_ui.cpp` with `__ANDROID__` pass `-fsyntax-only -Wall -Wextra` against
  stub NDK/JNI headers. The touch interface was **looked at**, not just compiled: a scratch desktop
  build with the profile forced to touch and a Pixel-like safe area, under Xvfb, at a landscape
  (1212x540) and a portrait (540x1212) phone shape — start screen, quick menu pages, workspace. The
  desktop start screen was photographed afterwards and is unchanged.
- **Built** (2026-12-14): `./gradlew -Pzs1.sdl3.dir=<SDL 3.2.24> assembleDebug` gives a 5.3 MB
  arm64 debug APK with NDK r27c. NDK r27's `<android/thermal.h>` does not compile as C, so
  `android_host.c` declares the three thermal calls itself.
- **On a phone**: earlier debug APKs were run by the maintainer on a Pixel 10, held sideways, by hand: the
  app starts, the game and the touch pad work. The new debug interface (below) and the left stick on the
  D-pad's spot have only been seen in the desktop touch simulation.
- **Not checked yet**: performance figures, a pad over Bluetooth, the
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
- `debug_ui.cpp`: `android_ui_profile()` at the start of every interface frame (touch or not, the
  safe area, the default theme — below); `android_ui_frame()` once per interface frame (the touch pad
  is live only in the gameplay shell with the quick menu closed); `android_ui_host_section()` at the
  end of the Host HW card; `android_ui_touch_settings()` at the end of the quick menu's Controllers
  page; `android_host_import()` when the file picker returns a path.
- Inside the module only: `android_host_save_touch_config()`, `android_host_haptic_tick()` and
  `android_host_safe_area()`, called by `android_ui.cpp`.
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
  phone's debug interface, below). A pad connected over Bluetooth or USB works alongside it.
  It behaves the way phone emulators have settled on (`tests/touch_pad_test.c` checks every point):
  - a finger that lands on the D-pad **keeps it** while it drifts off the drawn circle, so a thumb
    rolling between directions never drops out; a finger that slides onto the D-pad from elsewhere
    picks it up too. The dead centre presses nothing; diagonals press two directions;
  - a touch **between two neighbouring face buttons presses both** (Cross+Square and the rest), the
    centre of the diamond presses none;
  - every control is at least **48 dp**, and nothing can be reached by one finger together with
    another control except neighbouring face buttons — checked on ten screen shapes, three sizes and
    three safe areas;
  - it stays **inside the safe area** (display cutout, gesture bar);
  - it **hides itself when a physical pad or keyboard is used**, and the touch that brings it back
    presses nothing;
  - a new press gives a short **vibration** (`View.performHapticFeedback`, the system's own setting
    applies).
  - in an analog mode the **left stick sits where the D-pad was** (the D-pad returns in digital); the right stick is between it and the face buttons.
  - the **Analog** key (top row, between Menu and Pad) cycles the pad's mode as F12 does and shows it:
    Digital, Analog (red), Stick (green). In an analog mode the pad also lays out **two sticks** and
    **L3/R3**: a finger that lands on a stick keeps it, the ring is full travel, the centre is a small dead
    zone. Digital mode has none of them. The stick values are laid over a physical controller's
    (`android_host_filter_analog()`), so both can be used.
  Size (0.6x-1.4x), opacity, vibration and auto-hide are in the quick menu, **Controllers** page, and
  also **Swap Cross / Circle** for the touch pad, and the same settings are the **Touch** tab of the
  workspace's Controller window; saved to `zs1_touch.txt` in the app folder (`scale=`, `opacity=`,
  `haptics=`, `hide_on_gamepad=`, `swap_cross_circle=`;
  a value out of range is clamped, an unknown line is ignored).
- **Back** is Esc: it opens and closes the quick menu.
- **Variables.** There is no shell to set `ZS1_*` in front of the app, so `zs1_env.txt` in the same
  folder is read at start, one `NAME=value` per line, `#` for comments. For example
  `ZS1_FRAME_PROFILE=1`, `ZS1_LOG_LEVEL=debug`, `ZS1_SCALE=2`, `ZS1_VK_VALIDATE=1` (the last needs
  the validation layer packaged into the APK, which the build does not do).
- **Logs.** Every line also goes to logcat with tag `ZoniStation` (`adb logcat -s ZoniStation`), from
  the first line on, and to `logs/` in the app folder.

## The Android debug section

The phone has its own debug interface (`draw_touch_debug()` in `src/debug_ui.cpp`, only on touch; the
desktop keeps the docked workspace). The **Debug** key opens it. It has a **Home of cards** (Pipeline,
Picture, Frame, Code, Memory, Audio, VRAM, This phone, Script, Logs with the live error and warning
counts, Controller) and **one panel per screen**: the bar on top has a back arrow, the title, a chip per
sub-panel (Code: Code / Registers / Breaks), Pause, Step while paused, and Game. The Back key goes from a
screen to the Home, then to the game. The panels are the workspace's own, placed full-size, so they keep
their inner controls.

The **This phone** screen ends with an Android section: device and Android version, SoC, the Vulkan device and driver,
**thermal status and headroom** (headroom 1.0 is where the platform starts throttling), battery, the
app folder, which variables `zs1_env.txt` set, and the touch pad's live state (fingers down, the
button word it adds). Throttling is the first thing to rule out before blaming a slow field on the
emulator: the same scene runs at a different clock once the SoC is hot.

## The Pixel interface

The same ImGui interface as the desktop, restyled for a phone through one hook,
`android_ui_profile()` (`include/android_ui.h`): it says whether the screen is touch, the safe area
as fractions of the window, and the default theme. Off Android it returns "not touch", no inset, no
theme, and every branch below is skipped — the desktop is drawn exactly as before.

- **Look**: Material 3 as a Pixel draws it. Two themes are added for every platform, **Pixel**
  (dark, the Android default) and **Pixel Light**; a theme already chosen in `zs1_theme.txt` is kept.
  On touch: tonal surfaces without outlines, pill buttons, 16 dp cards, 28 dp sheets, a pill
  indicator in the quick menu's list, 48 dp rows.
- **Fingers**: no hover (a tap selects and acts), the focus ring only after a key or pad press,
  drag-to-scroll with a fling on any list, larger touch padding, the HUD not woken by a pointer.
- **Start screen**: within the safe area, a smaller header with a **Refresh** pill (there is no F5),
  the chosen BIOS in the subtitle, no key footer; on a phone held upright the BIOS list goes on top
  and the discs under it.
- **Quick menu**: a sheet of 64% of the width (520-760 dp) within the safe area, no keycaps or F-key
  text, the touch pad settings on the Controllers page.
- **Debug**: a Home of cards and one panel per screen instead of the desktop's docked workspace (above).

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
- The on-screen sticks are fixed rings (no floating stick that appears under the thumb), only exist in the analog pad modes, and their dead zone and size are not adjustable yet (size follows the pad's).
- The debug screens reuse the desktop's panels, whose inner toolbars and tabs are not simplified for a
  phone yet.
- The touch pad's controls cannot be moved one by one; size and opacity apply to the whole pad.
- The Vulkan validation layer is not packaged.
- A `.cue` picked in the file picker is copied alone; its `.bin` is not.
