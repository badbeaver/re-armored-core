"""Read a PS1 disc image (.cue + raw .bin) and list or extract its ISO9660 files.

Usage:
  python tools/disc.py list    "game/Armored Core (Europe).cue"
  python tools/disc.py extract "game/...cue"  build/ac1-eu/disc      # everything
  python tools/disc.py extract "game/...cue"  build/ac1-eu/disc SYSTEM.CNF
"""
from __future__ import annotations

import os
import re
import struct
import sys
from dataclasses import dataclass

RAW = 2352
USER = 2048
SYNC = b"\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00"


@dataclass
class Entry:
    path: str
    lba: int
    size: int
    is_dir: bool


class Disc:
    def __init__(self, cue_path: str):
        self.bin_path = self._bin_from_cue(cue_path)
        self.f = open(self.bin_path, "rb")
        self.sector_size = RAW if self._read_raw(16)[:12] == SYNC else USER

    @staticmethod
    def _bin_from_cue(cue_path: str) -> str:
        text = open(cue_path, encoding="utf-8", errors="replace").read()
        m = re.search(r'FILE\s+"([^"]+)"', text)
        if not m:
            raise SystemExit(f"no FILE line in {cue_path}")
        base = os.path.dirname(cue_path)
        path = os.path.join(base, m.group(1))
        if os.path.exists(path):
            return path
        # The .bin was renamed after the .cue was written: the .bin named like the .cue (as the
        # game does, cdrom.c), else the only .bin present.
        same = os.path.splitext(cue_path)[0] + ".bin"
        if os.path.exists(same):
            print(f"# note: cue names '{m.group(1)}', using '{os.path.basename(same)}'", file=sys.stderr)
            return same
        bins = [n for n in os.listdir(base or ".") if n.lower().endswith(".bin")]
        if len(bins) == 1:
            print(f"# note: cue names '{m.group(1)}', using '{bins[0]}'", file=sys.stderr)
            return os.path.join(base, bins[0])
        raise SystemExit(f"cue names '{m.group(1)}', which is not in {base or '.'}")

    def _read_raw(self, lba: int) -> bytes:
        self.f.seek(lba * RAW)
        return self.f.read(RAW)

    def sector(self, lba: int) -> bytes:
        """User data (2048 bytes) of a Mode 1 / Mode 2 Form 1 sector."""
        if self.sector_size == USER:
            self.f.seek(lba * USER)
            return self.f.read(USER)
        raw = self._read_raw(lba)
        mode = raw[15]
        off = 16 if mode == 1 else 24  # Mode 2 XA: 8-byte subheader
        return raw[off:off + USER]

    def read(self, lba: int, size: int) -> bytes:
        out = bytearray()
        n = (size + USER - 1) // USER
        for i in range(n):
            out += self.sector(lba + i)
        return bytes(out[:size])

    def pvd(self) -> bytes:
        d = self.sector(16)
        if d[1:6] != b"CD001":
            raise SystemExit("no ISO9660 primary volume descriptor at sector 16")
        return d

    def walk(self):
        root = self.pvd()[156:156 + 34]
        lba, size = struct.unpack_from("<I", root, 2)[0], struct.unpack_from("<I", root, 10)[0]
        yield from self._walk_dir(lba, size, "")

    def _walk_dir(self, lba: int, size: int, prefix: str):
        data = self.read(lba, size)
        pos = 0
        while pos < len(data):
            ln = data[pos]
            if ln == 0:  # padding to next sector
                pos = (pos // USER + 1) * USER
                continue
            rec = data[pos:pos + ln]
            e_lba = struct.unpack_from("<I", rec, 2)[0]
            e_size = struct.unpack_from("<I", rec, 10)[0]
            flags = rec[25]
            name_len = rec[32]
            name = rec[33:33 + name_len]
            pos += ln
            if name in (b"\x00", b"\x01"):
                continue
            name_s = name.decode("ascii", "replace").split(";")[0]
            path = f"{prefix}{name_s}"
            is_dir = bool(flags & 2)
            yield Entry(path, e_lba, e_size, is_dir)
            if is_dir:
                yield from self._walk_dir(e_lba, e_size, path + "/")


def main(argv: list[str]) -> None:
    if len(argv) < 3 or argv[1] not in ("list", "extract"):
        raise SystemExit(__doc__)
    disc = Disc(argv[2])
    pvd = disc.pvd()
    print(f"# image: {disc.bin_path} ({disc.sector_size}-byte sectors)")
    print(f"# volume: {pvd[40:72].decode('ascii', 'replace').strip()}")
    entries = list(disc.walk())
    if argv[1] == "list":
        for e in entries:
            kind = "<DIR>" if e.is_dir else f"{e.size:>10}"
            print(f"{kind:>10}  lba {e.lba:>6}  {e.path}")
        return
    out_dir = argv[3]
    wanted = set(argv[4:])
    for e in entries:
        if e.is_dir or (wanted and e.path not in wanted):
            continue
        dest = os.path.join(out_dir, *e.path.split("/"))
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with open(dest, "wb") as fo:
            fo.write(disc.read(e.lba, e.size))
        print(f"extracted {e.path} ({e.size} bytes)")


if __name__ == "__main__":
    main(sys.argv)
