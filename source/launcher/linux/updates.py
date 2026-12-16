# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Install official Linux releases side by side; the old version remains usable."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile
from urllib.request import Request, urlopen

API = "https://api.github.com/repos/bldbrne-vr/bldbrne-vr/releases/latest"
DOWNLOADS = "https://github.com/bldbrne-vr/bldbrne-vr/releases/download"
PORTABLE = "Bldbrne-VR-linux-portable.tar.gz"
APPIMAGE = "Bldbrne-VR-x86_64.AppImage"
MAX_BYTES = 2 << 30
AGENT = "Bldbrne-VR-launcher"


def numbers(version):
    """(0, 9, 82) of v0.9.82 or 0.9.82-linux1; None for a copy without a release number ("dev")."""
    match = re.match(r"v?([0-9]+(?:\.[0-9]+)+)", version.strip())
    return tuple(map(int, match[1].split("."))) if match else None


def newer(version, installed):
    """Whether a release is later than this copy. One that cannot tell its own version takes any."""
    mine, theirs = numbers(installed), numbers(version)
    if mine is None or theirs is None:
        return theirs is not None
    size = max(len(mine), len(theirs))
    return theirs + (0,) * (size - len(theirs)) > mine + (0,) * (size - len(mine))


def system_python():
    """Whether the portable package can open here: it runs on the system's Python and Tk."""
    python = shutil.which("python3")
    if not python:
        return False
    try:
        return subprocess.run([python, "-c", "import sys, tkinter; sys.exit(sys.version_info < (3, 12))"],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20).returncode == 0
    except (OSError, subprocess.SubprocessError):
        return False


def latest(appimage=False):
    """(version, asset): asset is (address, SHA-256, size), or None where the release has nothing
    for this copy. An AppImage takes the AppImage; the portable package only where it can open."""
    with urlopen(Request(API, headers={"Accept": "application/vnd.github+json",
                                      "User-Agent": AGENT}), timeout=20) as response:
        release = json.load(response)
    version = release["tag_name"]
    if not re.fullmatch(r"v?[0-9]+(?:\.[0-9]+){2,3}(?:-[A-Za-z0-9.-]+)?", version):
        raise ValueError("The release has an unexpected version.")
    assets = {asset["name"]: asset for asset in release["assets"]}
    for name in (APPIMAGE, PORTABLE) if appimage else (PORTABLE,):
        asset = assets.get(name)
        if asset is None or (appimage and name == PORTABLE and not system_python()):
            continue
        sha = (asset.get("digest") or "").removeprefix("sha256:")
        if not re.fullmatch("[a-f0-9]{64}", sha) or not 0 < asset["size"] <= MAX_BYTES:
            raise ValueError("The Linux download has no verifiable digest or size.")
        return version, (f"{DOWNLOADS}/{version}/{name}", sha, asset["size"])
    return version, None


def program(folder):
    """What starts the version in this folder."""
    image = folder / APPIMAGE
    return image if image.is_file() else folder / "Bldbrne-VR"


def check(folder, version):
    """Raises ValueError unless the version in this folder is whole and runs on this computer."""
    if not (folder / APPIMAGE).is_file():
        for name in ("Bldbrne-VR", "shadps4", "bbvr-prepare", "bbvr_patch.xml"):
            if not (folder / name).is_file():
                raise ValueError(f"Incomplete Linux release, missing {name}.")
        if (folder / "VERSION").read_text().strip().lstrip("v") != version.lstrip("v"):
            raise ValueError("Downloaded package version differs from release metadata.")
    # A release made on a newer distribution may need a newer glibc than this one has.
    names = [program(folder)] + [folder / "shadps4"] * (program(folder).name != APPIMAGE)
    for path in names:
        try:
            run = subprocess.run([str(path), "--help"], cwd=folder, capture_output=True, text=True,
                                 errors="replace", timeout=90)
        except (OSError, subprocess.SubprocessError) as exc:
            raise ValueError(f"{version} does not start on this computer: {exc}") from None
        if run.returncode:
            reason = (run.stderr.strip() or run.stdout.strip()).splitlines()[-1:] or [f"code {run.returncode}"]
            raise ValueError(f"{version} does not start on this computer: {reason[0]}")


def keep_settings(data, installed):
    """A copy of the player's settings from before another version opens (and may convert) them."""
    files = [p for p in (data / "launcher.json", data / "user/vr.ini", data / "user/config.json") if p.is_file()]
    if not files:
        return None
    root = data / "settings_backups"
    root.mkdir(parents=True, exist_ok=True)
    name = re.sub(r"[^A-Za-z0-9.-]", "_", installed) or "unknown"
    number = 1
    while (dest := root / f"{name}-{number}").exists():
        number += 1
    with tempfile.TemporaryDirectory(dir=root) as temp:
        stage = Path(temp) / "settings"
        stage.mkdir()
        for path in files:
            shutil.copy2(path, stage / path.name)
        stage.rename(dest)
    return dest


def unpack(tar, stage):
    stage.mkdir()
    with tarfile.open(tar, "r:gz") as archive:
        total = 0
        for i, member in enumerate(archive):
            path = Path(member.name)
            if path.is_absolute() or ".." in path.parts or not (member.isfile() or member.isdir()):
                raise ValueError("Release contains an unexpected file.")
            total += member.size
            if total > 4 * MAX_BYTES or i >= 20000:
                raise ValueError("Unpacked release exceeds size limits.")
            archive.extract(member, stage, filter="data")


def install(root, version, asset):
    """Downloads, verifies and tries a release, then puts it in root/<version>. One that is there
    already is tried again and used. Nothing else changes, whatever fails."""
    url, expected, size = asset
    image = url.endswith("/" + APPIMAGE)
    root.mkdir(parents=True, exist_ok=True)
    dest = root / version
    if dest.exists():
        try:
            check(dest, version)
            return dest
        except (OSError, ValueError):
            pass  # damaged since: replaced below, once its replacement is ready
    if shutil.disk_usage(root).free < size * (1 if image else 5) + (256 << 20):
        raise ValueError(f"Not enough free space in {root} for this update.")
    with tempfile.TemporaryDirectory(dir=root) as temp:
        temp = Path(temp)
        file = temp / "download"
        digest = hashlib.sha256()
        written = 0
        with urlopen(Request(url, headers={"User-Agent": AGENT}), timeout=60) as src, file.open("xb") as out:
            while chunk := src.read(1024 * 1024):
                written += len(chunk)
                if written > size:
                    raise ValueError("Download exceeded the published size.")
                digest.update(chunk)
                out.write(chunk)
        if written != size or digest.hexdigest() != expected:
            raise ValueError("Download failed release integrity verification.")
        stage = temp / "package"
        if image:
            stage.mkdir()
            file.rename(stage / APPIMAGE)
            (stage / APPIMAGE).chmod(0o755)
        else:
            unpack(file, stage)
        check(stage, version)
        if dest.exists():
            dest.rename(temp / "damaged")
        stage.rename(dest)
    return dest
