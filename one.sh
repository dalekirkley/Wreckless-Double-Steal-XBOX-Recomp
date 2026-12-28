#!/bin/sh
# Run one named copy at low resolution: one.sh name cpu seconds [VAR=value ...]; output goes to private/one_<name>/out.txt
cd "$(dirname "$0")"; N=$1; C=$2; T=$3; shift 3; mkdir -p private/one_$N; cd private/one_$N
env RT_MUTE=1 RT_SCALE=1 RT_HEIGHT=480 RT_CPU=$C RT_WATCH=$T "$@" timeout $((T+20)) ${EXE:-../../build/wreckless.exe} ../../../Wreckless.iso > out.txt 2>&1
echo "$N: exit $?, $(grep -c 'not answered' out.txt) unanswered; $(grep -E 'STOP|FAULT' out.txt | head -2 | cut -c1-120); last file: $(grep ' open ' out.txt | tail -1 | cut -c10-90)"
