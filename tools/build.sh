#!/bin/sh
# Configure and build on Linux with clang (packages needed: see README).
# Usage: tools/build.sh [debug|release]
set -e
config=${1:-debug}
cd "$(dirname "$0")/.."
cmake --preset linux
cmake --build --preset "linux-$config"
# The release build also puts the player's program next to game/ and saves/.
[ "$config" = release ] || exit 0
cp "build/linux/Release/Armored Core" .
echo 'Built "Armored Core"'
[ -d src/recomp/generated/acpp-us ] || exit 0
cp "build/linux/Release/Project Phantasma" .
echo 'Built "Project Phantasma"'
