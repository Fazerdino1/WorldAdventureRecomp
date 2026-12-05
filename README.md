# WorldAdventureRecomp

Static recompilation of **Sonic Unleashed (Wii, PAL)** from PowerPC to native C++, with high-level emulation
of the Wii SDK (OS, GX graphics through OpenGL, AX audio, DVD/IOS, Wii Remote mapped to a controller).

The project contains **no game data**: you need your own copy of the game.

## Prerequisites

- Linux, g++ (C++20), make, Python 3
- SDL2, FreeType (menu font, found with `fc-match`), libpng and an OpenGL 4.3 driver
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

## Controls (Xbox, PlayStation, Keyboard & Mouse)

By default, input is presented to the game as a **Classic Controller**, which the Wii version supports natively: every action (boost, homing attack, Werehog climbing, dash...) has a real button and no motion is simulated.

### Gamepad (Xbox & PlayStation)

Both **Xbox** and **PlayStation** (DualShock 4 / DualSense / Sony VID `0x054C`) controllers are automatically detected, hot-swapping the matching HD controller UI texture pack (`textures/xbox/` or `textures/ps/`) when *HD Texture Pack* is enabled. You can also force a pack with `SWA_PAD_TYPE=ps` or `SWA_PAD_TYPE=xbox`.

- **Face & shoulder buttons**: A/B/X/Y (Cross/Circle/Square/Triangle) → a/b/x/y; LB/RB (L1/R1) → L/R; LT/RT (L2/R2) → ZL/ZR; Start (Options) → +; L3 → −; Guide (PS) → Home.
- **Werehog dash**: hold RT (R2) with the left stick tilted to dash as in the HD version (the Wii game expects a double-tap; RT synthesizes that tap).
- **Wii IR cursor**: the **Right Stick** (and **Mouse**) controls the Wii pointer cursor, with **R3** or **A** (or Left Click) to click. The cursor automatically hides when pressing the D-pad or Arrow keys, or after 5 seconds of inactivity.

### Keyboard & Mouse (AZERTY / QWERTY)

The game is also fully playable with **Keyboard & Mouse** in Classic Controller mode:

| Input | Action | Classic Controller |
|---|---|---|
| `Z/Q/S/D` or `W/A/S/D` | Move | Left stick |
| `I/J/K/L` | Camera | Right stick |
| `Arrow keys` | Menus | D-pad |
| `Mouse` | Wii IR cursor (`Left`: A, `Right`: B, `Middle`: X) | Pointer + a/b/x |
| `Space` | Jump / Confirm | a |
| `Left Ctrl` / `C` | Slide / Drift / Stomp / Cancel | b |
| `R` / `F` | Action / Punch | x / y |
| `Left Shift` | Boost (Day) / Sprint (Werehog) | ZL / ZR |
| `A` / `E` | Quick Step / Guard / Grab | L / R |
| `V` | Unleashed Mode | ZL + ZR |
| `Enter` / `Esc` | Pause | + |
| `Backspace` / `H` | Map / Home | − / Home |

### Emulated Wii Remote + Nunchuk (`SWA_NUNCHUK=1`)

With `SWA_NUNCHUK=1` the gamepad drives an emulated Wii Remote + Nunchuk instead, laid out like Sonic Unleashed HD (Xbox 360):

| Controller | In game | Wii input sent |
|---|---|---|
| Left stick | Move | Nunchuk stick |
| A | Jump | A |
| A again in the air | Homing attack (Sonic) / double jump (Werehog, detected from the night stage folder) | short Wii Remote shake / A |
| LT | Boost | Wii Remote shake |
| B | Slide, drift (while turning), stomp (in the air) | Nunchuk Z |
| LB / RB | Sonic: quick step left / right. Werehog: guard / grab | B + Nunchuk stick flicked left / right; Werehog: Z / B |
| X | Werehog punch (also homing / boost like on Wii) | Wii Remote shake |
| Y | Werehog punch (other arm) | Nunchuk shake |
| X + Y held | Werehog: climb a pole | Wii Remote and Nunchuk shaken in turn |
| RT | Sonic: B. Werehog: hold to dash (on all fours) | B / Nunchuk stick tapped twice |
| R3 | C | Nunchuk C |
| L3 | 1 | 1 |
| Start | Pause | + |
| D-pad | Menus | D-pad |
| View (hold) | Fast forward x4 | (none) |

