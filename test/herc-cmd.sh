#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
# Send one Hercules console command and print the log lines it produced.
#   ./herc-cmd.sh devlist
#   ./herc-cmd.sh "psw"
cd "$(dirname "$0")"
[ -p herc.fifo ] || { echo "not running"; exit 1; }
n=$(wc -l < hercules.log)
echo "$*" > herc.fifo
sleep ${WAIT:-0.5}
tail -n +$((n+1)) hercules.log
