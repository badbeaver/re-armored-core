# armored-core-recomp

A static recompilation of the original PlayStation *Armored Core* (1997) into a
native Windows (later Linux) executable, with:

- Optional **mouse + keyboard** controls (mouse aim/turn, rebindable keys)
- **Modern gamepad** support with both analog sticks (SDL3)
- **Better graphics**: higher internal resolution, widescreen, texture
  filtering, perspective-correct texturing, unlocked framerate where feasible

This repository contains **no game code or assets**. You need your own legally
obtained disc; the tools here read it at build time.

## Setup
Needs Visual Studio 2022 (C++ with clang-cl), vcpkg at `C:\Tools\vcpkg` (or `VCPKG_ROOT`),
Python 3.12, and your disc dump in `game/`.

```powershell
py -3.12 -m venv .venv; .\.venv\Scripts\pip install -r requirements.txt
.\.venv\Scripts\python -I tools\disc.py list "game\Armored Core (Europe).cue"
tools\build.cmd debug
```

Split the code into functions and check the split rebuilds the originals exactly:

```powershell
.\.venv\Scripts\python -I tools\disc.py extract "game\Armored Core (Europe).cue" build\disc
.\.venv\Scripts\python -I tools\tarc.py extract build\disc\GG\COM\FDAT.T build\fdat
.\.venv\Scripts\python -I tools\make_scene_configs.py build\fdat config\scene
foreach ($c in @(Get-Item config\main.yaml, config\engine20*.yaml) + @(Get-ChildItem config\scene\*.yaml)) { .\.venv\Scripts\python -I -m splat split $c.FullName }
wsl -d Ubuntu -- bash tools/split_build.sh main engine205 engine206 engine207 engine208 $(ls config/scene | % { $_ -replace '.yaml','' })
```

(`config/scene/` is generated from your disc and can be regenerated at any time.)

Recompile to C, build, and run the test boot:

```powershell
.\.venv\Scripts\python -I tools\recompile.py
tools\build.cmd debug
.\build\clang-cl\Debug\acrecomp.exe --boot build\disc\SCES_008.42 --cue "game\Armored Core (Europe).cue"
```

Use `tools\build.cmd release` and `build\clang-cl\Release\acrecomp.exe` for full speed.

Options: `--headless` (no window), `--frames N` (stop after N frames), `--dump FILE.bmp`
(save the last frame), `--shots N` (with `--dump`, also save every Nth frame),
`--press F:BUTTON` (scripted input for headless tests, e.g. `--press 320:cross`),
`--turbo` (don't limit to 50 fps), `--saves DIR` (memory card folder, default `saves`),
`--wav FILE` (record the audio, also headless), `--mute`, `--config FILE` (controls,
default `acrecomp.ini`), `--stall N` (headless: stop if the picture is unchanged for N frames
after the last `--press`, default 500, 0 = off), `--trace` (log hardware and BIOS activity
to stderr), `--trace-from N` (start tracing at frame N). `--press F:BUTTON:N` holds for N frames.

Headless runs stop by themselves when stuck: exit code 4 (picture frozen) or 5 (no frames
for 10 s, watchdog), with a report of the BIOS and indirect calls the game keeps repeating.

Memory cards are 128 KB raw `.mcd` images (`saves/card1.mcd`, created blank on first
run; put a `card2.mcd` next to it to use slot 2). They work in other emulators too.

## Controls
Rebind everything in `acrecomp.ini` (written with the defaults on first run).

| Action | Keyboard | Gamepad |
|---|---|---|
| Move forward/back | W/S or Up/Down | left stick, d-pad |
| Strafe (L1/R1) | A/D | left stick left/right |
| Turn | Q/E or Left/Right | right stick left/right (proportional) |
| Look up/down (L2/R2) | R/F | right stick up/down (proportional) |
| Boost (Cross) | Space | A, LB |
| Right weapon (Square) | J | X, RT |
| Left weapon (Triangle) | K | Y, LT |
| Switch weapon (Circle) | L | B, RB |
| Start / Select | Enter / Backspace | Start / Back |

Hold Tab to fast-forward. The game pauses while its window is minimised or in the
background (`pause_unfocused = false` in the ini to turn that off). Gamepads can be
plugged in at any time; `invert_look` and `deadzone` are in the ini.

Status: playable with keyboard or gamepad: intro movie, menus, pilot name, memory card saves, and
missions with full sound (SPU effects, reverb, XA music). Software renderer at the original
resolution. See [docs/PLAN.md](docs/PLAN.md).
