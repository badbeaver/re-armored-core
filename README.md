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

Status: early tooling. See [docs/PLAN.md](docs/PLAN.md).
