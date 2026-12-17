#!/usr/bin/env bash
# Reassemble a splat-split module and check it matches the original byte for byte.
# Run in WSL from the repo root:  DISC=ac1-eu bash tools/split_build.sh main|engine205|scene000 ...
set -euo pipefail
AS="mips-linux-gnu-as -EL -march=r3000 -mtune=r3000 -no-pad-sections -G0 -Iinclude"
LD="mips-linux-gnu-ld -EL"
OBJCOPY=mips-linux-gnu-objcopy

DISC=${DISC:-ac1-eu}
B=build/$DISC
EXE=$(sed -n 's/^exe[[:space:]]*//p' config/$DISC/game.txt)
declare -A TARGET=(
  [main]=$B/disc/$EXE
  [engine205]=$B/fdat/0205.code
  [engine206]=$B/fdat/0206.code
  [engine207]=$B/fdat/0207.code
  [engine208]=$B/fdat/0208.code
)

status=0
for m in "$@"; do
  root="$B/split/$m"
  [ -d "$root" ] || { echo "$m: not split yet (run splat split config/$DISC/$m.yaml)"; status=1; continue; }
  (
    cd "$root"
    find asm -name '*.s' | while read -r s; do
      o="build/${s%.s}.o"
      mkdir -p "$(dirname "$o")"
      $AS -o "$o" "$s"
    done
    $LD -T "$m.ld" -T undefined_syms_auto.txt -T undefined_funcs_auto.txt \
        -Map "build/$m.map" --no-check-sections -o "build/$m.elf"
    $OBJCOPY -O binary "build/$m.elf" "build/$m.bin"
  )
  target="${TARGET[$m]:-}"
  if [ -z "$target" ] && [[ $m =~ ^scene([0-9]+)$ ]]; then target=$(printf "$B/fdat/%04d.code" $((10#${BASH_REMATCH[1]}))); fi
  want=$(sha1sum < "$target" | cut -d' ' -f1)
  got=$(sha1sum < "$root/build/$m.bin" | cut -d' ' -f1)
  if [ "$want" = "$got" ]; then
    echo "$m: OK (matches, sha1 $got)"
  else
    echo "$m: MISMATCH (want $want, got $got; sizes $(stat -c%s "$target") vs $(stat -c%s "$root/build/$m.bin"))"
    status=1
  fi
done
exit $status
