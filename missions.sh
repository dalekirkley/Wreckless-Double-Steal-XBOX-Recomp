#!/bin/sh
# Start several missions at once and drive at random: missions.sh id... (0-9 = maps A01-A10, 10-19 = B01-B10)
cd "$(dirname "$0")"; S="150:10,230:1000,310:1000,390:1000,470:1000,550:1000,630:1000,710:1000,790:1000,870:1000"; k=0
for m in "$@"; do k=$((k+1)); sh one.sh mis$m $((k*2)) ${SECS:-62} RT_MISSION=$m RT_GAS=960 RT_BOT=$((m+40)) RT_SHOT=60 RT_PRESS="$S" & done; wait
for m in "$@"; do echo "$m: $(grep -c 'open.*map' private/one_mis$m/out.txt) $(grep -oE 'map[AB][0-9]+' private/one_mis$m/out.txt | sort -u | paste -sd,) $(grep -oE '[0-9.]+ frames/s' private/one_mis$m/out.txt | tail -5 | paste -sd'|')"; done
