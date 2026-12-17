#!/bin/sh
# Builds Re-Armored Core from your own disc: one command from a fresh copy to "Armored Core".
#
# Checks that the tools are installed, finds your disc image in game/, then extracts the game's
# code from it, splits and recompiles it to C and builds the program. Takes about 15 minutes.
# Safe to run again. Needs the packages in the README (clang, cmake, ninja, python3-venv and
# the development files SDL builds against) and your disc image (.cue + .bin) in game/ (supported
# discs: config/*/game.txt).
#
# Usage: sh tools/setup.sh
set -e
cd "$(dirname "$0")/.."

fail() { printf '\n%s\n' "$*" >&2; exit 1; }
step() { printf '\n== %s\n' "$*"; }
if command -v pacman >/dev/null 2>&1; then
INSTALL='sudo pacman -S --needed clang cmake ninja git python pkgconf libx11 libxext libxrandr libxcursor libxi libxss libxfixes libxtst wayland libxkbcommon libdecor mesa alsa-lib libpulse pipewire systemd-libs dbus'
else
INSTALL='sudo apt install clang cmake ninja-build git python3-venv pkg-config libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxfixes-dev libxtst-dev libwayland-dev libxkbcommon-dev libdecor-0-dev libegl-dev libgl-dev libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev'
fi

step "Checking the tools"
missing=
for t in clang clang++ cmake ninja python3 pkg-config; do command -v $t >/dev/null 2>&1 || missing="$missing $t"; done
[ -z "$missing" ] || fail "Missing:$missing. Install everything needed with:

  $INSTALL

(other distributions: the same tools and the X11, Wayland, OpenGL, ALSA, PulseAudio,
PipeWire, udev and D-Bus development packages)."
for p in x11 wayland-client egl alsa; do
    pkg-config --exists $p || fail "The development files for $p are missing. Install everything needed with:

  $INSTALL"
done

step "Finding your disc in game/"
ls game/*.cue >/dev/null 2>&1 || fail "No disc image found. Put the .cue and .bin files of your Armored Core disc in the game folder."
if ! .venv/bin/python -m pip --version >/dev/null 2>&1; then
    echo "Setting up Python packages (.venv)"
    rm -rf .venv   # (left half made by a failed try)
    python3 -m venv .venv || fail "Could not make a Python environment. Install everything needed with:

  $INSTALL"
fi
PY=.venv/bin/python
$PY -m pip install -q --disable-pip-version-check -r requirements.txt
# the supported discs: config/<disc>/game.txt names each one's volume ID
# every supported disc in game/ is built in; the program plays whichever is there
found=
for c in game/*.cue; do
    vol=$($PY -I tools/disc.py list "$c" 2>/dev/null | sed -n 's/^# volume: //p')
    disc=
    for g in config/*/game.txt; do
        if [ -n "$vol" ] && grep -qE "^volume[[:space:]]+$vol\$" "$g"; then disc=$(basename "$(dirname "$g")"); break; fi
    done
    if [ -z "$disc" ]; then echo "Not a supported disc: $c"; continue; fi
    case " $found " in *" $disc "*) continue ;; esac
    found="$found $disc"
    echo "Disc: $c ($disc)"
    eval "cue_$(echo $disc | tr - _)=\$c"
done
[ -n "$found" ] || fail "None of the disc images in game/ is supported. Supported so far: $(sed -n 's/^volume[[:space:]]*//p' config/*/game.txt | tr '\n' ' ')"

for disc in $found; do
    eval "cue=\$cue_$(echo $disc | tr - _)"
    step "Extracting the game's files ($disc)"
    $PY -I tools/disc.py extract "$cue" build/$disc/disc
    $PY -I tools/tarc.py extract build/$disc/disc/GG/COM/FDAT.T build/$disc/fdat
    $PY -I tools/make_scene_configs.py build/$disc/fdat config/$disc/scene

    step "Splitting the code into functions ($disc)"
    for c in config/$disc/main.yaml config/$disc/engine20*.yaml config/$disc/scene/*.yaml; do
        printf '\r%s   ' "$c"
        $PY -I -m splat split "$c" >/dev/null 2>&1 || fail "Splitting $c failed. Run: $PY -I -m splat split $c"
    done
    echo

    step "Recompiling to C ($disc)"
    $PY -I tools/recompile.py $disc
done

step "Building (the longest step)"
sh tools/build.sh release

printf '\nDone. Start the game with "./Armored Core" in this folder.\n'
