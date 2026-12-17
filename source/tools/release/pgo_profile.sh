#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
# Linux PGO profiles that work on any computer (tools/release/LINUX_PGO.md).
#   pgo_profile.sh neutral  <recorded.profdata> <out.profdata> <source folder it was built from>
#   pgo_profile.sh localize <neutral.profdata>  <out.profdata> <source folder to build from>
# Clang names a file-local function in a profile by its source file's full path (no prefix map
# changes that, Clang 23), so a recorded profile carries the recording computer's folders, and on
# another computer those functions (about 30% of them) never match. `neutral` puts @BBVR_SOURCE@ in
# place of the source folder; `localize` puts the builder's own source folder back. Both go through
# llvm-profdata's text form: counts, hashes and value profiles stay exactly as recorded.
set -euo pipefail
usage() { sed -n '5,6p' "$0" | sed 's/^# //' >&2; exit 2; }
[ $# -eq 4 ] || usage
action=$1 in=$2 out=$3 src=$(cd "$4" && pwd)/
profdata=${LLVM_PROFDATA:-llvm-profdata}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$profdata" merge --text -o "$work/in.txt" "$in"
case $action in
neutral)
    # (`#` as the separator: a source folder never has one in its path here, and a profile never
    # has the placeholder before this.)
    sed "s#${src}#@BBVR_SOURCE@/#g" "$work/in.txt" > "$work/out.txt"
    if grep -q '^/' "$work/out.txt"; then
        echo "pgo_profile.sh: a function name still starts with an absolute path:" >&2
        grep -m 3 '^/' "$work/out.txt" >&2
        exit 1
    fi
    ;;
localize)
    sed "s#@BBVR_SOURCE@/#${src}#g" "$work/in.txt" > "$work/out.txt"
    ;;
*)
    usage
    ;;
esac
mkdir -p "$(dirname "$out")"
"$profdata" merge -o "$out" "$work/out.txt"
echo "pgo_profile.sh: $action -> $out ($("$profdata" show "$out" | grep -m1 'Total functions'))"
