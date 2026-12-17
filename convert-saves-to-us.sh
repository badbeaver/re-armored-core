#!/bin/sh
# Copies your European saves (saves/card1.mcd, card2.mcd) for the US release into
# saves-us/. Your cards in saves/ are not changed. Run it from anywhere: sh convert-saves-to-us.sh
# An existing card in saves-us/ is never overwritten: move it away first.
cd "$(dirname "$0")" || exit 1
PY=python3
[ -x .venv/bin/python ] && PY=.venv/bin/python
command -v "$PY" >/dev/null 2>&1 || { echo "Python 3 is needed"; exit 1; }
mkdir -p saves-us
for c in card1 card2; do
    if [ ! -f saves/$c.mcd ]; then echo "saves/$c.mcd: not there, skipped"
    elif [ -e saves-us/$c.mcd ]; then echo "saves-us/$c.mcd already exists: move it away to convert again"
    else "$PY" -I tools/convert_saves.py us saves/$c.mcd saves-us/$c.mcd
    fi
done
