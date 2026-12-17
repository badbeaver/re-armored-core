"""Line up the code of two releases of a game (e.g. Armored Core Europe and USA), to
carry addresses found in one over to the other.

Each pair of modules (the main program, an engine overlay, a scene module) is compared
as a list of instruction words with their addresses masked out (the low 16 bits of
immediate instructions, the target of j/jal), so code that only moved still matches.
difflib finds the matching runs. An address in the first release then maps to the
second if it lies in a matching run (code), or through the instructions that build it
(lui + addiu/ori/load/store pairs in matching code; data addresses).

Usage (repo root):
  python -I tools/match_disc.py ac1-eu ac1-us ADDR[:MODULE] ...
    MODULE is main (default for 800xxxxx below the engines), ov205.. or sc000.. (the
    first release's names); prints each address in the second release.
  python -I tools/match_disc.py ac1-eu ac1-us --check
    prints, per module pair, how much matched and the second release's load address.
Module pairs and load addresses come from config/<disc>/game.txt (`module` lines).
"""
from __future__ import annotations

import difflib
import hashlib
import json
import struct
import sys
from collections import Counter
from pathlib import Path
from typing import NamedTuple

ROOT = Path(__file__).resolve().parent.parent


class Block(NamedTuple):
    a: int
    b: int
    size: int


