# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
"""launcher_check.py <installed launcher> <libbenchmark_xr.so> <empty folder>

Drives the real launcher on a hidden display (Xvfb) with the mock headset, a stand-in emulator and
throwaway user data: its own dialogs, the file browser and the headset panel. No real VR runtime.
Pictures of every window are left in the folder."""
import faulthandler
import json
import os
import queue
from pathlib import Path
import runpy
import shutil
import struct
import sys
import threading
import time
import traceback

faulthandler.dump_traceback_later(170, exit=True)
installed, mock, work = (Path(a).resolve() for a in sys.argv[1:4])
work.mkdir(parents=True)
package = work / "package"
shutil.copytree(installed, package)
(work / "xr").mkdir()
(work / "xr/runtime.json").write_text(json.dumps(
    dict(file_format_version="1.0.0", runtime=dict(library_path=str(mock)))))
stub = package / "shadps4"
stub.write_text("""#!/usr/bin/env python3
import json, os, pathlib, shutil, sys, time
work = pathlib.Path(os.environ["CHECK_WORK"])
log = work / "xr/mockxr.log"
kind = "probe" if sys.argv[1].startswith("--benchmark-headset=") else "game"
with (work / "starts.txt").open("a") as out:
    text = log.read_text() if log.exists() else ""
    out.write(json.dumps([kind, text.count("xrCreateSession ok"), text.count("xrDestroySession")]) + "\\n")
if kind == "probe":
    pathlib.Path(sys.argv[1].split("=", 1)[1]).write_text(json.dumps(dict(schema=1, benchmark_telemetry=1,
        name="MockXR HMD", width=[1800, 1800], height=[2000, 2000], max_width=8192, max_height=8192,
        refresh_hz=80)))
else:
    time.sleep(1.5)
""")
stub.chmod(0o755)
game = work / "games/Bloodborne 獣 (1.09)"
(game / "sce_sys").mkdir(parents=True)
with (game / "eboot.bin").open("wb") as file:
    for address, signature in (
            (0x02434ADA, "0f849a000000"), (0x02434BAC, "e4478f02"), (0x02434BB6, "de478f02"),
            (0x04D29390, "6f12833a"), (0x04D29558, "6f1283ba"),
            (0x02CF83E0, "554889e54157415641554154534881ecc8000000")):
        file.seek(0x28eb0 + address - 0x400000)
        file.write(bytes.fromhex(signature))
keys, values = b"APP_VER\0TITLE_ID\0", b"01.09\0CUSA03173\0"
(game / "sce_sys/param.sfo").write_bytes(
    struct.pack("<4sIIII", b"\0PSF", 257, 52, 52 + len(keys), 2) + struct.pack("<HHIII", 0, 0x204, 6, 6, 0)
    + struct.pack("<HHIII", 8, 0x204, 10, 10, 6) + keys + values)
(work / "games/locked").mkdir()
(work / "games/locked").chmod(0)
for name in ("mod.zip", "mod.7Z", "not a mod.txt"):
    (work / "games" / name).write_bytes(b"")
os.environ.update(XDG_DATA_HOME=str(work / "data"), CHECK_WORK=str(work), MOCKXR_DUMP_DIR=str(work / "xr"),
                  MOCKXR_STATIC="1", XR_RUNTIME_JSON=str(work / "xr/runtime.json"), HOME=str(work / "games"))
data = work / "data/Bldbrne-VR"
sys.path.insert(0, str(package))
import native_ui  # noqa: E402
import tkinter as tk  # noqa: E402

pages = None
original = native_ui.NativePages.__init__


def capture(self, *args, **kwargs):
    global pages
    pages = self
    original(self, *args, **kwargs)


native_ui.NativePages.__init__ = capture
failed = []
PANEL_W, AHEAD = 1.7, 1.5


def expect(what, condition):
    print(("ok      " if condition else "FAILED  ") + what, flush=True)
    if not condition:
        failed.append(what)


