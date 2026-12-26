#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
#
# Load a panel370.so (built with VGPIO=1) into a throw-away Hercules,
# start the panel, rmmod it while running, ldmod and start it again,
# quit with the module loaded, and check the log.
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
sed -e "s#^ldmod panel370\$#ldmod $SO#g" -e "s#^rmmod panel370\$#rmmod $SO#g" "$HERE/smoke.rc" > "$WORK/smoke.rc"
cp "$HERE/smoke.cnf" "$WORK/"
cd "$WORK"
rc=0
HERCULES_RC=smoke.rc timeout 120 "${BIN}hercules" -d -f smoke.cnf \
    < /dev/null > out.log 2>&1 || rc=$?
if [ $rc != 0 ]; then
    cat out.log
    case $rc in
        124) why=" (timeout)" ;;
        12[5-8]|[0-9]|[0-9][0-9]|1[01][0-9]|12[0-3]) why= ;;
        *) why=" (signal $((rc - 128)))" ;;
    esac
    echo "FAIL: hercules exit $rc$why"
    exit 1
fi

fail=0
check() { grep -q -- "$1" out.log || { echo "FAIL: missing: $1"; fail=1; }; }
check "panel370 .*: started (virtual GPIO"
check "panel370 .*: running, gpio=virtual, [1-9][0-9]* samples/s"
check "panel370: stopped and unloaded"
[ "$(grep -c 'panel370 .*: started (virtual GPIO' out.log)" = 2 ] || { echo "FAIL: no restart after reload"; fail=1; }
[ "$(grep -c 'panel370 .*: running, gpio=virtual, [1-9][0-9]* samples/s' out.log)" -ge 3 ] || { echo "FAIL: sampler after reload"; fail=1; }
if grep -q "HHC01523E" out.log; then echo "FAIL: rmmod refused"; fail=1; fi
check "HHC01603I quit"
check "HHC01422I Configuration released"
grep -E "panel370|HHC015" out.log
[ $fail = 0 ] && echo "SMOKE OK" || { echo "--- full log ---"; cat out.log; exit 1; }
