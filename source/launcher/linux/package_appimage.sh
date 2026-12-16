#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
# Make one x86-64 AppImage of an unpacked Linux package, with its own Python and Tk.
#   package_appimage.sh <package folder> <output.AppImage> [<folder>]
# The files of the last folder are laid over the package: programs built anew.
# BBVR_DOWNLOADS keeps the three pinned downloads between runs.
set -euo pipefail
package=$(realpath "$1"); output=$(realpath -m "$2"); overlay=${3:+$(realpath "$3")}
downloads=$(realpath -m "${BBVR_DOWNLOADS:-${XDG_CACHE_HOME:-$HOME/.cache}/bbvr-appimage}")
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
mkdir -p "$downloads" "$(dirname "$output")"
fetch() { # file, SHA-256, address
    [[ -f "$downloads/$1" ]] || curl --fail --location --retry 3 -o "$downloads/$1" "$3"
    echo "$2  $downloads/$1" | sha256sum --check --quiet
}
fetch appimagetool-x86_64.AppImage e8c1169c4af66c3184d7ee110713d4be04befe671fa358e2c1591ee840553b03 \
    https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage
fetch runtime-x86_64 617aa77314d57c8b8e4fae9c3f0b35af7b30d5529cb69e98f64f92510ed98a46 \
    https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-x86_64
fetch python.tar.gz 611aa9224aa2888f72cb561e68938a16fd6fdfef92a2bbdaee439adf54b61dca \
    https://github.com/astral-sh/python-build-standalone/releases/download/20261211/cpython-3.13.18%2B20261211-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz
work=$(mktemp -d "$(dirname "$output")/appimage.XXXXXXXX"); trap 'rm -rf "$work"' EXIT
app="$work/AppDir"; mkdir "$app"
tar -xzf "$downloads/python.tar.gz" -C "$app"
# Only what the launcher uses: python3 has the interpreter in it (libpython is a second copy), and
# nothing is installed, compiled, tested or read from a terminal or a database.
lib="$app/python/lib/python3.13"
rm -rf "$app"/python/{include,share} "$app"/python/bin/*-config "$app"/python/lib/{pkgconfig,libpython3*,libncurses*,libpanel*,libform*,libmenu*} \
    "$lib"/{site-packages,ensurepip,idlelib,test,turtledemo,lib2to3,config-*,pydoc_data,sqlite3,curses,dbm,unittest} \
    "$lib"/lib-dynload/{_sqlite3,_dbm,_gdbm,_curses,_curses_panel,readline,_test*,_xxtestfuzz,xxlimited*}.*
cp -a "$package" "$app/app"
find "$app/app" -name __pycache__ -prune -exec rm -rf {} +
# The launcher's scripts are this source's, whatever the package was made from.
cp "$here/launcher.py" "$app/app/Bldbrne-VR"
for name in native_ui dialogs theme saves updates perf_scan desktop_shortcut; do cp "$here/$name.py" "$app/app/"; done
cp "$here/README.md" "$app/app/README-linux.md"
[[ -z "$overlay" ]] || cp -rL "$overlay/." "$app/app/"
strip "$app/app/shadps4"
chmod 755 "$app/app/Bldbrne-VR" "$app/app/shadps4"
# Function names of no use to a player. NVIDIA's and Real-ESRGAN's files stay as they were published.
find "$app" -type f \( -name '*.so' -o -name '*.so.*' -o -name 'python3.[0-9]*' -o -name 'bbvr-*' \) \
    ! -path '*/realesrgan/*' ! -name 'libnvidia-*' -exec strip --strip-unneeded {} +
(cd "$here" && python3 -B -c 'import pathlib, sys, package
stage = pathlib.Path(sys.argv[1]); (stage / "LINUX-RUNTIME.txt").write_text(package.runtime_requirements(stage))' "$app/app")
(cd "$app/app/benchmark" && sha256sum libbenchmark_xr.so | cut -d' ' -f1 > runtime.sha256)
cp "$app/app/theme/app-icon.png" "$app/bldbrne-vr.png"; ln -s bldbrne-vr.png "$app/.DirIcon"
cat > "$app/bldbrne-vr.desktop" <<'D'
[Desktop Entry]
Type=Application
Name=Bldbrne-VR
Exec=AppRun
Icon=bldbrne-vr
Terminal=false
Categories=Game;
D
# -E -s: the player's own Python settings and packages stay out. -B: the mount is read-only.
cat > "$app/AppRun" <<'R'
#!/bin/sh
here=$(dirname "$(readlink -f "$0")")
# This Python looks for the system's certificates in one place only; distributions have several.
if [ -z "${SSL_CERT_FILE:-}" ]; then
    for file in /etc/ssl/cert.pem /etc/ssl/certs/ca-certificates.crt /etc/pki/tls/certs/ca-bundle.crt /etc/ssl/ca-bundle.pem; do
        [ -r "$file" ] && export SSL_CERT_FILE="$file" && break
    done
fi
exec "$here/python/bin/python3" -E -s -B "$here/app/Bldbrne-VR" "$@"
R
chmod 755 "$app/AppRun"
if leaks=$(grep -rlaF -- "$HOME/" "$app"); then
    printf 'These files name the home folder of this computer:\n%s\n' "$leaks" >&2
    [[ ${BBVR_ALLOW_PATHS:-0} == 1 ]] || exit 1
fi
chmod +x "$downloads/appimagetool-x86_64.AppImage"
ARCH=x86_64 "$downloads/appimagetool-x86_64.AppImage" --appimage-extract-and-run --no-appstream \
    --comp zstd --mksquashfs-opt -Xcompression-level --mksquashfs-opt 22 \
    --runtime-file "$downloads/runtime-x86_64" "$app" "$work/out.AppImage"
mv "$work/out.AppImage" "$output"
sha256sum "$output"
