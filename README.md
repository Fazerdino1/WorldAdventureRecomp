# WorldAdventureRecomp

Static recompilation of **Sonic Unleashed (Wii, PAL)** from PowerPC to native C++, with high-level emulation
of the Wii SDK (OS, GX graphics through OpenGL, AX audio, DVD/IOS, Wii Remote mapped to a controller).

The project contains **no game data**: you need your own copy of the game.

## Prerequisites

- Linux, g++ (C++20), make, Python 3
- SDL3 and an OpenGL driver
- [nodtool](https://github.com/encounter/nod) to extract the disc image

## Build

1. Extract your disc image into `extracted/DATA` (it must contain `sys/main.dol`, `files/moduleA.rso`, `files/ProjectSWA_R.sel`):
   ```bash
   nodtool extract "Sonic Unleashed (Europe).rvz" extracted
   ```
2. Generate the C++ code from the executable and the module:
   ```bash
   python3 tools/ppc_lifter.py
   python3 tools/rso_lifter.py
   ```
3. Build and run the tests:
   ```bash
   make -j$(nproc)
   make test
   ```
4. Run:
   ```bash
   ./build/swa_recomp extracted/DATA
   ```

## Controls (Xbox controller)

Laid out like Sonic Unleashed HD (Xbox 360), translated to the Wii Remote + Nunchuk controls:

| Controller | In game | Wii input sent |
|---|---|---|
| Left stick | Move | Nunchuk stick |
| A | Jump | A |
| A again in the air | Homing attack (Sonic) / double jump (Werehog, detected from its stage HUD) | short Wii Remote shake / A |
| LT | Boost | Wii Remote shake |
| B | Slide, drift (while turning), stomp (in the air) | Nunchuk Z |
| LB / RB | Sonic: quick step left / right. Werehog: guard / grab | B + Nunchuk stick flicked left / right; Werehog: Z / B |
| X | Werehog punch (also homing / boost like on Wii) | Wii Remote shake |
| Y | Werehog punch (other arm) | Nunchuk shake |
| RT | Sonic: B. Werehog: hold to dash (on all fours) | B / Nunchuk stick tapped twice |
| R3 | C | Nunchuk C |
| L3 | 1 | 1 |
| Start | Pause | + |
| D-pad | Menus | D-pad |
| View (hold) | Fast forward x4 | (none) |

Keyboard: arrows/WASD move, Space jump, M shake Wii Remote, N shake Nunchuk, Z/LShift/C/V Wii buttons.

## Useful environment variables

- `SWA_PROFILE=1`: sampling profiler, writes `swa_profile.txt` (read it with `tools/prof_report.py`)
- `SWA_NAN_LOG=1`: logs NaN/inf values produced by floating-point code
- `SWA_SHOW_FPS=1`: prints the frame rate every second
- `SWA_GX_SYNC=1`: decodes GX commands on the game threads instead of the dedicated GX thread
- `SWA_CULL=1` (+ `SWA_CULL_FLIP=1`): experimental back-face culling (rendering diagnosis)
- `SWA_FPS30=1`: keeps the original 30 FPS gameplay (by default the game is forced to 60 Hz / 60 FPS)
- `SWA_NO_NAN_GUARD=1`: disables the guards against non-finite physics values
- `SWA_TRACE_FUNCS=0x...` + `SWA_TRACE_LIVE=1|2|3`: traces the arguments of guest functions

## Status

See [etat.md](etat.md) (in French): the game boots, the first level is playable and loading screens work.
Ongoing work: performance (60 FPS target) and rendering gaps.
