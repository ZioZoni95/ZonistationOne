# ZoniStation OS

The idea: a console-style image whose only program is the emulator. Power on, a boot splash, the
start screen, a game; quit the game and you are back at the start screen; quit that and the machine
powers off. No desktop, no login. The base is Linux (kernel, Mesa, SDL3) — a kernel of our own would
mean our own GPU drivers, and the PS2 and PS3 emulators this is meant to host (PCSX2, RPCS3) need
Vulkan on a modern x86-64 GPU, so Linux is not optional.

This directory is the first piece of that, and only the first. **There is no image yet.**

## What exists

| File | What it is |
|------|------------|
| `zsos-session` | POSIX `sh` supervisor: runs the emulator in a loop, reads its exit status, stops after repeated crashes, powers off through `ZSOS_POWEROFF_CMD`. |
| `test_session.sh` | Tests `zsos-session`'s state machine with a fake emulator (`sh os/test_session.sh`). |

The emulator side is `ZS1_SESSION=1` (`src/main.c`): a machine that ran and was quit exits with
status **10**, the start screen's own *Quit* exits **0**, a crash is anything else. Without the
variable the exit status is what it always was. Because there is no `system_reset()` yet, "back to
the start screen" is a **new process**, not a reset of the machine.

`zsos-session` passes its arguments to every run, so `zsos-session roms/bios.bin` restarts the same
BIOS each time; the image runs it without arguments, so the start screen is what comes back.

## Checked (2026-12-09, Linux container, no GPU)

- `sh os/test_session.sh`: 16 checks, 0 failed (exit-status sequences, crash limit, power-off
  command, arguments, environment).
- The real emulator under Xvfb with a PAL BIOS: quitting from the quick menu (Esc, Quit, Quit now)
  gave status 10 and the supervisor started it again; the start screen's quit gave 0 and ran the
  power-off command.
- OpenGL starts on an EGL context (SDL `offscreen` driver) after the GLEW fix in `src/main.c`.

## Not checked

- **KMSDRM**: the container has no `/dev/dri`. `SDL_VIDEODRIVER=kmsdrm` is only the default the
  script chooses when there is no X or Wayland session.
- A bootable image, a boot splash, audio on a real device, a pad on a console with no desktop, and
  everything on real hardware.
- PCSX2 and RPCS3 are not integrated. Both would be separate programs started by a launcher, which
  keeps their licences (PCSX2 GPL-3.0, RPCS3 GPL-2.0) apart from ours; confirm each licence before
  distributing anything.
- The quick menu still says *Quit now: ends the session* — true only without `ZS1_SESSION`.

## Next steps, in order

1. `system_reset()` and a disc swap in the machine, so "back to the start screen" does not need a
   new process (see CLAUDE.md, "The gameplay shell cannot change what is running").
2. An image recipe (Buildroot, or a trimmed Debian) that boots straight into `zsos-session`; the
   first test is a VM with a GPU passed through, since a software GL path is too slow to judge.
3. Pad-only navigation of the whole start screen on a machine with no keyboard (the shell is
   already driven by keyboard or pad; verify it on KMSDRM).
4. A launcher in the same start screen for PCSX2 and RPCS3, started as child processes.

BIOS and disc images are never shipped; whoever builds the image puts them in `roms/` and `games/`.
