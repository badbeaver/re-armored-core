"""Carry one disc's configuration over to another release of the same game.

Reads config/<from>/ (game.txt numbers, hooks.txt, entries.main.txt, main.yaml and the
engine yamls) and writes the same files for config/<to>/, with every address moved to
where tools/match_disc.py finds it on the other disc. config/<to>/game.txt must exist
with the disc's identity and `module` lines (which file is which module, and where it
loads); its address lines are rewritten. Anything that cannot be carried over is
reported and left out, so the runtime skips that feature on the other disc.

Usage (repo root, both discs extracted to build/<disc>/disc and build/<disc>/fdat):
  python -I tools/port_disc.py ac1-eu ac1-us
"""
from __future__ import annotations

import hashlib
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import match_disc  # noqa: E402

ROOT = match_disc.ROOT
problems = []

# game.txt addresses: code (an instruction or function in that module) or data
CODE_KEYS = {"lang_mask_ra": "ov205", "lang_beep_ra": "ov205", "lang_pad_ra": "ov205"}
# hooks that only work together with a game.txt address: left out when it is missing
NEEDS = {"langmenu": "lang_pad_ra", "langpad": "lang_pad_ra", "langmask": "lang_mask_ra", "langbeep": "lang_beep_ra"}
DATA_KEYS = ["hplus_count", "hplus_player", "weapon_fixed", "weapon_fixed_hud", "weapon_ptr",
             "music_deadline", "music_now", "voice_seq"]


