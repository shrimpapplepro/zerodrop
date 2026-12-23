#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Post-install check, run on the CardputerZero (needs only od from coreutils):
#   sh check-installed.sh                 # checks the installed ZeroDrop binaries
#   sh check-installed.sh FILE...         # or any files you name
# Exits 1 unless every file is a Linux ELF64 little-endian AArch64 executable.
# Same rules as cmake/device-binary-check.cmake, which guards the build and .deb.
set -u

[ $# -gt 0 ] || set -- /usr/bin/zerodrop /usr/lib/zerodrop/zerodrop-daemon
status=0
for f in "$@"; do
    if [ ! -f "$f" ]; then
        echo "FAIL $f: missing"; status=1; continue
    fi
    # bytes 0-3 magic, 4 class, 5 data, 7 OS/ABI, 16-17 e_type, 18-19 e_machine
    h=$(od -An -tx1 -N20 "$f" | tr -d ' \n')
    case $h in
        7f454c46*) ;;
        cffaedfe*|cefaedfe*|feedfacf*|feedface*|cafebabe*|bebafeca*)
            echo "FAIL $f: Mach-O (macOS) binary"; status=1; continue ;;
        *)  echo "FAIL $f: not an ELF file (magic ${h%"${h#????????}"})"; status=1; continue ;;
    esac
    class=$(echo "$h" | cut -c9-10); data=$(echo "$h" | cut -c11-12)
    osabi=$(echo "$h" | cut -c15-16); etype=$(echo "$h" | cut -c33-36)
    mach=$(echo "$h" | cut -c37-40)
    if [ "$class" != 02 ]; then why="32-bit ELF"
    elif [ "$data" != 01 ]; then why="big-endian ELF"
    elif [ "$mach" != b700 ]; then why="ELF for e_machine 0x$mach, not AArch64"
    elif [ "$osabi" != 00 ] && [ "$osabi" != 03 ]; then why="ELF OS/ABI 0x$osabi"
    elif [ "$etype" != 0200 ] && [ "$etype" != 0300 ]; then why="ELF type 0x$etype, not executable"
    else echo "ok   $f"; continue
    fi
    echo "FAIL $f: $why"; status=1
done
exit $status
