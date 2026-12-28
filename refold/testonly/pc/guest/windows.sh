#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# windows.sh: runs each line of commands.txt of windows_run (pc.bzl) in Wine and
# keeps the new files.
set -e
mkdir -p /tmp/home /tmp/run /tmp/work
chmod 700 /tmp/run
# The guest sets TMPDIR, with which Debian's Wine aborts: free(): invalid pointer.
unset TMPDIR
export HOME=/tmp/home XDG_RUNTIME_DIR=/tmp/run WINEDEBUG=-all
# No .NET and no web browser, which Wine would ask to install.
export WINEDLLOVERRIDES='mscoree,mshtml='
export PATH="$PATH:/usr/lib/wine"
cp /in/* /tmp/work
touch -d '2003-02-01 02:04:00' /tmp/work/*
cd /tmp/work
# Debian's Wine needs a zlib1.dll that is in another package's directory.
windows=$HOME/.wine/drive_c/windows
mkdir -p "$windows/system32" "$windows/syswow64"
cp /usr/x86_64-w64-mingw32/lib/zlib1.dll "$windows/system32"
cp /usr/i686-w64-mingw32/lib/zlib1.dll "$windows/syswow64"
wine64 wineboot -i
# Wine only makes a console on a terminal, which script is. For that it needs
# /dev/pts.
mkdir -p /dev/pts
mount -t devpts -o ptmxmode=666 devpts /dev/pts
[ -e /dev/ptmx ] || ln -s pts/ptmx /dev/ptmx
# The keyboard. It stays open, because Wine's console ends where its input does.
mkfifo /tmp/keys
exec 3<>/tmp/keys
while IFS= read -r command <&4; do
  printf '@%s\r\n' "$command" >/tmp/command.cmd
  # Keys for a program that asks for one. Each command has a console and keys of
  # its own, because a program may take all that are there.
  printf '%16s' '' >&3
  script -qec 'wine64 cmd /c Z:\\tmp\\command.cmd' /tmp/output <&3 >/dev/null || {
    echo "$command ended with $?"
    tail -c 4000 /tmp/output
    exit 1
  }
done 4</in/commands.txt
for file in *; do
  [ -e "/in/$file" ] || cp "$file" /out/
done
