#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# dos.sh: runs RUN.BAT of dos_run (pc.bzl) in DOSBox and keeps the new files.
set -e
mkdir -p /tmp/home /tmp/c
export HOME=/tmp/home SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
cp /in/* /tmp/c
# DOS keeps times in steps of two seconds.
touch -d '1993-02-01 02:04:00' /tmp/c/*
dosbox -c 'mount c /tmp/c' -c 'c:' -c 'call RUN.BAT' -c exit
cd /tmp/c
for file in *; do
  [ -e "/in/$file" ] || cp "$file" /out/
done
