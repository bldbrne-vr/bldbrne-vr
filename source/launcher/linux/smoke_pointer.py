# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Run with xvfb-run. Exercise real X11 delivery to the launcher's Tk/GL surface."""
import ctypes as C
import os
from pathlib import Path
import runpy
import sys
import tempfile
import time
import tkinter as tk


def check(root):
    frame, = root.winfo_children()
    events = []
    for name in ("Motion", "ButtonRelease-1", "Leave"):
        frame.bind(f"<{name}>", lambda _, n=name: events.append(n), add="+")
    x11 = C.CDLL("libX11.so.6")
    xt = C.CDLL("libXtst.so.6")
    x11.XOpenDisplay.argtypes = [C.c_char_p]
    x11.XOpenDisplay.restype = C.c_void_p
    x11.XSync.argtypes = [C.c_void_p, C.c_int]
    x11.XCloseDisplay.argtypes = [C.c_void_p]
    xt.XTestFakeMotionEvent.argtypes = [C.c_void_p,C.c_int,C.c_int,C.c_int,C.c_ulong]
    xt.XTestFakeButtonEvent.argtypes = [C.c_void_p,C.c_uint,C.c_int,C.c_ulong]
    display = x11.XOpenDisplay(None)
    assert display, "This check requires an X11 display."

    def settle():
        x11.XSync(display, 0)
        until = time.monotonic()+0.15
        while time.monotonic()<until:
            root.update()
            time.sleep(0.01)

    try:
        settle()
        x, y = frame.winfo_rootx(), frame.winfo_rooty()
        xt.XTestFakeMotionEvent(display,-1,x+30,y+20,0)
        settle()
        events.clear()
        xt.XTestFakeMotionEvent(display,-1,x+85,y+45,0)
        settle()
        assert "Motion" in events, "Drawing surface swallowed pointer hover."
        xt.XTestFakeButtonEvent(display,1,1,0)
        settle()
        xt.XTestFakeButtonEvent(display,1,0,0)
        settle()
        assert "ButtonRelease-1" in events, "Drawing surface swallowed button release."
        assert "Leave" not in events, "Stationary pointer left the launcher after release."
    finally:
        x11.XCloseDisplay(display)
        root.destroy()


if __name__ == "__main__":
    package = Path(sys.argv[1]).resolve()
    sys.path.insert(0,str(package))
    sys.argv = [str(package/"Bldbrne-VR")]
    with tempfile.TemporaryDirectory() as profile:
        os.environ["XDG_DATA_HOME"] = profile
        tk.Tk.mainloop = check
        try:
            runpy.run_path(sys.argv[0],run_name="__main__")
        except SystemExit as exit_status:
            if exit_status.code != 0:
                raise
    print("Native launcher pointer smoke test passed.")
