#!/bin/sh
# Translate the user's own executable again, rebuild, and show only problems.
cd "$(dirname "$0")"
python tools/recomp.py private/xbe/DSTEAL_US.xbe private/gen --overrides config/us.txt | head -2
cmd //c '.\build.cmd wreckless' > private/build.log 2>&1; echo "build exit $?"; grep -E "error|unresolved" private/build.log | sort -u | head -20
