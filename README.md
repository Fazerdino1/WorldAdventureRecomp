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

| Controller | Wii action |
|---|---|
| A, X | Jump / homing attack in the air |
| B, RT | Boost |
| LB, LT | Z |
| RB | C |
| Y | 1 |
| R3 | Shake |
| Start | + |
| View (hold) | Fast forward x4 |

## Useful environment variables

- `SWA_PROFILE=1`: sampling profiler, writes `swa_profile.txt` (read it with `tools/prof_report.py`)
- `SWA_NAN_LOG=1`: logs NaN/inf values produced by floating-point code
- `SWA_NO_NAN_GUARD=1`: disables the guards against non-finite physics values
- `SWA_TRACE_FUNCS=0x...` + `SWA_TRACE_LIVE=1|2|3`: traces the arguments of guest functions

## Status

See [etat.md](etat.md) (in French): the game boots, the first level is playable and loading screens work.
Ongoing work: performance (60 FPS target) and rendering gaps.
