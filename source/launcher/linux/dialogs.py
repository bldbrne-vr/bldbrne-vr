# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Questions and file choices drawn by the launcher itself, so the headset panel shows them too.

The calls match tkinter's messagebox and filedialog: each waits for its answer while the launcher
keeps running. A question asked while another is open is shown first.
"""
from pathlib import Path
import tkinter as tk


class Dialogs:
    def __init__(self, root):
        self.root = root
        self.changed = lambda: None  # the launcher's window sets this to redraw
        self.stack = []
        self.count = 0
        self.closed = False  # the window is going: nobody can answer any more

    @property
    def active(self):
        return bool(self.stack)

    def state(self):
        """The question on top, for the launcher's window to draw."""
        return self.stack[-1][0] if self.stack else None

    def answer(self, number, value):
        if self.stack and self.stack[-1][0]["id"] == number:
            entry = self.stack[-1]
            entry[1] = value
            entry[2].set(True)

    def cancel(self):
        if self.stack:
            self.answer(self.stack[-1][0]["id"], None)

    def _ask(self, kind, title, **details):
        if self.closed:
            return None
        self.count += 1
        entry = [dict(id=self.count, kind=kind, title=title or "Bldbrne-VR", **details), None,
                 tk.BooleanVar(self.root, False)]
        self.stack.append(entry)
        try:
            self.changed()
            self.root.wait_variable(entry[2])
        finally:
            self.stack.remove(entry)
        self.changed()
        return entry[1]

    def _message(self, title, text, buttons, safe=0):
        # A file name in it may not be text.
        text = str(text).encode("utf-8", "replace").decode()
        return self._ask("message", title, text=text, buttons=buttons, safe=safe)

    def showerror(self, title, text, parent=None):
        self._message(title, text, ["OK"])

    showinfo = showerror

    def askyesno(self, title, text, parent=None, careful=False):
        """careful: Enter keeps things as they are."""
        return self._message(title, text, ["Yes", "No"], int(careful)) == 0

    def askyesnocancel(self, title, text, parent=None):
        return {0: True, 1: False}.get(self._message(title, text, ["Yes", "No", "Cancel"]))

    def askdirectory(self, title="", parent=None, start="", look_for=""):
        return self._ask("folder", title or "Choose a folder", start=self._start(start),
                         suffix="", look_for=look_for) or ""

    def askopenfilename(self, title="", filetypes=(), parent=None, start=""):
        name, patterns = filetypes[0] if filetypes else ("file", "*")
        patterns = (patterns,) if isinstance(patterns, str) else patterns
        # The browser ignores upper and lower case: "*.zip", "*.ZIP" and "*.7z" are ".zip;.7z".
        suffixes = dict.fromkeys(pattern.removeprefix("*").lower() for pattern in patterns)
        return self._ask("file", title or f"Choose a file: {name}", start=self._start(start),
                         suffix=";".join(suffixes), look_for="") or ""

    @staticmethod
    def _start(path):
        folder = Path(path).expanduser() if path else Path.home()
        for candidate in (folder, *folder.parents):
            try:
                str(candidate).encode()
            except UnicodeEncodeError:
                continue
            if candidate.is_dir():
                return str(candidate)
        return "/"
