# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Create or refresh our freedesktop entry in the user's configured desktop."""
from pathlib import Path
import shutil
import subprocess
import tempfile


def create(package):
    query = shutil.which("xdg-user-dir")
    desktop = Path.home() / "Desktop"
    if query:
        value = subprocess.check_output([query, "DESKTOP"], text=True).rstrip("\n")
        if value:
            desktop = Path(value)
    if not desktop.is_absolute() or desktop == Path.home():
        raise ValueError("Enable a desktop folder in your desktop environment first.")
    executable = str(package.resolve() / "Bldbrne-VR")
    icon = str(package.resolve() / "theme/app-icon.png")
    if any(ord(c) < 32 for c in executable):
        raise ValueError("The launcher path contains a control character.")
    # Desktop Entry value escapes are decoded before Exec quoting and field codes.
    arg = ''.join(('\\' + c if c in '\\"$`' else '%%' if c == '%' else c) for c in executable)
    arg = arg.replace('\\', '\\\\')
    icon = icon.replace('\\', '\\\\')
    marker = "X-Bldbrne-VR-Launcher=true"
    text = (f'[Desktop Entry]\nType=Application\nName=Bldbrne-VR\nExec="{arg}"\n'
            f'Icon={icon}\nTerminal=false\nCategories=Game;\n{marker}\n')
    desktop.mkdir(parents=True, exist_ok=True)
    path = desktop / "Bldbrne-VR.desktop"
    if path.is_symlink() or (path.exists() and marker not in path.read_text().splitlines()):
        raise ValueError(f"A different shortcut already exists at {path}.")
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=desktop, delete=False) as f:
        temp = Path(f.name)
        try:
            f.write(text)
            f.flush()
            temp.chmod(0o755)
            temp.replace(path)
        finally:
            temp.unlink(missing_ok=True)
    return path
