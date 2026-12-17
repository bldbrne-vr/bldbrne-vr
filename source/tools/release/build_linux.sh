#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
# The Linux counterpart of build_fast.cmd: the emulator with ThinLTO and renderer-only PGO
# (BBVR_PGO_SCOPE=VIDEO), Clang and LLD (tools/release/LINUX_PGO.md).
#   build_linux.sh [OFF|GENERATE|GENERATE_PLAY|USE|PLAY] [--portable] [--appimage <package> <out>]
# USE (the default): the logging build with tools/release/local/pgo/linux-log.profdata.
# PLAY: logging compiled out (BBVR_NO_LOGS), with linux-nolog.profdata, in its own folder.
# GENERATE / GENERATE_PLAY: the training builds for those two profiles.
# OFF: neither PGO nor ThinLTO.
# --portable: for older systems (glibc 2.35), cmake/LinuxPortable.cmake on the sysroot in
#   $BBVR_LINUX_SYSROOT (scripts/linux_sysroot.py makes it).
# --appimage <package> <out>: also an AppImage of the unpacked Linux package <package> with this
#   emulator laid over it (implies --portable; needs launcher/linux/package_appimage.sh).
# A profile is kept path-neutral and made local to this source folder before use (pgo_profile.sh).
set -euo pipefail
src=$(cd "$(dirname "$0")/../.." && pwd)
local=$src/tools/release/local
mode=${1:-USE}
[ $# -gt 0 ] && shift
portable=0 package="" appimage=""
while [ $# -gt 0 ]; do
    case $1 in
    --portable) portable=1; shift ;;
    --appimage) [ $# -ge 3 ] || { echo "--appimage <package> <out.AppImage>" >&2; exit 2; }
                package=$(cd "$2" && pwd); appimage=$(realpath -m "$3"); portable=1; shift 3 ;;
    *) sed -n '6p' "$0" | sed 's/^# //' >&2; exit 2 ;;
    esac
done
pgo=$mode nologs=OFF lto=ON dir=build-linux profile=""
case $mode in
OFF) pgo=OFF lto=OFF ;;
GENERATE) ;;
GENERATE_PLAY) pgo=GENERATE nologs=ON dir=build-linux-play ;;
USE) profile=$local/pgo/linux-log.profdata ;;
PLAY) pgo=USE nologs=ON dir=build-linux-play profile=$local/pgo/linux-nolog.profdata ;;
*) sed -n '6p' "$0" | sed 's/^# //' >&2; exit 2 ;;
esac
[ $portable = 1 ] && dir=$dir-portable
out=$local/$dir
args=(-G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
      -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld -DBBVR_THINLTO=$lto -DBBVR_NO_LOGS=$nologs
      -DENABLE_UPDATER=OFF -DENABLE_DISCORD_RPC=OFF -DBBVR_PGO=$pgo)
if [ -n "$profile" ]; then
    if [ ! -f "$profile" ]; then
        echo "Missing PGO profile: $profile" >&2
        echo "Put the path-neutral profile there (tools/release/LINUX_PGO.md), or build OFF." >&2
        exit 2
    fi
    # The profile made local to this folder: its file-local functions named by this checkout's paths.
    "$src/tools/release/pgo_profile.sh" localize "$profile" "$out/pgo-local.profdata" "$src"
    args+=(-DBBVR_PGO_PROFILE="$out/pgo-local.profdata")
fi
if [ $portable = 1 ]; then
    : "${BBVR_LINUX_SYSROOT:?Set BBVR_LINUX_SYSROOT to a folder made by scripts/linux_sysroot.py}"
    args+=(-DCMAKE_TOOLCHAIN_FILE="$src/cmake/LinuxPortable.cmake" -DBBVR_LINUX_SYSROOT="$BBVR_LINUX_SYSROOT")
fi
# Always configure: a previous OFF or GENERATE build must not silently persist.
cmake -S "$src" -B "$out" "${args[@]}"
cmake --build "$out" --target shadps4 --parallel
if [ -n "$appimage" ]; then
    packager=$src/launcher/linux/package_appimage.sh
    [ -x "$packager" ] || { echo "No AppImage packager here: $packager" >&2; exit 2; }
    over=$(mktemp -d)
    trap 'rm -rf "$over"' EXIT
    cp "$out/shadps4" "$over/"
    "$packager" "$package" "$appimage" "$over"
fi
echo "BUILD_OK mode=$mode PGO=$pgo ThinLTO=$lto Logs=$([ $nologs = ON ] && echo OFF || echo ON) portable=$portable${profile:+ profile=$profile}${appimage:+ appimage=$appimage}"
