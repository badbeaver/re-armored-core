"""Recompile every split module into src/recomp/generated.

Usage (repo root):  python -I tools/recompile.py
Takes the main executable (resident), the engine overlays and the scene
modules found under build/split, and runs tools/recomp/recomp.py on them.
"""
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SPLIT = ROOT / "build" / "split"
OUT = ROOT / "src" / "recomp" / "generated"


def main() -> None:
    mods = [f"main:{SPLIT / 'main' / 'asm'}:resident"]
    for d in sorted(SPLIT.glob("engine*")):
        mods.append(f"ov{d.name[len('engine'):]}:{d / 'asm'}")
    for d in sorted(SPLIT.glob("scene*")):
        mods.append(f"sc{d.name[len('scene'):]}:{d / 'asm'}")
    if OUT.exists():
        shutil.rmtree(OUT)
    cmd = [sys.executable, "-I", str(ROOT / "tools" / "recomp" / "recomp.py"),
           "-e", str(ROOT / "config" / "entries.main.txt"),
           "-H", str(ROOT / "config" / "hooks.txt"), str(OUT)] + mods
    sys.exit(subprocess.call(cmd))


if __name__ == "__main__":
    main()
