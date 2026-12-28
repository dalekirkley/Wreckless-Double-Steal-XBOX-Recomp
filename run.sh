#!/bin/sh
# Boot the native build for SECS seconds, then print thread stacks and the end of its log.
cd "$(dirname "$0")" && mkdir -p private/run && cd private/run
if [ "${TRACE-1}" = 1 ]; then export RT_TRACE=1; fi
RT_WATCH=${SECS:-4} timeout 60 ../../build/wreckless.exe "${ISO:-../../../Wreckless.iso}" > out.txt 2>&1
echo "run exit $? ($(wc -l < out.txt) log lines)"; tail -${LINES_OUT:-30} out.txt | cut -c1-${WIDTH:-200}
