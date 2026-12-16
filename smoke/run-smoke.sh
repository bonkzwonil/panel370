#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
#
# Load a panel370.so (built with VGPIO=1) into a throw-away Hercules,
# start and stop the panel, refuse rmmod, quit, and check the log.
#
#   smoke/run-smoke.sh path/to/panel370.so [hercules-prefix]
#
# Without a prefix the hercules on PATH is used.
set -e
SO=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
HERE=$(cd "$(dirname "$0")" && pwd)
if [ -n "$2" ]; then
    BIN="$2/bin/"
    export LD_LIBRARY_PATH="$2/lib:$2/lib/hercules${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
else
    BIN=
fi
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
sed -e "s#^ldmod panel370\$#ldmod $SO#" -e "s#^rmmod panel370\$#rmmod $SO#" "$HERE/smoke.rc" > "$WORK/smoke.rc"
cp "$HERE/smoke.cnf" "$WORK/"
cd "$WORK"
HERCULES_RC=smoke.rc timeout 120 "${BIN}hercules" -d -f smoke.cnf \
    < /dev/null > out.log 2>&1 || { cat out.log; echo "FAIL: hercules exit $?"; exit 1; }

fail=0
check() { grep -q -- "$1" out.log || { echo "FAIL: missing: $1"; fail=1; }; }
check "panel370 .*: started (virtual GPIO"
check "panel370 .*: running, gpio=virtual, [1-9][0-9]* samples/s"
check "panel370 .*: stopped"
check "HHC01523E"            # rmmod refused while Hercules runs
check "HHC01603I quit"
grep -E "panel370|HHC01523E" out.log
[ $fail = 0 ] && echo "SMOKE OK" || { echo "--- full log ---"; cat out.log; exit 1; }
