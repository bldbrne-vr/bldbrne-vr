# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Install official Linux portable releases side by side; the old version remains usable."""
import hashlib
import json
from pathlib import Path
import re
import tarfile
import tempfile
from urllib.request import Request, urlopen

API = "https://api.github.com/repos/bldbrne-vr/bldbrne-vr/releases/latest"
ASSET = "Bldbrne-VR-linux-portable.tar.gz"
MAX_BYTES = 2 << 30


def latest():
    with urlopen(Request(API, headers={"Accept": "application/vnd.github+json",
                                      "User-Agent": "Bldbrne-VR-launcher"}), timeout=20) as response:
        release = json.load(response)
    version = release["tag_name"]
    if not re.fullmatch(r"v?[0-9]+(?:\.[0-9]+){2,3}(?:-[A-Za-z0-9.-]+)?", version):
        raise ValueError("The release has an unexpected version.")
    for asset in release["assets"]:
        if asset["name"] == ASSET:
            sha = (asset.get("digest") or "").removeprefix("sha256:")
            if not re.fullmatch("[a-f0-9]{64}", sha) or not 0 < asset["size"] <= MAX_BYTES:
                raise ValueError("The Linux download has no verifiable digest or size.")
            url = f"https://github.com/bldbrne-vr/bldbrne-vr/releases/download/{version}/{ASSET}"
            return version, (url, sha, asset["size"])
    return version, None


def install(root, version, asset):
    url, expected, size = asset
    root.mkdir(parents=True, exist_ok=True)
    dest = root / version
    if dest.exists():
        raise ValueError(f"This release is already installed at {dest}.")
    with tempfile.TemporaryDirectory(dir=root) as temp:
        temp = Path(temp)
        tar = temp / "release.tar.gz"
        digest = hashlib.sha256()
        written = 0
        with urlopen(Request(url, headers={"User-Agent": "Bldbrne-VR-launcher"}), timeout=60) as src, tar.open("xb") as out:
            while chunk := src.read(1024 * 1024):
                written += len(chunk)
                if written > size:
                    raise ValueError("Download exceeded the published size.")
                digest.update(chunk)
                out.write(chunk)
        if written != size or digest.hexdigest() != expected:
            raise ValueError("Download failed release integrity verification.")
        stage = temp / "package"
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
        for name in ("Bldbrne-VR", "shadps4", "bbvr-prepare", "bbvr_patch.xml"):
            if not (stage / name).is_file():
                raise ValueError(f"Incomplete Linux release, missing {name}.")
        if (stage / "VERSION").read_text().strip().lstrip("v") != version.lstrip("v"):
            raise ValueError("Downloaded package version differs from release metadata.")
        stage.rename(dest)
    return dest
