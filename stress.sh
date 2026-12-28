#!/bin/sh
# Play the first mission until its clock runs out, in several copies at once. RT_STRESS (microseconds) provokes races.
cd "$(dirname "$0")" ; EXE=${EXE:-$PWD/build/wreckless.exe}; ISO=${ISO:-$PWD/../Wreckless.iso}; n=0
for us in ${@:-0 200 400}; do n=$((n+1)); mkdir -p private/stress$n; (cd private/stress$n; rm -f shot_*
  RT_MUTE=1 RT_SCALE=${SCALE:-1} RT_HEIGHT=480 RT_BOT=${BOT:+$((BOT+n))} RT_STRESS=$us RT_CPU=$((n*2)) RT_WATCH=${SECS:-200} RT_SHOT=${SHOT:-600} RT_GAS=${GAS:-790} RT_PRESS="${PRESS:-150:10,230:1000,310:1000,390:1000,470:1000,550:1000,630:1000,710:1000}" timeout $((${SECS:-200}+20)) "$EXE" "$ISO" > out.txt 2>&1
  echo "stress $us: exit $?, $(grep -cE 'not answered' out.txt) unanswered"; grep -E "STOP|FAULT" out.txt | head -3) & done; wait
