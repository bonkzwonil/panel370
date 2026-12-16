#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
# Stop the panel370 test system started by run-test.sh (only that one).
#
# Quirk: in daemon mode Hercules' final exit() deadlocks while the main
# thread is still blocked reading stdin (the fifo).  So: send "quit", wait
# for "HHC01412I Hercules terminated", then close the fifo writer (keeper)
# so stdin hits EOF and the process can finish exiting.
cd "$(dirname "$0")"
# running and not a zombie (an exited child of a non-reaping parent)
alive() { s=$(cat /proc/$1/status 2>/dev/null) && ! printf '%s\n' "$s" | grep -q '^State:.*Z'; }

pid=$(cat hercules.pid 2>/dev/null)
if [ -n "$pid" ] && alive "$pid"; then
    n=$(wc -l < hercules.log)
    echo "stop" > herc.fifo          # stop the CPU
    echo "quit" > herc.fifo
    i=0
    until tail -n +$((n+1)) hercules.log | grep -q HHC01412I || [ $i -ge 50 ]; do
        sleep 0.2; i=$((i+1))
    done
fi
[ -f keeper.pid ] && kill "$(cat keeper.pid)" 2>/dev/null   # EOF on stdin
if [ -n "$pid" ]; then
    i=0
    while alive "$pid" && [ $i -lt 25 ]; do sleep 0.2; i=$((i+1)); done
    if alive "$pid"; then
        echo "hercules $pid did not exit, killing it"; kill -9 "$pid"
    fi
fi
rm -f hercules.pid keeper.pid herc.fifo
echo "stopped"
