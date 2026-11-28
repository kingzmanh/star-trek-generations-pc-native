# Star Trek Generations – PC Native

A native port of *Star Trek Generations* (MicroProse, 1997) for modern Windows.
The game's own code (`sgens.exe`, MSVC 4.2 + MFC 4.2) is converted from x86 machine code to C by a static
recompiler and runs on a new runtime that replaces Windows 95, DirectDraw, DirectSound, DirectInput and
Video for Windows with code written for today's PCs. It doesn't use compatibility layers, wrappers or an emulator.

**This repository contains no game files.** You need your own copy of the game (the 2-CD version).

![Stellar Cartography](docs/media/stellar_cartography.jpg)

## Screenshots

| | |
|---|---|
| ![Away mission at 4x](docs/media/away_mission_4x.jpg) | ![Space combat at 4x](docs/media/space_combat_4x.jpg) |
| Away mission, 3D rendered at 4x | Space combat on the bridge viewscreen |
| ![Enterprise-D, intro movie](docs/media/movie_enterprise.jpg) | ![Title](docs/media/title.jpg) |
| Intro movie, full screen in full colour | Title |

### Internal resolution: the 3D is rendered again at up to 4x

![1x vs 4x](docs/media/away_1x_vs_4x.jpg)

Left: the original 504x252 away-mission view. Right: the same corridor rendered by the game's own 3D
engine at 4x (2016x1008). The HUD and pictures stay as drawn, while all 3D geometry gets the extra detail.

## What's new compared to the original

- **Widescreen** – Video > Widescreen (F1): in a wide window the away missions' 3D fills the whole width
  as one picture, the panels stay in their place, and free aim reaches the far sides.
- **Field of view** – Game > Field of view: 90° (original) to 120°.
- **Panels** – Video > Panels (widescreen): in the middle, split to the sides with LCARS console art
  between them, or a **compact HUD** (F3): the 3D down to the bottom, the horizon in the middle, the weapon
  at the bottom like in a shooter (bobs, recoils, sways), small LCARS-framed officer and power panels,
  the viewscreen when someone calls, subtitles at the top, the inventory and viewscreen on Tab.
- **Mouse modes** – Game > Mouse, Q switches: Look (crosshair in the middle, the mouse turns), Aim (the
  crosshair and the weapon follow the mouse), Pointer (an arrow to click things and loot). The mouse
  wheel sets the power.
- **Jumping, crouching and floating at the 1997 speed** – on modern PCs they ran too fast.
- **Real higher resolution for the 3D** – Video > 3D quality: 1x–4x (4x default). The
  first-person away missions and the space combat viewscreen are rendered again at that size by the
  game's own engines, not just scaled up. Aiming (phasers, using things) follows the finer picture.
- **Movies in full colour, full screen** – the Cinepak movies are decoded in 24-bit colour by a new decoder
  instead of the 256-colour palette, and fill the screen. Both are options in the Video menu (on by default).
- **Space combat at the right speed** – the original lets combat run as fast as the PC can draw it, and on a
  modern PC that makes ships move about 2.4x too fast and the enemy AI shake. Frames are now paced to your
  display (60–120 fps), so the game clock stays in step with real time.
- **WASD** in away missions (alongside the arrow keys).
- **Presentation** – upscale filters (bicubic, nearest, bilinear, sharp bilinear, xBR), sharpening, FXAA,
  4:3 / stretch / integer scaling, any window size, Alt+Enter fullscreen.
- **Quality of life** – the wait for the briefing music to end before a mission can be skipped with a key or
  click; closing the game while it is busy no longer crashes it.

## Installing

1. Download **`Star Trek Generations PC Setup.exe`** from [Releases](../../releases).
2. Run it and point it at your two game CDs: the discs, images (`.iso`, `.bin`/`.cue`) or folders with a
   copy of each disc. Images next to the setup and discs in the drives are found by themselves. Choose a
   folder and press Install.
3. Start the game from the Start menu or desktop shortcut.

The setup copies both CDs (about 1.1 GB, so no disc swapping ever) and unpacks the game's own program
from the CD the way the original installer did. Nothing is downloaded. An uninstaller is included
(Apps & features).

**Options** (menu bar of the game window, or `generations.ini` next to the exe):
Video – Widescreen (F1), Panels (in the middle / split / compact HUD, F3), 3D quality 1x–4x, Aspect Ratio,
Picture (filter, sharpening, FXAA), Full-colour movies, Full-screen movies; Game – Field of view, Mouse
(Look / Aim / Pointer, Q); View – Window Size, Fullscreen, Show FPS.

## Status

Work in progress (v0.1). Tested so far: intro and title movies, Stellar Cartography, briefings, the first
away mission (walking, scanning, phasers, transporting), space combat, the options screen, New Game,
installing and uninstalling.
Not tested yet: saving and loading, later missions, the whole story.

## Building

Windows Python 3 with capstone + Pillow, MSYS2 MINGW64 (gcc, SDL2), Ghidra only to remake the function list.

1. Put the installed game's `sgens.exe` (from `SUPP.Z` on CD 1; `tools/is3unz.py` unpacks it) in
   `gamedata/sgens.exe`.
2. Make the play folders: `game/hd/` = the installed game folder (`sgens.exe`, `sgens.ini`),
   `game/cd/GENS/` = the `GENS` folders of both CDs merged.

```bash
make gen                     # recompile sgens.exe -> src/gen/ (uses re/sgens/functions.tsv)
make -j8                     # build Generations.exe
./run_test.sh 30             # hidden, muted test run
```

Test switches: `STG_SHOT=ms;ms`, `STG_KEYS=ms:vk[:hold];…`, `STG_CLICK=x,y,ms;…`, `STG_RENDER=n`,
`STG_CAMLOG=1` (space combat ship log), `STG_FPSCAP=n`, `tools/teststart.py` to start straight in a
mission.

## Layout

| Path | What |
|---|---|
| `src/rt/` | the runtime: Win32 (kernel/user/GDI), guest threads as fibers, window manager for MFC, virtual memory |
| `src/rt/ddraw.c`, `dsound.c`, `dinput.c` | DirectDraw (8/16-bit), DirectSound (SDL), DirectInput mouse |
| `src/rt/vfw.c` | Video for Windows + own Cinepak decoder (full-colour movies) |
| `src/rt/hires_dre.c`, `hires_space.c` | the N x render of the away-mission engine and the space 3D library |
| `src/rt/present.c` | Direct3D 9 presenter, filters, Video menu, settings |
| `tools/recomp.py`, `tools/x86an.py`, `tools/pe.py` | x86 -> C recompiler, code analysis, PE loader |
| `tools/native_sgens.txt` | game functions wrapped by native C |
| `re/sgens/functions.tsv` | Ghidra's function list of `sgens.exe` |
| `installer/` | the setup: both CDs, InstallShield `SUPP.Z` unpacking (`is3.c`), uninstaller |

Fan preservation project, not affiliated with Paramount, MicroProse or the game's publishers.
Star Trek and related marks are trademarks of their owners.
