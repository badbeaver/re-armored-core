# Re-Armored Core

A static recompilation of the original PlayStation *Armored Core* (1997) into a native
Windows or Linux program. The game's machine code is translated to C ahead of time and
built together with a new runtime for the PlayStation's hardware: not an emulator.

**This repository contains no game code or assets.** You need your own disc of the
**European (SCES-00842) or US (SCUS-94182) release**; the tools read it while building, and
the program you build is for your own use. The Japanese release is not supported yet.

Not affiliated with or endorsed by FromSoftware or Sony Interactive Entertainment.
*Armored Core* is a trademark of FromSoftware, Inc.

It does not look perfect, there are still some graphical glitches and bugs, but you
can play through the entire game without any problems.

This project has been done with AI assistance.

## Features

- Mouse and keyboard controls (mouse aim and turning, rebindable keys) and modern gamepads
  with both analog sticks
- Higher internal resolution with anti-aliasing, or the original 1x look
- Widescreen (16:9) in missions, the garage, menus and the area map
- Smooth motion: in-between pictures for high refresh rate screens
- A CRT shader with presets
- An in-game settings menu (F1): graphics, CRT, sound volumes, controls, language
- A second memory card, always inserted
- Lock-on markers that stay on their target
- "Playing Armored Core" in Discord (optional; Project Phantasma under its own name)
- Debug options: invincibility, frozen enemies, Human Plus level

## Graphics Comparison

These are comparisons between two presets at 4K resolution - PS1 Original first, Beaver's Preset second.

The start screen:
<img width="3840" height="2160" alt="comparison logo before" src="https://github.com/user-attachments/assets/0110ca48-7750-4fc1-8efa-01bcc5255ea0" />
<img width="3840" height="2160" alt="comparison logo after" src="https://github.com/user-attachments/assets/a6e300ff-1715-496d-b9c9-d3c18e9e386d" />

Garage:
<img width="3840" height="2160" alt="comparison garage before" src="https://github.com/user-attachments/assets/274eeb44-ad70-4f3e-ab6c-d1c4d94c7a80" />
<img width="3840" height="2160" alt="comparison garage after" src="https://github.com/user-attachments/assets/eecdaeb7-56b9-4181-a927-db5e12b0e402" />

Training mission:
<img width="3840" height="2160" alt="comparison training before" src="https://github.com/user-attachments/assets/12d851f9-5bed-49fd-93a2-6153bb3209e5" />
<img width="3840" height="2160" alt="comparison training after" src="https://github.com/user-attachments/assets/5b55fe27-a911-4118-8231-052a1eb8d2fc" />

AC up close:
<img width="3840" height="2160" alt="comparison ac before" src="https://github.com/user-attachments/assets/16dee8f4-ad66-4d1a-92b6-3d8049054384" />
<img width="3840" height="2160" alt="comparison ac after" src="https://github.com/user-attachments/assets/89ced678-b330-4822-a831-48fd8db50e17" />


## Setup

You need your disc image (`.cue` + `.bin`, any file names) of the European or US release in
`game/`. With both there, both are built in and the US one plays (its saves carry over to
*Project Phantasma*); `--disc ac1-eu` picks the European one.
One command then does everything: it extracts the game's code from your disc, recompiles it
and builds the program. That takes about 15 minutes, and running it again is safe.

### Windows

Install once:

- **Visual Studio 2022** (or its free Build Tools) with *Desktop development with C++* and
  *C++ Clang tools for Windows*. The Build Tools with exactly those, from PowerShell:
  ```powershell
  winget install Microsoft.VisualStudio.2022.BuildTools --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --add Microsoft.VisualStudio.Component.VC.Llvm.Clang --add Microsoft.VisualStudio.Component.VC.CMake.Project --includeRecommended"
  ```
- **Python 3.12**: `winget install Python.Python.3.12`

Then, in this folder:

```powershell
powershell -ExecutionPolicy Bypass -File tools\setup.ps1
```

and double-click `Armored Core.exe`. It finds the disc in `game/` by itself, and keeps `saves/`,
`acrecomp.ini` and a log of the last run (`acrecomp.log`) next to it. It is a single file that
needs nothing else installed: to move the game, take `Armored Core.exe`, `game/`, `saves/` and
`acrecomp.ini` along.

### Linux

On Debian or Ubuntu, install once:

```sh
sudo apt install clang cmake ninja-build git python3-venv pkg-config \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxfixes-dev libxtst-dev \
  libwayland-dev libxkbcommon-dev libdecor-0-dev libegl-dev libgl-dev \
  libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev
```

