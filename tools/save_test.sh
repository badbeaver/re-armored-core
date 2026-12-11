#!/bin/sh
# Plays mission 1 headless and saves in the garage; checks the memory card has the save.
#   tools/save_test.sh OUTDIR [acrecomp options...]
# With --skip-intros 1 among the options the presses are moved 850 frames earlier
# (the menus come up that much sooner). AC_AUTOAIM keeps the player facing the enemy,
# so holding fire wins. Prints the card path and exits 1 if no save was written.
# The timings follow the game's own (emulated) time; if a change moves the end of the
# mission, the garage presses land on the wrong menu and no save is written: look at
# OUTDIR/f-*.bmp (every 100 frames) and set GARAGE_SHIFT (frames, negative = earlier)
# so that 6720 + GARAGE_SHIFT falls just after "You have new mail" appears. Above 1x
# the enhancements make the game's code take other paths and the mission ends sooner:
# GARAGE_SHIFT=-1000 at --scale 4 (with the default graphics options).
set -e
out=$1; shift
exe=${ACRECOMP:-build/clang-cl/Release/acrecomp.exe}
s=0
case " $* " in *" --skip-intros 1 "*) s=850 ;; esac
p() { echo "--press $(( $1 - s )):$2"; }
P="--press 320:cross"
[ $s = 0 ] && P="$P --press 1000:start --press 1150:start"
P="$P $(p 1300 cross) $(p 1440 down) $(p 1470 cross) $(p 1700 cross) $(p 1900 cross) $(p 2100 cross) $(p 2300 cross) $(p 2600 square:6000)"
g=${GARAGE_SHIFT:-0}
# fire until the loading screen after the mission (not into the garage menus)
fe=$((6500 + g)); [ $fe -gt 5900 ] && fe=5900
for f in $(seq 2650 100 $fe); do P="$P $(p $f triangle:4)"; done
# garage: dismiss the mail notice, turn the ring three steps to the save icon, save
P="$P $(p $((6720 + g)) cross) $(p $((6800 + g)) right) $(p $((6860 + g)) right) $(p $((6920 + g)) right)"
P="$P $(p $((7000 + g)) cross) $(p $((7200 + g)) cross)"
for f in 7300 7400 7500 7600; do P="$P $(p $((f + g)) cross)"; done
rm -rf "$out"; mkdir -p "$out/saves"
AC_AUTOAIM=1 "$exe" --boot build/disc/SCES_008.42 --cue "game/Armored Core (Europe).cue" --headless \
    --frames $((7900 + g - s)) --saves "$out/saves" --mute --stall 0 $P --shots 100 --dump "$out/f.bmp" "$@" 2>&1 | tail -1
echo "$out/saves/card1.mcd"
grep -a -q 'BESCES-00842' "$out/saves/card1.mcd" || { echo "no save on the card"; exit 1; }
