#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
"""linux_sysroot.py <folder>: the headers and libraries of Ubuntu 22.04 (glibc 2.35) with GCC 16's C++
library, to build on a newer system for older ones (cmake/LinuxPortable.cmake). No container, no
root, nothing installed: the packages are unpacked into the folder.

Every package is checked against the SHA-256 in its archive's index, and the index against the
archive's Release file. The Release files are checked with gpgv where Ubuntu's keys are installed
(--keyring), else they are trusted as downloaded."""
import argparse
import gzip
import hashlib
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from urllib.request import Request, urlopen

UBUNTU = "https://archive.ubuntu.com/ubuntu"
TOOLCHAIN = "https://ppa.launchpadcontent.net/ubuntu-toolchain-r/test/ubuntu"
# Later ones win. The C++ library comes from Ubuntu's own toolchain team.
SOURCES = [(UBUNTU, suite, part) for suite in ("jammy", "jammy-updates", "jammy-security")
           for part in ("main", "universe")] + [(TOOLCHAIN, "jammy", "main")]
WANTED = """libc6-dev libstdc++-16-dev uuid-dev libudev-dev libvulkan-dev libgl-dev libopengl-dev libglx-dev
    libegl-dev libx11-dev libxext-dev libxcursor-dev libxi-dev libxfixes-dev libxss-dev libxtst-dev
    libxrandr-dev libwayland-dev wayland-protocols libdecor-0-dev libxkbcommon-dev libdrm-dev libgbm-dev
    libasound2-dev libpulse-dev libsndio-dev libjack-jackd2-dev libdbus-1-dev libibus-1.0-dev""".split()
# Programs, documentation and the like that the headers and libraries only recommend in passing.
UNWANTED = re.compile(r"^(debconf.*|perl.*|python3?.*|libpython.*|dpkg.*|gcc-.*-base|.*-doc|bash|coreutils|"
                      r"systemd.*|init-system-helpers|libglib2\.0-dev-bin|gir1\..*|libgirepository.*|rpcsvc-proto|"
                      r"pkg-config|libc-dev-bin|dbus.*|adduser|passwd|libllvm.*|libgl1-mesa-dri)$")


def fetch(url):
    with urlopen(Request(url, headers={"User-Agent": "linux-sysroot"}), timeout=60) as response:
        return response.read()


def index(source, keyring):
    base, suite, part = source
    release = fetch(f"{base}/dists/{suite}/InRelease")
    if keyring and base == UBUNTU:
        with tempfile.NamedTemporaryFile() as signed:
            signed.write(release)
            signed.flush()
            subprocess.run(["gpgv", "--quiet", "--keyring", keyring, signed.name], check=True,
                           stderr=subprocess.DEVNULL)
    name = f"{part}/binary-amd64/Packages.gz"
    sums = release.decode().partition("\nSHA256:")[2]
    expected = re.search(r"^ ([0-9a-f]{64}) +\d+ " + re.escape(name) + "$", sums, re.M)[1]
    data = fetch(f"{base}/dists/{suite}/{name}")
    if hashlib.sha256(data).hexdigest() != expected:
        raise ValueError(f"{base} {suite} {part}: the package list differs from its Release file")
    for entry in gzip.decompress(data).decode().split("\n\n"):
        fields = dict(re.findall(r"^([A-Za-z0-9-]+): (.*)$", entry, re.M))
        if "Package" in fields:
            yield fields["Package"], dict(fields, base=base)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--keyring", help="ubuntu-archive-keyring.gpg")
    args = parser.parse_args()
    if args.folder.exists():
        parser.error(f"{args.folder} exists already")
    packages, provides = {}, {}
    with ThreadPoolExecutor(8) as pool:
        for found in pool.map(lambda source: list(index(source, args.keyring)), SOURCES):
            packages.update(found)
    for name, fields in packages.items():
        for other in re.findall(r"[a-z0-9][a-z0-9+.-]+(?=\s|,|$)", fields.get("Provides", "")):
            provides.setdefault(other, name)
    chosen, queue = {}, list(WANTED)
    while queue:
        name = queue.pop()
        name = name if name in packages else provides.get(name)
        if name is None or name in chosen or UNWANTED.match(name):
            continue
        chosen[name] = fields = packages[name]
        for group in re.split(r",\s*", fields.get("Depends", "")):
            if group:
                queue.append(re.match(r"[a-z0-9][a-z0-9+.-]+", group)[0])
    for name in WANTED:
        if name not in chosen:
            raise ValueError(f"No package {name}")

    args.folder.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.folder.parent) as temp:
        stage = Path(temp) / "root"
        stage.mkdir()

        def download(item):
            name, fields = item
            data = fetch(f"{fields['base']}/{fields['Filename']}")
            if hashlib.sha256(data).hexdigest() != fields["SHA256"]:
                raise ValueError(f"{name} differs from the package list")
            path = Path(temp) / f"{name}.deb"
            path.write_bytes(data)
            return path
        with ThreadPoolExecutor(8) as pool:
            files = list(pool.map(download, sorted(chosen.items())))
        for path in files:
            member = next(m for m in subprocess.check_output(["bsdtar", "-tf", path], text=True).split()
                          if m.startswith("data.tar"))
            data = subprocess.Popen(["bsdtar", "-xOf", path, member], stdout=subprocess.PIPE)
            subprocess.run(["bsdtar", "-xf", "-", "-C", stage], stdin=data.stdout, check=True)
            if data.wait():
                raise ValueError(f"Could not unpack {path.name}")
        # As on an installed system, where these are links into /usr; and links with a whole path
        # lead out of the folder.
        for name in ("lib", "lib64", "bin", "sbin"):
            old = stage / name
            if old.is_dir() and not old.is_symlink():
                shutil.copytree(old, stage / "usr" / name, symlinks=True, dirs_exist_ok=True)
                shutil.rmtree(old)
            (stage / "usr" / name).mkdir(exist_ok=True)
            old.unlink(missing_ok=True)
            old.symlink_to(f"usr/{name}")
        for path in stage.rglob("*"):
            if path.is_symlink() and (target := path.readlink()).is_absolute():
                path.unlink()
                path.symlink_to(Path("/".join([".."] * (len(path.relative_to(stage).parts) - 1)) or ".") /
                                target.relative_to("/"))
        shutil.rmtree(stage / "usr/share/doc", ignore_errors=True)
        (stage / "packages.txt").write_text("".join(
            f"{n} {f['Version']} {f['SHA256']}\n" for n, f in sorted(chosen.items())))
        stage.rename(args.folder)
    print(f"{len(chosen)} packages in {args.folder}")


if __name__ == "__main__":
    main()
