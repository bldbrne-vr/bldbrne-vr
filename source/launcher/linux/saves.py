# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Linux launcher backup and restore of Bloodborne save folders."""
from datetime import datetime, timezone
import json
from pathlib import Path
import shutil
import tempfile

TITLES = {"CUSA00207", "CUSA00208", "CUSA00299", "CUSA00900", "CUSA01363",
          "CUSA03014", "CUSA03023", "CUSA03173"}


def folders(home):
    if not home.is_dir():
        return []
    return sorted(path.relative_to(home) for user in home.iterdir()
                  if user.name.isascii() and user.name.isdecimal() and user.is_dir()
                  and not user.is_symlink() and not (user / "savedata").is_symlink()
                  for title in TITLES if (path := user / "savedata" / title).is_dir()
                  and not path.is_symlink())


def fingerprint(home):
    files = []
    for folder in folders(home):
        for path in sorted((home / folder).rglob("*")):
            if path.is_symlink() or not (path.is_dir() or path.is_file()):
                raise ValueError(f"Save contains a link or special file: {path}")
            if path.is_file():
                info = path.stat()
                files.append([str(path.relative_to(home)), info.st_size, info.st_mtime_ns])
    return files


def history(root):
    if not root.exists():
        return []
    return sorted((p for p in root.glob("snapshot-*") if not p.is_symlink() and
                   p.is_dir() and (p / "files.json").is_file()), reverse=True)


def backup(home, root):
    home, root = home.resolve(), root.resolve()
    if root.is_relative_to(home) or home.is_relative_to(root):
        raise ValueError("Choose separate save and backup directories.")
    files = fingerprint(home)
    if not files:
        return None
    existing = history(root)
    if existing and json.loads((existing[0] / "files.json").read_text()) == files:
        return existing[0]
    root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=root, prefix=".staging-") as name:
        stage = Path(name) / "copy"
        for folder in folders(home):
            shutil.copytree(home / folder, stage / folder, symlinks=True)
        if fingerprint(stage) != files or fingerprint(home) != files:
            raise ValueError("Saves changed during backup. Close the game and retry.")
        (stage / "files.json").write_text(json.dumps(files))
        target = root / ("snapshot-" + datetime.now(timezone.utc).strftime("%Y%m%d-%H%M%S-%f"))
        stage.rename(target)
    for old in [p for p in history(root) if p != target][9:]:
        shutil.rmtree(old)
    return target


def restore(home, root, source):
    if source not in history(root) or not source.resolve().is_relative_to(root.resolve()):
        raise ValueError("Select a complete backup from this launcher.")
    if fingerprint(source) != json.loads((source / "files.json").read_text()):
        raise ValueError("This backup is incomplete or changed.")
    home.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=home, prefix=".restore-") as temp:
        stage = Path(temp)
        saves = folders(source)
        for folder in saves:
            parent = (home / folder).parent
            if parent.resolve() != home.resolve() / folder.parent or (home / folder).is_symlink():
                raise ValueError("The save destination contains a redirected path.")
            shutil.copytree(source / folder, stage / "new" / folder)
        backup(home, root)
        replaced = []
        try:
            for folder in saves:
                dest, old = home / folder, stage / "old" / folder
                dest.parent.mkdir(parents=True, exist_ok=True)
                if dest.exists():
                    old.parent.mkdir(parents=True, exist_ok=True)
                    dest.rename(old)
                replaced.append((dest, old))
                (stage / "new" / folder).rename(dest)
        except OSError:
            for dest, old in reversed(replaced):
                if dest.exists():
                    dest.rename(stage / "new" / dest.relative_to(home))
                if old.exists():
                    old.rename(dest)
            raise
