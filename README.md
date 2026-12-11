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
`--wav FILE` (record the audio, also headless), `--mute`, `--trace` (log hardware and
BIOS activity to stderr), `--trace-from N` (start tracing at frame N).

Memory cards are 128 KB raw `.mcd` images (`saves/card1.mcd`, created blank on first
run; put a `card2.mcd` next to it to use slot 2). They work in other emulators too.

Keyboard (temporary, until gamepad support): arrows, Enter = Start, Backspace = Select,
S = Cross, D = Circle, A = Square, W = Triangle, Q/E = L1/R1, 1/3 = L2/R2.
Hold Tab to fast-forward.

Status: playable with keyboard: intro movie, menus, pilot name, memory card saves, and
missions with full sound (SPU effects, reverb, XA music). Software renderer at the original
resolution. See [docs/PLAN.md](docs/PLAN.md).
