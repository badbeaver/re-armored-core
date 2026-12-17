"""Convert Armored Core saves on a memory card between the European and US releases.

The two releases write the same save data; only the file name on the card differs
(BESCES-00842A.. in Europe, BASCUS-94182A.. in the USA), and each game lists only its
own. This renames the saves in a memory card image (.mcd, 128 KB, as in saves/) and
writes a new image; the input is not changed. Saves of other games are left alone.

Usage:
  python -I tools/convert_saves.py us IN.mcd OUT.mcd     # European saves -> US
  python -I tools/convert_saves.py eu IN.mcd OUT.mcd     # US saves -> European
"""
import sys

NAMES = {"eu": b"BESCES-00842", "us": b"BASCUS-94182"}
CARD_SIZE = 128 * 1024
FRAME = 128          # directory frame: state, size, next block, file name, ..., XOR byte


def convert(card: bytes, to: str) -> tuple[bytes, int, int]:
    """Returns the new card, how many saves were renamed, and how many already had the name."""
    if len(card) != CARD_SIZE or card[:2] != b"MC":
        raise ValueError("not a PlayStation memory card image (128 KB, starting with MC)")
    new, old = NAMES[to], NAMES["eu" if to == "us" else "us"]
    d = bytearray(card)
    names = set()
    for i in range(1, 16):
        f = i * FRAME
        if d[f] & 0xF0 == 0x50:               # a file's first block, in use
            names.add(bytes(d[f + 10:f + 30]).split(b"\0")[0])
    done = already = 0
    for i in range(1, 16):
        f = i * FRAME
        if d[f] & 0xF0 != 0x50 or d[f + 10:f + 22] != old:
            already += d[f] & 0xF0 == 0x50 and d[f + 10:f + 22] == new
            continue
        name = new + bytes(d[f + 22:f + 30]).split(b"\0")[0]
        if name in names:                     # e.g. both an A from Europe and an A from the USA
            suffix = next(chr(c).encode() for c in range(ord("A"), ord("Z") + 1)
                          if new + chr(c).encode() not in names)
            name = new + suffix
        names.add(name)
        d[f + 10:f + 30] = name.ljust(20, b"\0")
        x = 0
        for b in d[f:f + 127]:
            x ^= b
        d[f + 127] = x
        done += 1
    return bytes(d), done, already


def main(argv):
    if len(argv) != 4 or argv[1] not in NAMES:
        raise SystemExit(__doc__)
    with open(argv[2], "rb") as fh:
        card = fh.read()
    try:
        out, done, already = convert(card, argv[1])
    except ValueError as e:
        raise SystemExit(f"{argv[2]}: {e}")
    with open(argv[3], "wb") as fh:
        fh.write(out)
    print(f"{done} save(s) converted for the {'US' if argv[1] == 'us' else 'European'} release"
          f"{f', {already} already were' if already else ''}: {argv[3]}")


if __name__ == "__main__":
    main(sys.argv)
