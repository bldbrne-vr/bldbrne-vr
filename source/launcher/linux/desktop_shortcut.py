# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Create or refresh our freedesktop entry in the user's configured desktop."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def appimage(package):
    """The AppImage this launcher runs from, or None. Another program's AppImage (a headset driver's
    that started the launcher) leaves the same variables behind: its folder is not the launcher's."""
    image, mount = os.environ.get("APPIMAGE"), os.environ.get("APPDIR")
    if image and mount and package.resolve().is_relative_to(Path(mount).resolve()):
        return Path(image).resolve()
    return None


MARKER = "X-Bldbrne-VR-Launcher=true"


def place():
    query = shutil.which("xdg-user-dir")
    desktop = Path.home() / "Desktop"
    if query:
        value = subprocess.check_output([query, "DESKTOP"], text=True).rstrip("\n")
        if value:
            desktop = Path(value)
    if not desktop.is_absolute() or desktop == Path.home():
        raise ValueError("Enable a desktop folder in your desktop environment first.")
    return desktop / "Bldbrne-VR.desktop"


def ours(path):
    return path.is_file() and not path.is_symlink() and MARKER in path.read_text().splitlines()


def write(executable, icon):
    if any(ord(c) < 32 for c in executable):
        raise ValueError("The launcher path contains a control character.")
    # Desktop Entry value escapes are decoded before Exec quoting and field codes.
    arg = ''.join(('\\' + c if c in '\\"$`' else '%%' if c == '%' else c) for c in executable)
    arg = arg.replace('\\', '\\\\')
    icon = icon.replace('\\', '\\\\')
    text = (f'[Desktop Entry]\nType=Application\nName=Bldbrne-VR\nExec="{arg}"\n'
            f'Icon={icon}\nTerminal=false\nCategories=Game;\n{MARKER}\n')
    path = place()
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.is_symlink() or (path.exists() and not ours(path)):
        raise ValueError(f"A different shortcut already exists at {path}.")
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, delete=False) as f:
        temp = Path(f.name)
        try:
            f.write(text)
            f.flush()
            temp.chmod(0o755)
            temp.replace(path)
        finally:
            temp.unlink(missing_ok=True)
    return path


def keep_icon(package, data):
    # An AppImage's package is a mount that goes with the launcher, and an update leaves the old
    # folder for the player to delete: the icon is kept outside both.
    data.mkdir(parents=True, exist_ok=True)
    return str(shutil.copyfile(package / "theme/app-icon.png", data / "app-icon.png"))


def create(package, data):
    executable = appimage(package) or package.resolve() / "Bldbrne-VR"
    return write(str(executable), keep_icon(package, data))


def repoint(program, package, data):
    """After an update: a shortcut this launcher made opens the new version. Others stay."""
    if not ours(place()):
        return False
    write(str(program), keep_icon(package, data))
    return True