class Porter:
    def __init__(self, d1, d2):
        self.d1, self.d2 = d1, d2
        self.pairs = match_disc.load(d1, d2)
        self.votes = {}
        for p in self.pairs.values():
            p.data_votes(self.votes)

    def code(self, mod, a, what):
        p = self.pairs[mod]
        c = p.code(a) if p.a.has(a) else None
        v = p.calls.get(a) if p.a.skip == 0 else self.votes.get(a)
        if v:                                     # direct calls to it agree?
            best, n = v.most_common(1)[0]
            if c is not None and best != c and n >= 2:
                problems.append(f"{what}: {mod}:{a:08X} lines up with {c:08X}, but calls go to {best:08X}")
                return None
        if c is None:
            problems.append(f"{what}: {mod}:{a:08X} has no match")
        return c

    def data(self, a, what):
        v = self.votes.get(a)
        if not v:
            problems.append(f"{what}: {a:08X} is not used by any matching code")
            return None
        top = v.most_common(2)
        if len(top) > 1 and top[1][1] * 4 > top[0][1]:
            problems.append(f"{what}: {a:08X} is unclear ({', '.join(f'{x:08X} x{n}' for x, n in top)})")
            return None
        return top[0][0]

    def offset(self, mod, off, start=True):
        """A boundary inside a module file: the first word of a part (start) or one past the end."""
        p = self.pairs[mod]
        a = p.a.addr(off // 4) if start else p.a.addr(off // 4 - 1)
        c = p.code(a)
        if c is None:
            raise SystemExit(f"{mod}: the boundary at offset 0x{off:X} has no match")
        o = p.b.index(c) * 4
        return o if start else o + 4


def main(argv):
    if len(argv) != 3:
        raise SystemExit(__doc__)
    d1, d2 = argv[1], argv[2]
    c1, c2 = ROOT / "config" / d1, ROOT / "config" / d2
    P = Porter(d1, d2)
    g1 = match_disc.game_txt(d1)
    g2 = match_disc.game_txt(d2)
    mods2 = {n: (f, b) for n, f, b in g2["mods"]}
    mods1 = {n: (f, b) for n, f, b in g1["mods"]}

    # --- game.txt: keep the identity and module lines, rewrite the addresses
    v1 = g1["vals"]
    out = {}
    out["engine_lo"] = mods2["ov205"][1]
    out["engine_hi"] = out["engine_lo"] + int(v1["engine_hi"], 16) - int(v1["engine_lo"], 16)
    for k, m in CODE_KEYS.items():
        if k in v1:
            out[k] = P.code(m, int(v1[k], 16), k)
    for k in DATA_KEYS:
        if k in v1:
            out[k] = P.data(int(v1[k], 16), k)
    text = (c2 / "game.txt").read_text(encoding="utf-8")
    text = re.sub(r"\n# --- addresses \(tools/port_disc\.py.*", "", text, flags=re.S).rstrip() + "\n"
    text += f"\n# --- addresses (tools/port_disc.py from config/{d1}; everything below is rewritten)\n"
    for k in ["engine_lo", "engine_hi", "scene_lo", "scene_hi"] + list(CODE_KEYS) + DATA_KEYS:
        if k in ("scene_lo", "scene_hi"):
            out[k] = scene_slot(d1, d2, v1, k)
        if out.get(k):
            text += f"{k:<15} 0x{out[k]:08X}\n"
    (c2 / "game.txt").write_text(text, encoding="utf-8", newline="\n")

    # --- hooks.txt
    lines = []
    for line in (c1 / "hooks.txt").read_text(encoding="utf-8").splitlines():
        body, _, comment = line.partition("#")
        t = body.split()
        if not t:
            lines.append(line)
            continue
        name, mod, addr = t[0], t[1], int(t[2], 16)
        what = f"hook {name} {mod}:{addr:08X}"
        a2 = P.code(mod, addr, what)
        rest = []
        ok = a2 is not None
        for x in t[3:]:
            if x == "exit":
                rest.append(x)
            elif x.startswith("*"):
                ptr, off = x[1:].split("+")
                p2 = P.data(int(ptr, 16), what + " pointer")
                ok = ok and p2 is not None
                rest.append(f"*{p2 or 0:08X}+{off}")
            elif int(x, 16) >= 0x80000000:
                g = P.data(int(x, 16), what + " global")
                ok = ok and g is not None
                rest.append(f"{g or 0:08X}")
            else:
                rest.append(x)                    # a plain number
        new = " ".join([name, mod, f"{a2 or 0:08X}"] + rest)
        if ok and name in NEEDS and not out.get(NEEDS[name]):
            lines.append(f"# not used on this disc (no {NEEDS[name]}): {new}")
        else:
            lines.append(new if ok else f"# not found on this disc: {new}")
    (c2 / "hooks.txt").write_text(
        f"# Carried over from config/{d1}/hooks.txt by tools/port_disc.py; see that file for what each hook does.\n"
        + "\n".join(lines) + "\n", encoding="utf-8", newline="\n")

    # --- entries.main.txt and symbols
    ent = []
    for line in (c1 / "entries.main.txt").read_text(encoding="utf-8").splitlines():
        s = line.split("#")[0].strip()
        if s:
            a = P.code("main", int(s, 16), "entry")
            if a:
                ent.append(f"{a:08X}")
        else:
            ent.append(line)
    (c2 / "entries.main.txt").write_text("\n".join(ent) + "\n", encoding="utf-8", newline="\n")
    for f in sorted(c1.glob("symbols.*.txt")):
        mod = f.stem.split(".")[1]
        rows = []
        for line in f.read_text(encoding="utf-8").splitlines():
            m = re.match(r"\s*(\w+)\s*=\s*0x([0-9A-Fa-f]+);(.*)", line)
            if not m:
                rows.append(line)
                continue
            a = P.code(mod if mod in P.pairs else "main", int(m.group(2), 16), f"symbol {m.group(1)}")
            if a:
                name = m.group(1) if not m.group(1).startswith("func_") else f"func_{a:08X}"
                rows.append(f"{name} = 0x{a:08X};{m.group(3)}")
        (c2 / f.name).write_text("\n".join(rows) + "\n", encoding="utf-8", newline="\n")

    # --- splat configs: same layout, boundaries moved, paths and checksums for this disc
    gp2 = match_disc.find_gp(P.pairs["main"].b)
    for y in [c1 / "main.yaml"] + sorted(c1.glob("engine*.yaml")):
        mod = "main" if y.stem == "main" else "ov" + y.stem[len("engine"):]
        p = P.pairs[mod]
        f2, base2 = mods2[mod]
        data2 = p.b.path.read_bytes()
        s = y.read_text(encoding="utf-8")
        s = s.replace(f"/{d1}/", f"/{d2}/")
        s = re.sub(r"^sha1: .*$", f"sha1: {hashlib.sha1(data2).hexdigest()}", s, flags=re.M)
        s = re.sub(r"^name: .*$", f"name: {Path(f2).name if mod == 'main' else 'FDAT_' + Path(f2).stem}", s, flags=re.M)
        s = re.sub(r"(target_path: \.\./\.\./).*", lambda m: m.group(1) + f2, s)
        s = re.sub(r"gp_value: 0x[0-9A-Fa-f]+", f"gp_value: 0x{gp2:08X}", s)
        s = re.sub(r"vram: 0x8004B418", f"vram: 0x{base2:08X}", s) if mod != "main" else s
        # subsegments [offset, kind]
        def sub_seg(m):
            off, kind = int(m.group(2), 16), m.group(3)
            if kind == "asm":
                o = P.offset(mod, off, True)
            elif kind == "data":
                o = P.offset(mod, off, False)
            else:
                o = off
            return f"{m.group(1)}[0x{o:X}, {kind}]"
        s = re.sub(r"(\s+- )\[0x([0-9A-Fa-f]+), (\w+)\]", sub_seg, s)
        # the end marker and bss: file size; bss up to where the engines load
        s = re.sub(r"^  - \[0x[0-9A-Fa-f]+\]", f"  - [0x{len(data2):X}]", s, flags=re.M)
        if mod == "main":
            end = base2 + len(data2) - 0x800
            s = re.sub(r"\{ start: 0x[0-9A-Fa-f]+, type: bss, vram: 0x[0-9A-Fa-f]+ \}",
                       f"{{ start: 0x{len(data2):X}, type: bss, vram: 0x{end:08X} }}", s)
            s = re.sub(r"bss_size: 0x[0-9A-Fa-f]+", f"bss_size: 0x{out['engine_lo'] - end:X}", s)
        s = re.sub(r"^# .*\n", "", s, count=0, flags=re.M)
        s = f"# splat config for {f2} ({d2}), carried over from config/{d1}/{y.name} by tools/port_disc.py.\n" + s
        (c2 / y.name).write_text(s, encoding="utf-8", newline="\n")
        print(f"{y.name}: {len(data2)} bytes")

    for p in problems:
        print("not carried over:", p)


def scene_slot(d1, d2, v1, k):
    """Scene modules load where the first module's entry table says (same table layout)."""
    a = (ROOT / "build" / d1 / "fdat" / "0000.code").read_bytes()
    b = (ROOT / "build" / d2 / "fdat" / "0000.code").read_bytes()
    shift = int.from_bytes(b[:4], "little") - int.from_bytes(a[:4], "little")
    lo = int(v1["scene_lo"], 16) + shift
    return lo if k == "scene_lo" else int(v1["scene_hi"], 16)


if __name__ == "__main__":
    main(sys.argv)
