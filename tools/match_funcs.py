"""Find hooked routines of one game in another that was built from reworked sources
(Armored Core -> Project Phantasma), where match_disc.py's whole-module comparison is too
coarse: every routine in config/<from>/hooks.txt is compared with every function of every
engine of the other game (instruction words with their addresses masked out).

Usage (repo root, both discs split):
  python -I tools/match_funcs.py ac1-us acpp-us [HOOK | MODULE:ADDRESS ...]
Prints, per hook and engine, the best function with its likeness (1.00 = the same code),
the runner-up's, and what the hook's GLOBAL becomes. Low or close scores need reading.
"""
from __future__ import annotations

import difflib
import re
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parent / "recomp"))
import match_disc  # noqa: E402
import recomp  # noqa: E402

ROOT = match_disc.ROOT


def functions(disc: str, folder: str) -> list:
    m = recomp.Module(folder, str(ROOT / "build" / disc / "split" / folder / "asm"), False)
    recomp.parse_module(m)
    return m.funcs


def key(f) -> list:
    return [match_disc.mask(w) for _, w in f.instrs]


def likeness(a, b, floor=0.0) -> float:
    s = difflib.SequenceMatcher(None, a, b, autojunk=False)
    if s.real_quick_ratio() < floor or s.quick_ratio() < floor:
        return 0.0
    return s.ratio()


def built(f) -> dict:
    """Addresses the function builds: {index of the low half: address}."""
    out, hi = {}, {}
    for i, (_, w) in enumerate(f.instrs):
        op, rs, rt = w >> 26, w >> 21 & 31, w >> 16 & 31
        lo = (w & 0xFFFF) - (0x10000 if w & 0x8000 else 0)
        if op == 0x0F:
            hi[rt] = (w & 0xFFFF) << 16
            continue
        if rs in hi and (op == 9 or 0x20 <= op <= 0x2E):
            out[i] = (hi[rs] + lo) & 0xFFFFFFFF
        if op in (8, 9, 0xC, 0xD) or 0x20 <= op <= 0x26:
            hi.pop(rt, None)
        elif op == 0:
            hi.pop(w >> 11 & 31, None)
    return out


def carried(a, b, ka, kb, want) -> Counter:
    """What address `want`, used in a, is in b (votes of the aligned instructions)."""
    ba, bb, votes = built(a), built(b), Counter()
    for m in difflib.SequenceMatcher(None, ka, kb, autojunk=False).get_matching_blocks():
        for k in range(m.size):
            if ba.get(m.a + k) == want and m.b + k in bb:
                votes[bb[m.b + k]] += 1
    return votes


def main(argv):
    d1, d2, only = argv[1], argv[2], argv[3:]
    mods = {n: "main" if n == "main" else "engine" + n[2:] for n, _, _ in match_disc.game_txt(d1)["mods"]}
    f1 = {n: functions(d1, f) for n, f in mods.items()}
    f2 = {p.name: [(f, key(f)) for f in functions(d2, p.name)] for p in sorted((ROOT / "build" / d2 / "split").glob("engine*"))}
    f2["main"] = [(f, key(f)) for f in functions(d2, "main")]
    lines = (ROOT / "config" / d1 / "hooks.txt").read_text(encoding="utf-8").splitlines()
    at = [x.split(":") for x in only if ":" in x]     # any routine, not just the hooked ones
    if at:
        lines = [f"? {m} {a}" for m, a in at]
    for line in lines:
        t = line.split("#")[0].split()
        if not t or (only and not at and t[0] not in only):
            continue
        addr = int(t[2], 16)
        f = next((f for f in f1[t[1]] if f.addr <= addr < f.end), None)
        if not f:
            print(line, "-> no function")
            continue
        ka = key(f)
        inside = f" (+{addr - f.addr:X} in {f.addr:08X})" if addr != f.addr else ""
        print(f"{' '.join(t)}{inside}, {len(ka)} instructions")
        for e, funcs in f2.items():
            if (e == "main") != (t[1] == "main"):
                continue
            best = [(0.0, None, None), (0.0, None, None)]
            for g, kb in funcs:
                r = likeness(ka, kb, max(best[1][0], 0.3))
                if r > best[1][0]:
                    best = sorted(best + [(r, g, kb)], key=lambda x: -x[0])[:2]
            r, g, kb = best[0]
            if not g:
                continue
            extra = ""
            for x in t[3:]:
                m = re.match(r"\*?([0-9A-Fa-f]{8})", x)
                if m:
                    v = carried(f, g, ka, kb, int(m[1], 16)).most_common(2)
                    extra += " global " + (", ".join(f"{x:08X} x{n}" for x, n in v) or "?")
            print(f"    {e} {g.addr:08X} {r:.2f} (next {best[1][0]:.2f}) {len(kb)}{extra}")


if __name__ == "__main__":
    main(sys.argv)