def words(path: Path) -> list[int]:
    d = path.read_bytes()
    return list(struct.unpack("<%dI" % (len(d) // 4), d[: len(d) // 4 * 4]))


def mask(v: int) -> int:
    op = v >> 26
    if op in (2, 3):
        return v & 0xFC000000
    if op == 0:
        return v
    return v & 0xFFFF0000


def game_txt(disc: str) -> dict:
    vals, mods = {}, []
    for line in (ROOT / "config" / disc / "game.txt").read_text(encoding="utf-8").splitlines():
        line = line.split("#")[0].split()
        if not line:
            continue
        if line[0] == "module":       # module NAME FILE LOAD_ADDRESS
            mods.append((line[1], line[2], int(line[3], 16)))
        elif len(line) > 1:
            vals[line[0]] = " ".join(line[1:])
    return {"vals": vals, "mods": mods}


class Module:
    def __init__(self, disc: str, file: str, base: int):
        self.path = ROOT / "build" / disc / file
        self.w = words(self.path)
        self.skip = 0x800 if file.startswith("disc/") else 0    # PS-X EXE header
        self.base = base

    def addr(self, i: int) -> int:
        return self.base + i * 4 - self.skip

    def index(self, a: int) -> int:
        return (a - self.base + self.skip) // 4

    def has(self, a: int) -> bool:
        return 0 <= self.index(a) < len(self.w)


class Pair:
    def __init__(self, a: Module, b: Module):
        self.a, self.b = a, b
        # the comparison takes minutes: kept in build/<disc>/match/ until either file changes
        key = hashlib.sha1(a.path.read_bytes() + b.path.read_bytes()).hexdigest()[:16]
        cache = ROOT / "build" / b.path.relative_to(ROOT / "build").parts[0] / "match" / f"{a.path.name}-{key}.json"
        if cache.exists():
            self.blocks = [Block(*m) for m in json.loads(cache.read_text())]
        else:
            sm = difflib.SequenceMatcher(None, [mask(v) for v in a.w], [mask(v) for v in b.w], autojunk=False)
            self.blocks = [Block(m.a, m.b, m.size) for m in sm.get_matching_blocks() if m.size >= 4]
            cache.parent.mkdir(parents=True, exist_ok=True)
            cache.write_text(json.dumps([list(m) for m in self.blocks]))
        self.matched = sum(m.size for m in self.blocks)
        self.calls = {}     # calls to this overlay's own functions, filled by data_votes

    def code(self, a: int):
        """The second release's address of the instruction at a, or None."""
        i = self.a.index(a)
        for m in self.blocks:
            if m.a <= i < m.a + m.size:
                return self.b.addr(m.b + i - m.a)
        return None

    def pairs(self):
        for m in self.blocks:
            for k in range(m.size):
                yield m.a + k, m.b + k

    def data_votes(self, votes: dict) -> None:
        """For every lui/low pair building an address in matching code: votes[a][b] += 1."""
        def built(w, i, n=8):
            out = []
            v = w[i]
            if v >> 26 != 0x0F:
                return out
            rt, hi = (v >> 16) & 31, (v & 0xFFFF) << 16
            for j in range(i + 1, min(i + n, len(w))):
                u = w[j]
                op, rs = u >> 26, (u >> 21) & 31
                if rs == rt and op in (0x09, 0x0D) or rs == rt and 0x20 <= op <= 0x2E:
                    lo = u & 0xFFFF
                    full = (hi | lo) if op == 0x0D else (hi + (lo - 0x10000 if lo & 0x8000 else lo)) & 0xFFFFFFFF
                    out.append((j, full))
                    if op in (0x09, 0x0D) and ((u >> 16) & 31) == rt:
                        break
                if op not in (0x09, 0x0D) and not 0x20 <= op <= 0x2E and ((u >> 16) & 31) == rt and op != 0:
                    break
            return out
        A, B = self.a.w, self.b.w
        amap = dict(self.pairs())
        for i, k in amap.items():
            if A[i] >> 26 != 0x0F:
                continue
            bb = dict(built(B, k))
            for j, full in built(A, i):
                kj = amap.get(j)
                if kj is not None and kj in bb:
                    votes.setdefault(full, Counter())[bb[kj]] += 1
        # gp-relative accesses (small globals)
        ga, gb = self.a.gp, self.b.gp
        if ga and gb:
            for i, k in amap.items():
                u, v = A[i], B[k]
                op = u >> 26
                if (u >> 21) & 31 == 28 and (v >> 21) & 31 == 28 and v >> 26 == op and (op == 0x09 or 0x20 <= op <= 0x2E):
                    sa = (u & 0xFFFF) - (0x10000 if u & 0x8000 else 0)
                    sb = (v & 0xFFFF) - (0x10000 if v & 0x8000 else 0)
                    votes.setdefault((ga + sa) & 0xFFFFFFFF, Counter())[(gb + sb) & 0xFFFFFFFF] += 1
        # jal targets
        for i, k in amap.items():
            if A[i] >> 26 == 3 and B[k] >> 26 == 3:
                ta = 0x80000000 | (A[i] & 0x3FFFFFF) << 2
                tb = 0x80000000 | (B[k] & 0x3FFFFFF) << 2
                # calls inside an overlay count for that overlay only (overlays share addresses)
                own = self.calls if self.a.has(ta) and self.a.skip == 0 else votes
                own.setdefault(ta, Counter())[tb] += 1


def find_gp(m: Module) -> int:
    """The gp value the program sets at start (lui gp / addiu gp)."""
    for i, v in enumerate(m.w[:-1]):
        if v >> 16 == 0x3C1C and m.w[i + 1] >> 16 == 0x279C:
            lo = m.w[i + 1] & 0xFFFF
            return ((v & 0xFFFF) << 16) + lo - (0x10000 if lo & 0x8000 else 0)
    return 0


def load(d1: str, d2: str, only=None):
    g1, g2 = game_txt(d1), game_txt(d2)
    gps = []
    for g, d in ((g1, d1), (g2, d2)):
        main = next(Module(d, f, b) for n, f, b in g["mods"] if n == "main")
        gps.append(find_gp(main))
    m2 = {n: (f, b) for n, f, b in g2["mods"]}
    pairs = {}
    for name, f, base in g1["mods"]:
        if only and name not in only:
            continue
        if name not in m2:
            continue
        f2, b2 = m2[name]
        a, b = Module(d1, f, base), Module(d2, f2, b2)
        a.gp, b.gp = gps
        pairs[name] = Pair(a, b)
    return pairs


def main(argv):
    if len(argv) < 4:
        raise SystemExit(__doc__)
    d1, d2 = argv[1], argv[2]
    if argv[3] == "--check":
        for name, p in load(d1, d2).items():
            print(f"{name}: {p.matched} of {len(p.a.w)} words match ({p.b.path.name} at {p.b.base:08X})")
        return
    want = []
    for s in argv[3:]:
        a, _, m = s.partition(":")
        want.append((int(a, 16), m or "main"))
    pairs = load(d1, d2)   # every pair: an address is often built in other modules
    votes = {}
    for p in pairs.values():
        p.data_votes(votes)
    for a, m in want:
        p = pairs[m]
        c = p.code(a) if p.a.has(a) else None
        v = votes.get(a)
        best = v.most_common(2) if v else []
        print(f"{a:08X} {m}: code {c and f'{c:08X}'}  refs {', '.join(f'{x:08X} x{n}' for x, n in best) or '-'}")


if __name__ == "__main__":
    main(sys.argv)
