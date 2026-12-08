# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Match the auxiliary Tk dialogs to the native launcher window."""
from pathlib import Path
import tkinter as tk
from tkinter import ttk

def window_layout(root):
    # Tk reports physical pixels on X11. Size the client and its artwork in
    # the same units, leaving room for the desktop panel and window borders.
    width = max(1, root.winfo_screenwidth() - 36)
    height = max(1, root.winfo_screenheight() - 78)
    scale = max(.75, min(2., root.winfo_fpixels("1i")/96, width/844, height/651))
    def fit(w, h):
        return min(width, round(w*scale)), min(height, round(h*scale))
    return scale, fit(1024,768), fit(844,651)

def configure(root):
    base = Path(__file__).resolve().parent
    style = ttk.Style(root)
    style.theme_use("clam")
    bg, field, ink, line = "#201d1b", "#141313", "#e4dac6", "#665845"
    root.configure(bg=bg)
    root.option_add("*Background", bg)
    root.option_add("*Foreground", ink)
    root.option_add("*selectBackground", "#633537")
    root.option_add("*selectForeground", "#fff2d8")
    root.option_add("*insertBackground", ink)
    style.configure(".", background=bg, foreground=ink, bordercolor=line,
                    lightcolor=line, darkcolor="#171413", fieldbackground=field)
    style.configure("TButton", padding=(10,5))
    style.map("TButton", background=[("active","#463932")])
    style.map("TCombobox", fieldbackground=[("readonly",field)], foreground=[("readonly",ink)])
    root.option_add("*Listbox.background",field)
    root.option_add("*Listbox.font",("DejaVu Sans",10))
    root.option_add("*Text.background",field)
    root.option_add("*Text.font",("DejaVu Sans",10))
    root.option_add("*highlightThickness",0)
    style.configure("Treeview",background=field,fieldbackground=field,rowheight=27)
    style.map("Treeview",background=[("selected","#69393b")])
    style.configure("TCombobox", arrowcolor=ink, arrowsize=14, padding=(5,3))
    icon = tk.PhotoImage(file=str(base/"theme/app-icon.png")).subsample(4)
    root.iconphoto(True,icon)