def drive(root):
    """Runs beside the launcher's event loop: a question blocks its caller there, not here."""
    lib = pages.lib
    calls = queue.SimpleQueue()

    def pump():
        root.after(4, pump)  # first: a call may wait inside for an answer
        while not calls.empty():
            calls.get()()
    root.after(0, pump)

    def post(call):
        calls.put(call)

    def on_tk(call):
        box, ready = [], threading.Event()
        post(lambda: (box.append(call()), ready.set()))
        if not ready.wait(20):
            raise TimeoutError("The launcher stopped answering.")
        return box[0]

    def until(done, seconds=8):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if on_tk(done):
                return True
            time.sleep(.01)
        return False

    def settle(seconds=.3):
        time.sleep(seconds)

    def idle():
        return lib.bbui_panel_idle(pages.handle)

    def picture(name):
        """The panel's picture, from the mock headset."""
        file = work / f"xr/{name}_quad.png"
        (work / "xr/dump.tmp").write_text(name + "\n")
        (work / "xr/dump.tmp").rename(work / "xr/dump_now")
        until(lambda: file.exists() and not (work / "xr/dump_now").exists())
        settle(.4)
        return file

    def script(*lines):
        (work / "xr/input.tmp").write_text("\n".join(lines) + "\n")
        (work / "xr/input.tmp").rename(work / "xr/input.txt")

    def aim(x, y):
        """Bring the panel to where the mock's resting right hand points at this window position."""
        w, h = on_tk(lambda: (pages.frame.winfo_width(), pages.frame.winfo_height()))
        tall = PANEL_W * h / w
        head_x = .2 - (x / w - .5) * PANEL_W
        head_y = 1.2 - (.5 - y / h) * tall
        script(f"drift 0.1 {head_x:.4f} 0", f"head_y 0.1 {head_y - 1.6:.4f}", "stick_right 0.1")
        settle(1.2)

    def click(x, y):
        aim(x, y)
        script("trigger_right 0.1")
        settle(.6)

    ask = pages.dialogs
    # ---- questions, on the desktop
    results = {}
    post(lambda: results.update(yes=ask.askyesno("Restore saves?", "Back up your current saves and "
                                         "restore the selected snapshot?", careful=True)))
    expect("a question opens", until(lambda: ask.active) and ask.state()["safe"] == 1)
    first = ask.state()["id"]
    post(lambda: results.update(error=ask.showerror("Saves", "An error while a question is open")))
    expect("a newer message is shown first", until(lambda: ask.state()["id"] != first))
    on_tk(lambda: ask.answer(first, 0))
    settle(.1)
    expect("an answer to a hidden question is ignored", "yes" not in results)
    on_tk(lambda: ask.answer(ask.state()["id"], 0))
    expect("then the question returns", until(lambda: ask.active and ask.state()["id"] == first))
    on_tk(lambda: ask.answer(first, 0))
    expect("Yes is True", until(lambda: results.get("yes") is True))
    for answer, value in ((0, True), (1, False), (2, None), (None, None)):
        post(lambda: results.update(three=ask.askyesnocancel("Unsaved VR settings", "Save?")))
        until(lambda: ask.active)
        on_tk(lambda a=answer: ask.answer(ask.state()["id"], a))
        until(lambda: not ask.active)
        settle(.05)
        expect(f"answer {answer} is {value}", results.get("three", "none") is value)
    post(lambda: results.update(close=ask.askyesno("Closing", "The window's X cancels this only")))
    until(lambda: ask.active)
    post(lambda: pages.close())
    settle(.1)
    expect("closing the window cancels the question only", results.get("close") is False and bool(pages.handle))
    # keyboard: Escape is No, Enter the safe answer
    for key, value in ((b"Escape", False), (b"Return", True)):
        post(lambda: results.update(key=ask.askyesno("Keyboard", "Yes or no?")))
        until(lambda: ask.active)
        settle(.3)
        on_tk(lambda: lib.bbui_input(3, 1, 0, key, b""))
        on_tk(pages.draw_later)
        settle(.1)
        on_tk(lambda: lib.bbui_input(3, 0, 0, key, b""))
        on_tk(pages.draw_later)
        expect(f"{key.decode()} gives {value}", until(lambda: not ask.active, 2) and results.get("key") is value)

    # ---- the panel
    expect("a first start shows the panel by itself", until(lambda: not idle()) and until(
        lambda: "quad=" in (work / "xr/mockxr.log").read_text()))
    settle(.6)
    picture("play")
    log = (work / "xr/mockxr.log").read_text()
    expect("the mock took every frame", "layer 0 quad" in log)

    # ---- choose the game folder in the headset
    post(lambda: pages.dispatch("browse", "game"))
    expect("the folder browser opens", until(lambda: ask.active) and ask.state()["kind"] == "folder")
    settle(.4)
    picture("browser")
    on_tk(lambda: ask.answer(ask.state()["id"], str(game)))
    expect("the game folder is kept exactly", until(
        lambda: json.loads((data / "launcher.json").read_text())["game"] == str(game)))
    expect("the game is recognised", until(lambda: pages.state.get("verified")))
    settle(.5)
    picture("ready")

    post(lambda: results.update(locked=ask.askdirectory("Choose a folder", start=str(work / "games/locked"))))
    until(lambda: ask.active)
    settle(.4)
    picture("locked")
    script("button_b 0.1")
    expect("B cancels the folder browser", until(lambda: results.get("locked") == ""))

    # ---- choose a mod
    post(lambda: pages.dispatch("mod", dict(action="import")))
    expect("ZIP and 7z mods can be chosen", until(lambda: ask.active) and ask.state()["suffix"] == ".zip;.7z")
    settle(.4)
    picture("mods")
    on_tk(ask.cancel)
    until(lambda: not ask.active)

    # ---- point and click
    scale, height = pages.ui_scale, on_tk(pages.frame.winfo_height)
    row = (146 + (16 if height / scale >= 700 else 0) + (37 if height >= 700 * scale else 30) * 1.5 + 12) * scale
    click(112 * scale, row)
    page1 = picture("settings")
    script("button_b 0.1")
    settle(.6)
    page0 = picture("back")
    expect("the trigger opened another page", page1.read_bytes() != (work / "xr/ready_quad.png").read_bytes())
    expect("B returned to Play", page0.read_bytes() != page1.read_bytes())

    # ---- other windows, for their pictures
    post(lambda: pages.dispatch("saves", None))
    settle(.5)
    picture("saves")
    post(lambda: pages.dispatch("saves-backup", None))
    expect("no saves yet says so", until(lambda: ask.active) and "No Bloodborne saves" in ask.state()["text"])
    settle(.4)
    picture("message")
    on_tk(lambda: ask.cancel())
    until(lambda: not ask.active)
    expect("the saves window comes back", until(lambda: (pages.state.get("tool") or {}).get("name") == "saves"))
    # A backup made after one was chosen must not take its place.
    save = data / "user/home/1000/savedata/CUSA03173/SPRJ0005"
    save.mkdir(parents=True)
    (save / "userdata0000").write_text("first hunt")
    post(lambda: pages.dispatch("saves-backup", None))
    expect("a backup is listed", until(lambda: len((pages.tool or {}).get("items", ())) == 1))
    chosen = pages.tool["items"][0]
    (save / "userdata0000").write_text("second hunt, longer")
    post(lambda: pages.dispatch("saves-backup", None))
    expect("a newer one is first", until(lambda: len(pages.tool["items"]) == 2) and pages.tool["items"][1] == chosen)
    post(lambda: pages.dispatch("saves-restore", chosen))
    expect("the question names the backup", until(lambda: ask.active) and chosen in ask.state()["text"])
    on_tk(lambda: ask.answer(ask.state()["id"], 0))
    until(lambda: (save / "userdata0000").read_text() == "first hunt", 3)
    expect("the chosen backup is restored", (save / "userdata0000").read_text() == "first hunt")
    post(lambda: results.update(odd=ask.showerror("Saves", "Save contains a link: bad\udcff name")))
    expect("a message with an unreadable name is shown", until(lambda: ask.active))
    settle(.2)
    on_tk(ask.cancel)
    expect("and can be answered", until(lambda: not ask.active))
    script("button_b 0.1")
    expect("B closes it", until(lambda: pages.tool is None))
    post(lambda: pages.dispatch("textures", None))
    settle(.5)
    picture("textures")
    script("button_b 0.1")
    until(lambda: pages.tool is None)

    # ---- the headset is free before anything else asks for it
    starts = work / "starts.txt"
    starts.unlink(missing_ok=True)
    post(lambda: pages.dispatch("detect", None))
    expect("the headset check runs", until(lambda: pages.state["detected"], 12))
    expect("the panel returns after it", until(lambda: not idle()))
    settle(1)
    post(pages.actions["launch"])
    expect("the panel closes for the game", until(idle, 4))
    expect("the game starts and ends", until(lambda: '"game"' in starts.read_text(), 15) and until(
        lambda: not pages.state["running"], 10))
    expect("the panel returns after the game", until(lambda: not idle()))
    for line in starts.read_text().splitlines():
        kind, made, gone = json.loads(line)
        expect(f"{kind}: the launcher had let go ({made} sessions, {gone} closed)", made == gone)
    expect("no launch error", not ask.active)
    settle(.6)

    # ---- no runtime
    post(lambda: pages.dispatch("profile", dict(headset_panel=False)))
    expect("unticking closes it", until(idle, 4))
    os.environ["XR_RUNTIME_JSON"] = str(work / "xr/missing.json")
    import ctypes
    ctypes.CDLL(None).setenv(b"XR_RUNTIME_JSON", str(work / "xr/missing.json").encode(), 1)
    settle(.2)
    post(lambda: pages.dispatch("profile", dict(headset_panel=True)))
    expect("without a runtime it gives up", until(idle, 5))
    began = time.monotonic()
    on_tk(pages.draw)
    expect("and the launcher stays quick", time.monotonic() - began < .2)
    (work / "xr/missing.json").write_text((work / "xr/runtime.json").read_text())
    expect("it appears by itself once the VR software is there", until(lambda: not idle(), 9))
    post(lambda: pages.dispatch("profile", dict(headset_panel=False)))
    expect("unticked it goes", until(idle, 5))
    settle(4)
    expect("and stays away", idle())
    settle(.3)
    expect("the mock saw no mistakes", not [l for l in (work / "xr/mockxr.log").read_text().splitlines()
                                             if "ERROR" in l])
    post(lambda: pages.close())
    expect("nothing can be asked while closing", until(lambda: ask.closed) and ask.askyesno("Late", "?") is False)
    expect("the launcher closes", until(lambda: pages.handle is None, 6))


real_mainloop = tk.Tk.mainloop


def mainloop(root, *_):
    def run():
        try:
            drive(root)
        except Exception:
            traceback.print_exc()
            print("launcher: FAILED", flush=True)
            os._exit(1)
    threading.Thread(target=run, daemon=True).start()
    real_mainloop(root)


tk.Tk.mainloop = mainloop
sys.argv = [str(package / "Bldbrne-VR")]
try:
    runpy.run_path(sys.argv[0], run_name="__main__")
except SystemExit as status:
    if status.code:
        failed.append(f"exit {status.code}")
print("\nlauncher:", "FAILED " + "; ".join(failed) if failed else "ok")
sys.exit(bool(failed))
