"""Armored Core `.T` archives: list, extract and classify entries.

Format (all little-endian):
  u16 count
  u16 offsets[count + 1]   sector (2048-byte) offsets; entry i spans
                           offsets[i] .. offsets[i+1]; equal offsets = empty entry
Sizes are whole sectors, so entries carry trailing padding.

Usage:
  python tools/tarc.py check   build/ac1-eu/disc            # validate every .T under a folder
  python tools/tarc.py list    FILE.T                # entries with a guessed type
  python tools/tarc.py extract FILE.T OUT_DIR
"""
from __future__ import annotations

import os
import struct
import sys

SECTOR = 2048


def parse(data: bytes) -> list[tuple[int, int]]:
    """Return (byte_offset, byte_size) per entry. Raises ValueError if not a .T archive."""
    if len(data) < 4:
        raise ValueError("too small")
    count = struct.unpack_from("<H", data, 0)[0]
    table_end = 2 + 2 * (count + 1)
    if count == 0 or table_end > len(data):
        raise ValueError("bad count")
    offs = struct.unpack_from(f"<{count + 1}H", data, 2)
    if any(b < a for a, b in zip(offs, offs[1:])):
        raise ValueError("offsets not increasing")
    if offs[0] * SECTOR < table_end:
        raise ValueError("first entry overlaps table")
    if offs[-1] * SECTOR > len(data):
        raise ValueError("last offset past end of file")
    return [(a * SECTOR, (b - a) * SECTOR) for a, b in zip(offs, offs[1:])]


def entries(path: str) -> list[bytes]:
    data = open(path, "rb").read()
    return [data[o:o + n] for o, n in parse(data)]


# --- classification -------------------------------------------------------

JR_RA = 0x03E00008


def code_stats(blob: bytes) -> dict:
    n = len(blob) // 4
    words = struct.unpack_from(f"<{n}I", blob)
    jr_ra = sum(1 for w in words if w == JR_RA)
    prologue = sum(1 for w in words if (w >> 16) == 0x27BD and (w & 0x8000))  # addiu sp,sp,-x
    jal = [((w & 0x03FFFFFF) << 2) | 0x80000000 for w in words if (w >> 26) == 3]
    return {"jr_ra": jr_ra, "prologue": prologue, "jal": jal}


def classify(blob: bytes) -> str:
    if not blob or not blob.strip(b"\0"):
        return "empty"
    head = struct.unpack_from("<I", blob, 0)[0] if len(blob) >= 4 else 0
    if head == 0x10 and len(blob) >= 8 and struct.unpack_from("<I", blob, 4)[0] in (0, 1, 2, 3, 8, 9):
        return "TIM"
    if head == 0x41:
        return "TMD"
    if blob[:4] == b"pBAV":
        return "VAB"
    if blob[:4] == b"pQES":
        return "SEQ"
    if blob[:8] == b"PS-X EXE":
        return "PSX-EXE"
    s = code_stats(blob)
    if s["jr_ra"] >= 4 and s["prologue"] >= 4:
        return "CODE"
    return "data"


def main(argv: list[str]) -> None:
    if len(argv) < 3 or argv[1] not in ("check", "list", "extract"):
        raise SystemExit(__doc__)
    cmd, target = argv[1], argv[2]
    if cmd == "check":
        ok = bad = 0
        for root, _, files in os.walk(target):
            for name in sorted(files):
                if not name.upper().endswith(".T"):
                    continue
                p = os.path.join(root, name)
                try:
                    es = parse(open(p, "rb").read())
                    ok += 1
                    print(f"ok   {p}: {len(es)} entries")
                except ValueError as e:
                    bad += 1
                    print(f"FAIL {p}: {e}")
        print(f"# {ok} ok, {bad} failed")
        return
    es = entries(target)
    if cmd == "list":
        for i, b in enumerate(es):
            kind = classify(b)
            extra = ""
            if kind == "CODE":
                s = code_stats(b)
                extra = f"  funcs~{s['prologue']}"
            print(f"{i:4}  {len(b):>9}  {kind}{extra}")
        return
    out = argv[3]
    os.makedirs(out, exist_ok=True)
    for i, b in enumerate(es):
        if b:
            with open(os.path.join(out, f"{i:04}.{classify(b).lower()}"), "wb") as f:
                f.write(b)


if __name__ == "__main__":
    main(sys.argv)
