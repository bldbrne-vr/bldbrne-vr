# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
"""The launcher's updates (launcher/linux/updates.py) against a release server in this process: what
may be offered, and that a bad download, a broken release or a second try never harms what is there."""
import hashlib
import http.server
import io
import json
import os
from pathlib import Path
import sys
import tarfile
import tempfile
import threading

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "launcher/linux"))
import desktop_shortcut  # noqa: E402
import updates  # noqa: E402

failed = 0


def check(what, ok):
    global failed
    failed += not ok
    print("ok     " if ok else "FAILED ", what)


def refused(what, call, words):
    try:
        call()
    except ValueError as exc:
        check(f"{what}: {exc}", words in str(exc))
    else:
        check(what, False)


files = {}


class Server(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = files.get(self.path)
        self.send_response(200 if body is not None else 404)
        self.end_headers()
        self.wfile.write(body or b"")

    def log_message(self, *_):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Server)
threading.Thread(target=server.serve_forever, daemon=True).start()
base = f"http://127.0.0.1:{server.server_port}"
updates.API, updates.DOWNLOADS = base + "/latest", base


def script(code):
    return f"#!/bin/sh\necho started\nexit {code}\n".encode()


def portable(version, code=0, leave_out=()):
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode="w:gz") as tar:
        for name, body in {"Bldbrne-VR": script(0), "shadps4": script(code), "bbvr-prepare": script(0),
                           "bbvr_patch.xml": b"<x/>", "VERSION": version.lstrip("v").encode()}.items():
            if name not in leave_out:
                member = tarfile.TarInfo(name)
                member.size, member.mode = len(body), 0o755
                tar.addfile(member, io.BytesIO(body))
    return out.getvalue()


def publish(version, **assets):
    names = dict(image=updates.APPIMAGE, portable=updates.PORTABLE)
    listed = [dict(name="Bldbrne-VR-win-Setup.exe", size=1, digest=None)]
    for key, body in assets.items():
        files[f"/{version}/{names[key]}"] = body
        listed.append(dict(name=names[key], size=len(body), digest="sha256:" + hashlib.sha256(body).hexdigest()))
    files["/latest"] = json.dumps(dict(tag_name=version, assets=listed)).encode()


for release, mine, offered in (("v0.9.85", "0.9.82-linux1", True), ("v0.9.82", "0.9.82-linux1", False),
                               ("v0.9.82", "0.9.85", False), ("v0.9.100", "v0.9.85", True),
                               ("v1.0.0", "0.9.85", True), ("v0.9.82.0", "0.9.82", False), ("v0.9.85", "dev", True)):
    check(f"{release} for a copy of {mine}: {'offered' if offered else 'not offered'}",
          updates.newer(release, mine) == offered)

with tempfile.TemporaryDirectory() as work:
    work = Path(work)
    root = work / "releases"
    publish("v1.0.1")
    check("a release for Windows only has nothing for Linux", updates.latest(True) == ("v1.0.1", None))
    publish("v1.0.2", image=script(0), portable=portable("v1.0.2"))
    check("an AppImage takes the AppImage", updates.latest(True)[1][0].endswith(updates.APPIMAGE))
    check("the portable package takes its own kind", updates.latest()[1][0].endswith(updates.PORTABLE))
    publish("v1.0.3", portable=portable("v1.0.3"))
    has, updates.system_python = updates.system_python, lambda: False
    check("an AppImage leaves the portable package where Python or Tk is missing", updates.latest(True)[1] is None)
    updates.system_python = lambda: True
    check("and takes it where they are", updates.latest(True)[1] is not None)
    updates.system_python = has

    for name, body, appimage in (("v1.1.0", dict(image=script(0)), True), ("v1.1.1", dict(portable=portable("v1.1.1")), False)):
        publish(name, **body)
        version, asset = updates.latest(appimage)
        folder = updates.install(root, version, asset)
        check(f"{version} is installed and can be started",
              folder == root / version and os.access(updates.program(folder), os.X_OK))
        stamp = updates.program(folder).stat().st_ino
        files.pop(asset[0].removeprefix(base))  # a second download would fail
        check("a second try uses what is there", updates.install(root, version, asset) == folder and
              updates.program(folder).stat().st_ino == stamp)
        updates.program(folder).unlink()
        publish(name, **body)
        check("a damaged one is replaced", updates.program(updates.install(root, version, asset)).is_file())

    before = sorted(p.name for p in root.iterdir())
    publish("v1.2.0", portable=portable("v1.2.0", code=1))
    refused("one that does not run", lambda: updates.install(root, *updates.latest()), "does not start")
    publish("v1.2.1", image=script(1))
    refused("an AppImage that does not run", lambda: updates.install(root, *updates.latest(True)), "does not start")
    publish("v1.2.2", portable=portable("v1.2.2", leave_out=("shadps4",)))
    refused("one with a file missing", lambda: updates.install(root, *updates.latest()), "missing shadps4")
    publish("v1.2.3", portable=portable("v9.9.9"))
    refused("one of another version", lambda: updates.install(root, *updates.latest()), "differs")
    publish("v1.2.4", image=script(0))
    version, asset = updates.latest(True)
    files[f"/{version}/{updates.APPIMAGE}"] = script(2)
    refused("a changed download", lambda: updates.install(root, version, asset), "integrity")
    files[f"/{version}/{updates.APPIMAGE}"] = script(0)[:5]
    refused("a download cut short", lambda: updates.install(root, version, asset), "integrity")
    refused("no room", lambda: updates.install(root, version, (asset[0], asset[1], 1 << 60)), "free space")
    check("nothing of these stays behind", sorted(p.name for p in root.iterdir()) == before)

    data = work / "data"
    (data / "user").mkdir(parents=True)
    (data / "launcher.json").write_text("{}")
    (data / "user/vr.ini").write_text("a=1\n")
    first, second = updates.keep_settings(data, "0.9.82-linux1"), updates.keep_settings(data, "0.9.82-linux1")
    check("settings are kept, each time apart", first != second and (first / "vr.ini").read_text() == "a=1\n"
          and (second / "launcher.json").is_file())

    package = work / "mount/app"
    (package / "theme").mkdir(parents=True)
    (package / "theme/app-icon.png").write_bytes(b"png")
    entry = work / "desk/Bldbrne-VR.desktop"
    desktop_shortcut.place = lambda: entry
    check("no shortcut is made by an update", not desktop_shortcut.repoint("/new/one", package, data) and not entry.exists())
    os.environ.update(APPIMAGE=str(work / "My App.AppImage"), APPDIR=str(work / "mount"))
    desktop_shortcut.create(package, data)
    check("an AppImage's shortcut names the file", f'Exec="{work}/My App.AppImage"' in entry.read_text())
    check("and an icon that stays", f"Icon={data}/app-icon.png" in entry.read_text())
    os.environ["APPDIR"] = str(work / "another")
    check("another program's AppImage is not taken for ours", desktop_shortcut.appimage(package) is None)
    check("an update points it at the new version", desktop_shortcut.repoint("/new/one", package, data)
          and 'Exec="/new/one"' in entry.read_text())
    entry.write_text("[Desktop Entry]\nExec=mine\n")
    check("a shortcut of the player's own stays", not desktop_shortcut.repoint("/new/two", package, data)
          and "Exec=mine" in entry.read_text())

print("updates:", "ok" if not failed else f"{failed} FAILED")
sys.exit(bool(failed))
