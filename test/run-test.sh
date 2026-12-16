#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
# Start the panel370 S/370 test system headless (Hercules daemon mode).
# Console commands: write lines into ./herc.fifo (see herc-cmd.sh).
# Output (incl. command responses): ./hercules.log
set -e
cd "$(dirname "$0")"
# HERC=<install prefix> selects a Hercules; default: the one on PATH
if [ -n "$HERC" ]; then
    BIN="$HERC/bin/"
    export LD_LIBRARY_PATH="$HERC/lib:$HERC/lib/hercules${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
else
    BIN=
fi
export HERCULES_RC=/dev/null

if [ -f hercules.pid ] && kill -0 "$(cat hercules.pid)" 2>/dev/null; then
    echo "already running (pid $(cat hercules.pid))"; exit 1
fi

[ -f ipltape.aws ] || python3 gen370.py
# test DASD: 4 x 3350, 10 cylinders, compressed (not in git)
mkdir -p dasd
for u in 130 131 132 133; do
    if [ ! -f dasd/d$u.cckd ]; then
        "${BIN}dasdinit" -z dasd/d$u.cckd 3350 TST$u 10 > dasd/init.log 2>&1 \
            || { cat dasd/init.log; echo "dasdinit failed"; exit 1; }
    fi
done
# fresh work tapes each start (tape/ is not in git)
mkdir -p tape
: > tape/t480.aws
: > tape/t481.aws
rm -f herc.fifo; mkfifo herc.fifo

# keeper holds the fifo open for writing so Hercules never sees EOF on stdin
nohup sleep 2147483647 > herc.fifo 2>/dev/null < /dev/null &
echo $! > keeper.pid
nohup "${BIN}hercules" -d -f test.cnf ${HERC_EXTRA_ARGS} \
       < herc.fifo > hercules.log 2>&1 &
echo $! > hercules.pid

# wait until Hercules reads commands from stdin, then IPL from the tape
i=0
until grep -q "HHC02260I.*<stdin>" hercules.log 2>/dev/null || [ $i -ge 50 ]; do
    sleep 0.2; i=$((i+1))
done
[ -n "$NOIPL" ] || echo "ipl 0580" > herc.fifo
echo "started: hercules pid $(cat hercules.pid), log $(pwd)/hercules.log"