On Arch:

```sh
sudo pacman -S --needed clang cmake ninja git python pkgconf libx11 libxext libxrandr libxcursor libxi libxss libxfixes libxtst wayland libxkbcommon libdecor mesa alsa-lib libpulse pipewire systemd-libs dbus
```

(other distributions: the same tools, and the development packages of X11, Wayland, OpenGL,
ALSA, PulseAudio, PipeWire, udev and D-Bus). Then, in this folder:

```sh
sh tools/setup.sh
```

and start `./Armored Core`: one file that finds `game/` like the Windows one. It runs on
distributions at least as new as the one it was built on, with OpenGL 3.3. Started from a
terminal it writes its messages there instead of to `acrecomp.log`.

### What the setup does, step by step

For working on the code. Everything that depends on the disc is in `config/<disc>/`, one
folder per supported disc (`ac1-eu`: Armored Core, Europe): the split configs, the runtime
hooks (`hooks.txt`) and `game.txt` (the disc's ID and the game addresses the runtime uses).
What is made from your disc goes to `build/<disc>/` and `src/recomp/generated/<disc>/`. SDL3
and Dear ImGui are downloaded by the build in fixed versions and built into the program
(`cmake/libs.cmake`). On Windows (on Linux the same with `.venv/bin/python`, `/`,
`tools/build.sh`). The build includes every disc found in `src/recomp/generated/`; the program picks the one in `game/` when it starts:

```powershell
py -3.12 -m venv .venv; .\.venv\Scripts\pip install -r requirements.txt
.\.venv\Scripts\python -I tools\disc.py extract "game\YOUR DISC.cue" build\ac1-eu\disc
.\.venv\Scripts\python -I tools\tarc.py extract build\ac1-eu\disc\GG\COM\FDAT.T build\ac1-eu\fdat
.\.venv\Scripts\python -I tools\make_scene_configs.py build\ac1-eu\fdat config\ac1-eu\scene
foreach ($c in @(Get-Item config\ac1-eu\main.yaml, config\ac1-eu\engine20*.yaml) + @(Get-ChildItem config\ac1-eu\scene\*.yaml)) { .\.venv\Scripts\python -I -m splat split $c.FullName }
.\.venv\Scripts\python -I tools\recompile.py ac1-eu
tools\build.cmd release
```

`tools\build.cmd debug` makes a debug build, `dev` the release build in `build\clang-cl-dev`
(so it works while the game runs). `build\clang-cl\Release\acrecomp.exe` (Linux:
`build/linux/Release/acrecomp`) is the same program with a console, for the options below; a
test boot: `acrecomp.exe --boot build\ac1-eu\disc\SCES_008.42 --cue "game\YOUR DISC.cue"`.
Another release of a supported game gets its config from an existing one with
`tools/port_disc.py` (see docs/PLAN.md). `config/ac1-eu/scene/` is generated from your disc and can be regenerated at any time.
`src/recomp/generated/` is the same on both systems, so it can also be copied over.

Optionally, check that the split rebuilds the originals byte for byte (needs WSL with a MIPS
toolchain; not needed to play):

```powershell
wsl -d Ubuntu -- env DISC=ac1-eu bash tools/split_build.sh main engine205 engine206 engine207 engine208 $(ls config/ac1-eu/scene | % { $_ -replace '.yaml','' })
```

### Options

`--headless` (no window), `--frames N` (stop after N frames), `--dump FILE.bmp`
(save the last frame), `--shots N` (with `--dump`, also save every Nth frame),
`--press F:BUTTON` (scripted input for headless tests, e.g. `--press 320:cross`),
`--turbo` (don't limit to 50/60 fps), `--saves DIR` (memory card folder, default `saves`, `saves-us` for the US disc,
`saves-phantasma` for Project Phantasma), `--import-saves DIR` and `--slot2 FRAME:N` (Phantasma: the folder
with Armored Core's cards, and which of them, 1 or 2, slot 2 holds from a frame on; 0 = its own),
`--disc ac1-eu|ac1-us` (with both discs in `game/`, which to play; default the US one, whose
saves carry over to Project Phantasma),
`--wav FILE` (record the audio, also headless), `--mute`, `--config FILE` (controls,
default `acrecomp.ini`), `--stall N` (headless: stop if the picture is unchanged for N frames
after the last `--press`, default 500, 0 = off), `--trace` (log hardware and BIOS activity
to stderr), `--trace-from N` (start tracing at frame N). `--press F:BUTTON:N` holds for N frames.
For finding game variables: `--ramdump F:FILE` (save RAM at frame F), `--aim F:DX:DY:N`
(scripted mouse movement), and the watch build (`tools\build.cmd watch`, then run
`build\clang-cl-watch\Release\acrecomp.exe` with `AC_WATCH=ADDR[:LEN]` set) which
prints every game store to that address with the function that made it.
Two more environment variables help testing: `AC_AUTOAIM=1` keeps the player facing
the enemy, so a script holding fire wins the first mission and reaches the garage
(about frame 6300 with the README's press sequence; `tools/save_test.sh OUTDIR [options]`
plays mission 1, saves in the garage and checks the card; a number above 1 is the frame it
stops at), and `AC_GPULOG=N[:COUNT]` logs every GPU
command of video frames N to N+COUNT-1 to stderr and saves VRAM to `build/vram.bin` at frame N.
`AC_WS_FROM=N` turns widescreen on only from frame N, to compare one game state both ways. `AC_PERF=1` prints the
emulation time per frame (every 100 frames), and `AC_OVERLAY_SHOT=FRAME[:TAB]` (window mode)
opens the settings overlay at FRAME on tab 0-4 (-1: just the game picture), saves the window to
`build/overlay.bmp` and exits.
`--scale N` sets the internal resolution (headless runs default to 1, the original picture),
`--renderer gpu|software` who draws it above 1x (headless GPU runs open a hidden window),
`--antialias N` the MSAA samples (0 = off), `--set KEY=VALUE` any `[graphics]` setting
(headless runs), `--smooth-motion 0|1` overrides `smooth_motion`
(headless runs default to 0),
`--skip-intros 0|1` overrides `skip_intros` (headless runs default to 0, since test scripts
are timed for the full intro),
`--language NAME` overrides `language` (headless runs default to `ask`),
`--widescreen` turns on the 16:9 hack, and `--full-detail 0` gives the original distant models.

Headless runs stop by themselves when stuck: exit code 4 (picture frozen) or 5 (no frames
for 10 s, watchdog), with a report of the BIOS and indirect calls the game keeps repeating.

Memory cards are 128 KB raw `.mcd` images (`card1.mcd` and `card2.mcd`, slots 1
and 2 in the game, 15 saves each; a missing one is created blank) in `saves/` for the
European disc and `saves-us/` for the US one. They work in other emulators too.
European and US saves hold the same data, but each release lists only its own (the file
names on the card differ). To take your European saves to the US release, double-click
**`Convert saves to US.cmd`** in the main folder (Linux: `sh convert-saves-to-us.sh`). It
writes US copies of `saves/card1.mcd` and `card2.mcd` to `saves-us/` and leaves your cards
as they are; a card already in `saves-us/` is never overwritten. The US game uses
`saves-us/` by itself. For other cards or the other way round:
`tools/convert_saves.py us|eu IN.mcd OUT.mcd` (needs Python 3).

Project Phantasma has two cards of its own in `saves-phantasma/`, so full Armored Core cards
never leave it without room. To take a pilot over from Armored Core (US saves, or converted
European ones):

1. Press F1 and set **General > Card in slot 2** to Armored Core's card 1 or 2.
2. In the game, load the pilot from slot 2 (LOAD GAME, or SYSTEM > LOAD DATA).
3. Save to slot 1.

Armored Core's cards can only be read this way: saving to one gives "Save failed." Choose
"This game's own card" to have slot 2 back; the next start does it too. Phantasma saves made
on Armored Core's cards before it had its own are copied over at the first start, and the
originals stay where they are.

## Settings
Press **F1** (or Start + Select together on a gamepad) for the settings overlay: graphics,
control rebinding, mouse and gamepad options. The game pauses while it is open, and every
change is saved to `acrecomp.ini` at once and takes effect immediately. The ini (written
with the defaults on first run) can also be edited by hand; comments are kept either way.

Graphics (`[graphics]` in the ini):
- The Graphics tab of the settings (F1) starts with a list of presets that set everything below
  and the CRT shader at once: Original PS1 (no improvements), Standard (the defaults) and
  Beaver's preset. Your own mix is kept (`graphics_own`) when you pick one and is in the list
  as "My own". The renderer and fullscreen stay as they are.
- `resolution_scale` (default 3): the 3D is drawn at this multiple of 320x256, with exact
  vertex positions, so edges, shading and texture mapping are sharp at any window size.
  2D (menus, HUD, text) keeps its pixels.
- `renderer` (default `gpu`): who draws the sharper copy. `gpu` uses the graphics card
  (OpenGL 3.3); a mission fight at 8x takes about 2 ms per frame on a recent graphics card
  and CPU. `software` draws it on the CPU (large triangles split across cores): about
  6 ms per frame at 4x, 15 ms at 8x, close to the 20 ms limit. Both give the same picture,
  apart from rounding in a few blended glow effects. The window itself always uses OpenGL.
- `antialias` (default `4x`; `off`, `2x`, `4x`, `8x`): multisampling for the `gpu`
  renderer, which smooths the jagged edges of 3D polygons (not the insides of textures
  or the 2D). Its cost was too small to measure here. The multisampled picture is kept
  under 512 MB, so high scales get fewer samples (8x scale: at most 4x MSAA).
- `smooth_motion` (default on; `gpu` renderer above 1x, in missions): the game draws a new
  picture only every 2-3 video frames (about 20 per second). On the frames in between,
  the 3D is shown part of the way to its next position, so motion and camera turns look
  smoother. This shows the game up to one picture (2 video frames) later. The HUD and
  some 2D effects (flashes, boost glow) still move at the game's rate. Lock markers stay
  exactly on their target (in the original they trail behind it when the view turns; with
  this off they still do).
- `model_depth` (default on; `gpu` renderer above 1x, needs `subpixel`): parts of ACs, MTs and
  props hide each other by depth. The original only sorts whole polygons, so some parts (the
  boosters on the player's back) blinked out at certain angles.
- `crt` (default off): makes the picture look like an old TV's: scanlines whose lines get
  wider where bright, a phosphor mask, and glow. Best in fullscreen. `crt_mask` is `slot`
  (default), `grille`, `shadow` or `none`; `crt_scanlines`, `crt_mask_strength`, `crt_glow`,
  `crt_curve` (curved glass) and `crt_softness` (1: as soft as a TV) go from 0 to 1; with all
  of them at 0 the picture is unchanged.
  The CRT tab of the settings (F1) has presets for these; your own values are kept (`crt_own`)
  when you try one.
- `smooth_textures`, `smooth_menus`, `smooth_text` (default off; `gpu` renderer above 1x):
  soft textures in missions; smoothly enlarged pictures, icons and backgrounds in menus and
  the garage; smooth outlines for letters and the cockpit display.
- With `filter = linear`, a picture larger than the window (high scale, small window)
  is shrunk by averaging the pixels each window pixel covers, which also smooths edges
  and fine textures; `nearest` keeps hard pixels.
- `filter`: `linear` (smooth) or `nearest` scaling to the window.
- `widescreen`: 16:9 in missions (pause screen included), the garage and the menus.
  The 3D is projected narrower and the picture shown 16:9, so more of the scene is
  visible. Above 1x the HUD and the radio messages keep their proportions, each part
  staying by its own side of the screen; at 1x they stay stretched (their 4-pixel
  letters can't be narrowed). In the garage and menus the background
  goes on to the sides and everything else keeps its size and place (needs the `gpu`
  renderer above 1x, else they stay 4:3). Title, loading and mission report stay 4:3.
- `full_detail` (default on): the original swaps objects that are far from the camera
  (enemy ACs, for one) for cut-down models with fewer parts; this keeps the detailed
  models at any distance. It also keeps pieces of scenery whose size the game has wrong
  from vanishing while still in view at the edge of the screen, and draws objects at any
  distance: missions have a draw distance past which trees, crates, buildings and radar
  dishes were left out.
- `subpixel` (default on, above 1x): the exact position of each vertex the GTE computes is
  carried along with it through the game's code to the renderer. Polygons and the game's
  back-face test use it, so geometry wobbles less, tiny distant triangles aren't culled by
  rounding, and pieces of terrain that should touch are drawn touching, with a hair of overlap.
  (For debugging, `AC_GAPS=1` in the environment shows gaps in magenta and `AC_SEAM=0`
  turns the overlap off.)
- `perspective` (default on, above 1x, needs `subpixel`): textures are drawn with correct
  perspective. The PS1 stretches them flat over each triangle, which bends straight lines on
  floors and walls, most on the large far-away pieces. `--perspective 0|1` overrides it.
- `double_sided` (default on): distant models (ACs, MTs, props the game counts as far
  away; not terrain) are drawn two-sided, so thin one-sided plates don't open
  flickering holes as they turn. Near models stay one-sided: the PS1 has no depth
  buffer, and their back faces could be sorted in front of the faces hiding them.
- These graphics options make the game's own code do a little more work per frame,
  which can shift its timing by a frame now and then (as more load would on a PS1);
  the game's update rate was measured unchanged.
- `fullscreen`, also F11 or Alt+Enter.

Sound (`[sound]` in the ini, the Sound tab of the settings), each 0 to 100:
- `volume` (everything), `music`, `voices` (radio messages, briefings, the AC's computer) and
  `effects`. They come on top of the game's own sound options and work at any time. Movies
  have music, speech and effects in one track, so they follow `volume` only.

For testing (`[debug]` in the ini, the Debug tab of the settings; both off by default):
- `invincible`: hits don't lower the player's armour (they still push).
- `freeze_enemies`: enemies stand still and don't shoot, but can be destroyed.

The Debug tab also has a Human Plus slider (off, level 1 to 3): the pilot upgrades you would
otherwise get by going 50,000 C into debt and losing a mission (level 1 brings the grid radar).
It sets the game's own count of operations (1, 4 or 6), so it is saved with your game and
takes effect from the next mission.

## Controls
Rebind everything in the F1 overlay or in `acrecomp.ini`.

| Action | Keyboard + mouse | Gamepad |
|---|---|---|
| Move forward/back | W/S or Up/Down | left stick, d-pad |
| Strafe (L1/R1) | A/D | left stick left/right |
| Turn | mouse, or Q/E / Left/Right | right stick left/right |
| Look up/down (L2/R2) | mouse, or R/F | right stick up/down |
| Boost (Cross) | Space | A, LB |
| Right weapon (Square) | left mouse button, J | X, RT |
| Left weapon (Triangle) | right mouse button, K | Y, LT |
| Switch weapon (Circle) | wheel, middle button, L | B, RB |
| Start / Select | Enter / Backspace | Start / Back |

New games on the American discs swap the last two weapon buttons: Circle fires the left weapon
and Triangle switches. The keyboard, the mouse and the gamepad's triggers and shoulders keep
doing what the table says; only Y and B trade places, as on the console.

Click in the window to capture the mouse for aiming; Esc releases it. In missions the
mouse and the right stick aim directly and smoothly (not as button presses); set
`sensitivity`/`invert_y` under `[mouse]` and `stick_turn_speed`/`stick_look_speed` under
`[options]` (`stick_aim = buttons` restores the d-pad style).

Outside missions (menus, garage, briefings, the pause screen) the keyboard and mouse
switch to menu controls (`[menu_keys]`, and `menu_*` under `[mouse]`): WASD or the arrows
move, Enter confirms (it presses Cross and Start, so it also gets past "Push Start
Button" and resumes from pause), Space confirms, Esc goes back (Triangle), Backspace is
Select (quit from the pause screen), Q/E are L1/R1. Mouse clicks confirm (left) and go
back (right) without capturing the mouse, and the wheel moves up and down. A captured
mouse is let go in menus and taken again when the mission continues (unless you pressed
Esc). Gamepad controls are the same everywhere. Older settings files get the
`[menu_keys]` defaults added on first start.

Hold Tab to fast-forward. The game pauses while its window is minimised or in the
background (`pause_unfocused = false` in the ini to turn that off). With the Discord app
running, your Discord profile shows "Playing Armored Core" and whether you are in a mission; the
game talks only to the Discord app on the same computer (`discord = false` under `[options]`,
or the General tab, turns it off). Choose the
game's language with `language = english` (or `french`, `german`, `italian`, `spanish`) under
`[options]`, or on the General tab, and the language menu at the start is skipped; the default,
`ask`, shows it (European disc only: the US disc is in English and has no
language menu, so the setting is greyed out there). The game boots from the
language menu straight to the title screen, skipping the Sony and From Software logos and the
opening movie (`skip_intros = false` under `[options]`, or the General tab, brings them back). `hide_logo_shadow = true` (under
`[options]`) hides the offset copy the game draws behind the Raven's Nest logo when
entering the garage; the original shows it too (checked against Beetle PSX), so it is
off by default. Only the European disc draws that copy, so on the US disc
the setting is greyed out. Gamepads can be
plugged in at any time; `invert_look` and `deadzone` are in the ini.

Status: playable with keyboard and mouse or gamepad: intro movie, menus, pilot name, memory card saves, and
missions with full sound (SPU effects, reverb, XA music). Upscaled rendering, widescreen
hack, and an in-game settings overlay. See [docs/PLAN.md](docs/PLAN.md).

## Licence

The code in this repository is under the [MIT licence](LICENSE). It does not cover the game
itself, nor anything generated from your disc (`src/recomp/generated/`, `build/`), which
stays yours to keep and not to share.