Keyboard (Nunchuk mode): arrows/WASD move, Space jump, M shake Wii Remote, N shake Nunchuk, Z/LShift/C/V Wii buttons.

## Graphics Settings

Press **F1** (keyboard) or **L3 + R3** (gamepad) in game to open the Graphics Settings menu. Every setting
applies immediately and is saved to `swa_graphics.cfg`; an `SWA_<SETTING>` environment variable (for example
`SWA_EFB_SCALE=3`, `SWA_FOG=0`) forces a setting and locks it in the menu. The game receives no input while
the menu is open. (X) / P switches to a compact preview that keeps the game visible.
The menu is also reachable from the game's own Options menu: press Down on the last row (Rumble) to reach the
added *Graphics Settings* row, then (A). `SWA_OPTION_ENTRY="top,right"` moves that row (fractions of the image height).

- GX Fidelity: fog, lines & points, mipmaps (game levels, optionally generated), indirect textures, experimental face culling, near plane clipping
- HD: internal resolution 1x-6x, MSAA, anisotropic filtering, FXAA, HD texture packs, texture dumping
- Post-Processing: ambient occlusion (SSAO), bloom, radial blur, ACES tone mapping, exposure, gamma, saturation

HD texture packs: turn on *Dump Textures*, play, and the game's textures appear in `textures/dump/<hash>.png`.
Put an edited (any size) PNG with the same name in `textures/` and turn on *HD Texture Pack*.
Bundled **Xbox** (`textures/xbox/`) and **PlayStation** (`textures/ps/`) controller prompt packs are automatically loaded based on your connected controller.

## Performance & 60 FPS

The game runs at **60 FPS** by default (`SWA_FPS30=1` restores 30 FPS) with several engine and GPU optimizations:

- **Cutscene camera sync**: compensates the 60 Hz frame-scale multiplier in `CameraMotion::Update` so in-game cutscenes run at normal speed without 5–30s character pose stalls.
- **Dedicated GX thread & batching**: asynchronous FIFO decoding with direct GX→GL batching, cached XF/BP state, and clip-space triangle rejection.
- **Specialized TEV shaders**: 6 precompiled shader variants (fast-path 1-stage particles/effects, no-indirect, Early-Z opaque, scalarized TEV registers) plus a 4-VBO rotating streaming ring and 16-entry texture MRU cache.
- **Native SDK & CPU HLE**: `-O3 -march=native`, native HLE for Wii SDK memory/cache routines (`DC*`/`IC*`, `memcpy`/`memset`), and an 8-slot LRU open-file cache in the disc reader.

## Useful environment variables

- `SWA_PROFILE=1`: sampling profiler, writes `swa_profile.txt` (read it with `tools/prof_report.py`)
- `SWA_NAN_LOG=1`: logs NaN/inf values produced by floating-point code
- `SWA_SHOW_FPS=1`: prints the frame rate every second
- `SWA_GX_SYNC=1`: decodes GX commands on the game threads instead of the dedicated GX thread
- `SWA_CULL=1` / `2` (or `SWA_CULL_FLIP=1`): experimental face culling, also in the Graphics Settings menu
- `SWA_DASH_PROBE=1`: logs the Werehog dash state changes and what made the game brake it
- `SWA_DASH_TURN=4.5`: how fast (rad/s) steering turns the Werehog dash held on RT (the game brakes when the stick gets 15° ahead of the Werehog)
- `SWA_NUNCHUK=1`: gamepad drives an emulated Wii Remote + Nunchuk (shakes simulated) instead of a Classic Controller
- `SWA_PAD_TYPE=xbox|ps`: force the Xbox or PlayStation controller icon pack instead of auto-detection
- `SWA_FPS30=1`: keeps the original 30 FPS gameplay (by default the game is forced to 60 Hz / 60 FPS)
- `SWA_NO_NAN_GUARD=1`: disables the guards against non-finite physics values
- `SWA_TRACE_FUNCS=0x...` + `SWA_TRACE_LIVE=1|2|3`: traces the arguments of guest functions

## Status

See [etat.md](etat.md) (in French): 60 FPS gameplay, cutscene camera sync fix, Graphics Settings menu, Xbox/PlayStation controller auto-detection with HD UI packs, and full Keyboard + Mouse support. Ongoing work: rendering edge cases and performance polish.
