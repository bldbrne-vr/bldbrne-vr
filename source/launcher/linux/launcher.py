#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Native Linux frontend for Bldbrne-VR. Run beside shadps4 and bbvr-prepare."""
import argparse
import fcntl
from functools import lru_cache
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import perf_scan
import saves
import updates

PACKAGE = Path(__file__).resolve().parent
DATA = Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local/share") / "Bldbrne-VR"
PROFILE = DATA / "launcher.json"


def read(path, fallback):
    try:
        return path.read_text(encoding="utf-8")
    except FileNotFoundError:
        return fallback


def save(path, text):
    if read(path, None) == text:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent,
                                     delete=False) as temp:
        try:
            temp.write(text)
            temp.flush()
            os.replace(temp.name, path)
        finally:
            Path(temp.name).unlink(missing_ok=True)


def binary(name):
    path = PACKAGE / name
    if not path.is_file() or not os.access(path, os.X_OK):
        raise ValueError(f"Missing executable: {path}. Install the complete Linux package.")
    return str(path)


def prepare(request):
    proc = subprocess.run([binary("bbvr-prepare")], input=json.dumps(request), text=True,
                          capture_output=True)
    if proc.returncode:
        raise ValueError(proc.stderr.strip() or "Game setup failed.")
    return json.loads(proc.stdout)


def headset():
    with tempfile.TemporaryDirectory() as folder:
        report = Path(folder) / "headset.json"
        subprocess.run([binary("shadps4"), f"--benchmark-headset={report}"],
                       cwd=DATA, stdout=sys.stderr, timeout=25, check=True)
        return json.loads(report.read_text())


@lru_cache(maxsize=1)
def startup_headset_gpu():
    # First-run defaults and the graphics page can open before a headset is connected.
    try:
        return headset().get("gpu_uuid", "")
    except (OSError, ValueError, subprocess.SubprocessError):
        return ""


def hardware(request, detected=None):
    if detected is not None:
        return prepare(dict(request, gpu_uuid=detected.get("gpu_uuid", "")))
    result = prepare(request)
    if result["multiple_gpus"]:
        uuid = startup_headset_gpu()
        if uuid and uuid != result["gpu_uuid"]:
            return prepare(dict(request, gpu_uuid=uuid))
    return result


def run_game(runtime, args, env):
    # A graphics restart forks the next shadps4 and exits. Adopt it so play.lock
    # continues to cover that process. SteamVR helpers have their own executable.
    import ctypes
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.prctl(36, 1, 0, 0, 0) < 0:  # PR_SET_CHILD_SUBREAPER
        raise OSError(ctypes.get_errno(), "Could not supervise graphics restarts")
    child = subprocess.Popen([runtime, *args], cwd=DATA, env=env)
    status = child.wait()
    children = Path(f"/proc/self/task/{os.getpid()}/children")
    while status == 0:
        restarted = None
        for pid in children.read_text().split():
            try:
                if os.path.samefile(f"/proc/{pid}/exe", runtime):
                    restarted = int(pid)
                    break
            except FileNotFoundError:
                continue
        if restarted is None:
            break
        _, wait_status = os.waitpid(restarted, 0)
        status = os.waitstatus_to_exitcode(wait_status)
    return status


def play(options, style=None, fullscreen=None, bypass_mods=False):
    game = Path(options["game"]).expanduser().resolve()
    if not (game / "eboot.bin").is_file():
        raise ValueError("Select the extracted Bloodborne folder containing eboot.bin.")
    user = DATA / "user"
    user.mkdir(exist_ok=True)
    with (DATA / "play.lock").open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise ValueError("A game launched from this profile is already running.") from None
        runtime = binary("shadps4")
        auto = options["hz"] == "Auto"
        hz = 90 if auto else int(options["hz"])
        detected = None
        if auto:
            detected = {}
            try:
                detected = headset()
                rate = detected["refresh_hz"]
                if 30 <= rate <= 240:
                    hz = round(rate)
            except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as e:
                print(f"Headset rate unavailable ({e}). Starting at 90 Hz and following the session.", file=sys.stderr)
        stereo = options["stereo"]
        if stereo == "Auto":
            stereo = hardware(dict(action="hardware"), detected)["auto_stereo"]
        req = dict(game=str(game), bypass_mods=bypass_mods, user=str(user), config=read(user / "config.json", ""),
                   ini=read(user / "vr.ini", ""), patch=(PACKAGE / "bbvr_patch.xml").read_text(),
                   hz=hz, follow=auto, native=stereo == "Native stereo",
                   mirror=options["mirror"], mirror_stabilization=options["mirror_stabilization"],
                   dlc=options["dlc"],
                   views=options["views"], free_camera=options["free_camera"],
                   non_aggro=options["non_aggro"], sfx=options["sfx"])
        if style is not None:
            req["style"] = style
        plan = prepare(req)
        home = DATA / json.loads(plan["config"])["General"]["home_dir"]
        # The emulator asks about moving saves from an old place, on the desktop, whenever this
        # folder is missing. Only let it ask when there is something to move.
        old = (user / "savedata/1", *user.glob("game_data/*/TrophyFiles"))
        if not (home / "1000").exists() and not any(p.is_dir() and any(p.iterdir()) for p in old):
            for name in ("savedata", "trophy", "inputs"):
                (home / "1000" / name).mkdir(parents=True, exist_ok=True)
        snapshot = saves.backup(home, DATA / "save_backups")
        patch = user / "patches/bbvr_patch.xml"
        save(patch, plan["patch"])
        save(user / "config.json", plan["config"])
        save(user / "vr.ini", plan["ini"])
        save(PROFILE, json.dumps(options, indent=2))
        env = {k: v for k, v in os.environ.items()
               if not k.startswith(("VR_", "FAST_", "MOCKXR_", "BBVR_BENCHMARK", "BBVR_SHADER_CACHE_ROOT"))}
        env.update(plan["env"], VR_INI=str(user / "vr.ini"))
        if (PACKAGE / "voice").is_dir():
            env["VR_VOICE_DIR"] = str(PACKAGE / "voice")
        if snapshot:
            env["VR_SOFT_SAVE_LAUNCHER_BACKUP"] = str(snapshot)
        print("The Old Hunters:", "found" if plan["dlc_found"] else "not detected", flush=True)
        window_fullscreen = options["mirror"] if fullscreen is None else fullscreen
        result = run_game(runtime, ["--openxr", "--fullscreen", str(window_fullscreen).lower(),
                                    "-p", "bbvr_patch.xml", "--game", str(game / "eboot.bin")], env)
        if result == 86:  # VR::SoftSave::RecoveryExitCode
            raise ValueError("Soft-save recovery was interrupted. The game closed to protect "
                             "your saves. Restart to retry recovery. If this continues, keep "
                             "your backups and use Save backups or contact support.")
        return result


def gui(options, first_graphics=None, fullscreen=None):
    try:
        import tkinter as tk
    except ImportError as exc:
        raise ImportError("The launcher window needs Tk. Arch: sudo pacman -S tk. "
                          "Debian/Ubuntu: sudo apt install python3-tk.") from exc
    root = tk.Tk()
    root.title("Bldbrne-VR")
    from dialogs import Dialogs
    from theme import configure, window_layout
    configure(root)
    dialogs = Dialogs(root)
    ui_scale, (width,height), minimum = window_layout(root)
    root.minsize(*minimum)
    root.geometry(f"{width}x{height}")
    fields = {key: (tk.BooleanVar if type(value) is bool else tk.StringVar)(value=value)
              for key,value in options.items()}
    status, info = tk.StringVar(), tk.StringVar()
    running = False
    native = None
    def values():
        return dict(options, **{key:var.get() for key,var in fields.items()})
    def store_profile(changes):
        current = values()
        current.update(changes)
        save(PROFILE,json.dumps(current,indent=2))
        for key,value in changes.items():
            if key not in fields: fields[key]=tk.StringVar(value=value)
            else: fields[key].set(value)
    def browse(key):
        title, look_for = (("Choose your Bloodborne folder", "eboot.bin") if key == "game"
                           else ("Choose the separate DLC folder", ""))
        selected=dialogs.askdirectory(title, start=fields[key].get(), look_for=look_for)
        if selected:
            from native_ui import stopped
            with stopped(DATA): store_profile({key:selected})
            inspect()
    pending = None
    verified = False
    dlc_found = False

    def inspect():
        nonlocal verified, dlc_found
        verified=False
        dlc_found=False
        if not fields["game"].get():
            info.set("Select the folder containing eboot.bin.")
            return
        try:
            values = prepare(dict(action="inspect", game=str(Path(fields["game"].get()).expanduser().resolve()),
                                  dlc=fields["dlc"].get(), user=str(DATA / "user"),
                                  config=read(DATA / "user/config.json", "")))
            dlc_found=values["dlc_found"]
            if native is not None:
                native.state["enabled_mods"] = values.get("enabled_mods", -1)
            verified=True
            info.set(f"{values['title']} · Supported game · The Old Hunters "
                     + ("found" if values["dlc_found"] else "not found"))
        except (ValueError, OSError) as exc:
            info.set(str(exc))

    def schedule_inspection(*_):
        nonlocal pending,verified
        verified=False
        info.set("Checking game files…")
        if pending:
            root.after_cancel(pending)
        pending = root.after(350, inspect)

    for key in ("game", "dlc"):
        fields[key].trace_add("write", schedule_inspection)
    schedule_inspection()

    def launch(bypass_mods=False):
        nonlocal running
        if running: return
        running=True
        status.set("Starting headset and game…")
        native.sync()  # takes the launcher's panel down first
        def failed(text):
            nonlocal running
            running=False
            status.set("Launch failed.")
            native.sync()
            dialogs.showerror("Launch failed", text)
        native.when_headset_free(lambda: start_game(failed, bypass_mods), failed)

    def start_game(failed, bypass_mods):
        nonlocal running
        values = dict(options, **{k: v.get() for k, v in fields.items()})
        # Keep headset discovery and the game process off the GUI event loop.
        errors = tempfile.TemporaryFile()
        window_args = [] if fullscreen is None else ["--fullscreen" if fullscreen else "--no-fullscreen"]
        if bypass_mods: window_args.append("--without-imported-mods")
        try:
            child = subprocess.Popen([sys.executable, __file__, "--play", values["game"],
                                      "--dlc", values["dlc"], "--hz", values["hz"],
                                      "--stereo", values["stereo"],
                                      "--views", values["views"],
                                      *[("--" if values[k] else "--no-") + k.replace("_", "-")
                                        for k in ("free_camera", "non_aggro", "sfx", "mirror_stabilization")],
                                      "--mirror" if values["mirror"] else "--no-mirror", *window_args],
                                     stderr=errors)
        except OSError as e:
            errors.close()
            failed(str(e))
            return

        def poll():
            nonlocal running
            if child.poll() is None:
                root.after(350, poll)
                return
            running=False
            native.refresh()
            status.set("Game closed." if child.returncode == 0 else "Launch failed.")
            text = ""
            if child.returncode:
                errors.seek(max(0, os.fstat(errors.fileno()).st_size - 4096))
                text = errors.read().decode(errors="replace") or f"Game exited with code {child.returncode}."
            errors.close()
            if text:
                dialogs.showerror("Launch failed", text)
        poll()

    archive = DATA / "save_backups"
    def save_home():
        config = json.loads(read(DATA / "user/config.json", "{}"))
        home = Path(config.get("General", {}).get("home_dir") or DATA / "user/home")
        return home if home.is_absolute() else DATA / home

    def save_manager():
        try:
            items = [snapshot_label(item) for item in saves.history(archive)]
            native.show_tool(dict(name="saves", home=str(save_home()), items=items))
        except (ValueError, OSError) as exc:
            dialogs.showerror("Saves", str(exc))

    def saves_locked(title, action):
        try:
            with (DATA / "play.lock").open("a") as lock:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                action()
        except BlockingIOError:
            dialogs.showerror(title, "Close the running game first.")
        except (OSError, ValueError) as exc:
            dialogs.showerror(title, str(exc))
        save_manager()

    def choose_save_home():
        selected = dialogs.askdirectory("Select the save home containing account folders",
                                        start=str(save_home()))
        if not selected:
            return
        def change():
            target = Path(selected).resolve(strict=True)
            if not saves.folders(target) and any(target.iterdir()):
                raise ValueError("Select an empty directory or a save home containing Bloodborne account saves.")
            if target.is_relative_to(archive) or archive.is_relative_to(target):
                raise ValueError("Keep the save home separate from the backup folder.")
            path = DATA / "user/config.json"
            config = json.loads(read(path, "{}"))
            config.setdefault("General", {})["home_dir"] = str(target)
            save(path, json.dumps(config, indent=2))
        saves_locked("Save location", change)

    def backup_saves():
        def make():
            if not saves.backup(save_home(), archive):
                dialogs.showinfo("Saves", "No Bloodborne saves found yet.")
        saves_locked("Saves", make)

    def snapshot_label(item):
        return item.name.removeprefix("snapshot-") + " UTC"

    def restore_saves(label):
        if not dialogs.askyesno("Restore saves?", "Back up your current saves and restore the snapshot of "
                                f"{label}?", careful=True):
            return
        def replace():
            item = next((i for i in saves.history(archive) if snapshot_label(i) == label), None)
            if item is None:
                raise ValueError("That backup is no longer there.")
            saves.restore(save_home(), archive, item)
        saves_locked("Saves", replace)

    def textures(busy=False, text=""):
        native.show_tool(dict(name="textures", busy=busy, status=text))

    def run_textures(request):
        kind, remove = request["kind"], request["remove"]
        if remove and not dialogs.askyesno("Remove generated textures?",
                f"Remove this launcher's generated {kind.lower()} textures?", careful=True):
            return
        lock = (DATA / "play.lock").open("a")
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            args = [binary("bbvr-textures")]
            if kind == "Weapons":
                args.append("--weapons")
            args += ["--remove"] if remove else [str(Path(fields["game"].get()).expanduser().resolve())]
            args.append(str(DATA / "user"))
            output = tempfile.TemporaryFile()
            try:
                child = subprocess.Popen(args, stdout=output, stderr=subprocess.STDOUT, pass_fds=(lock.fileno(),))
            except OSError:
                output.close()
                raise
        except BlockingIOError:
            lock.close()
            dialogs.showerror("Textures", "Close the running game first.")
            return
        except (OSError, ValueError) as exc:
            lock.close()
            dialogs.showerror("Textures", str(exc))
            return
        def poll():
            last = os.pread(output.fileno(), 2048, max(0, os.fstat(output.fileno()).st_size-2048))
            lines = last.decode(errors="replace").strip().splitlines()
            busy = child.poll() is None
            textures(busy, lines[-1] if lines else "Working…" if busy else "Done.")
            if busy:
                root.after(500, poll)
                return
            output.close()
            lock.close()
        poll()

    def apply_result(values, choice, hz, original):
        # The caller holds play.lock from before reading original until both writes finish.
        ini = DATA / "user/vr.ini"
        if read(ini, "") != original:
            raise ValueError("Settings changed. Reopen the report before applying.")
        changed = prepare(dict(action="apply-scan", ini=original, graphics=choice["graphics"],
                               native=choice["native"], focus=choice["focus"], hz=hz))
        selected = dict(values, stereo="Native stereo" if choice["native"] else "DIBR", hz=str(hz))
        save(ini, changed)
        try:
            save(PROFILE, json.dumps(selected, indent=2))
        except OSError:
            save(ini, original)
            raise
        fields["hz"].set(str(hz))
        fields["stereo"].set(selected["stereo"])

    updating = False
    def check_updates():
        nonlocal updating
        if updating:
            return
        from concurrent.futures import ThreadPoolExecutor
        worker = ThreadPoolExecutor(max_workers=1)
        updating=True
        status.set("Checking official Linux releases…")

        def watch(future, done):
            if not future.done():
                root.after(100, lambda: watch(future, done))
                return
            try:
                done(future.result())
            except Exception as exc:
                dialogs.showerror("Updates", str(exc))
                finish("Update check failed.")

        def finish(label):
            nonlocal updating
            worker.shutdown(wait=False)
            updating=False
            status.set(label)

        mine = read(PACKAGE / "VERSION", "").strip()

        def checked(result):
            version, asset = result
            if not updates.newer(version, mine):
                finish(f"Running the latest release, {mine}.")
                return
            if not asset:
                finish(f"{version} has no Linux package for this copy.")
                return
            question = f"Install {version} alongside this copy?"
            if "-" in mine:
                question += (f" This copy is {mine}, a build of its own: the official one may not have "
                             "its changes. This copy stays and can be opened again.")
            if not dialogs.askyesno("Updates", question):
                finish("Update cancelled.")
                return
            status.set(f"Downloading and checking {version}…")
            watch(worker.submit(updates.install, DATA / "releases", version, asset), installed)

        def installed(folder):
            program = updates.program(folder)
            finish(f"Installed {folder.name}.")
            if not dialogs.askyesno("Update installed", "Open the updated launcher?"):
                return
            from desktop_shortcut import repoint
            updates.keep_settings(DATA, mine)
            subprocess.Popen([str(program)], cwd=folder, start_new_session=True)
            try:
                repoint(program, PACKAGE, DATA)
            except (OSError, ValueError, subprocess.SubprocessError) as exc:
                print(f"The desktop shortcut still opens this copy: {exc}", file=sys.stderr)
            native.close()

        from desktop_shortcut import appimage
        watch(worker.submit(updates.latest, appimage(PACKAGE) is not None), checked)

    def open_folder(path):
        try:
            path.mkdir(parents=True, exist_ok=True)
            subprocess.Popen(["xdg-open", str(path)])
        except OSError as exc:
            dialogs.showerror("Open folder", str(exc))
    def shortcut():
        from desktop_shortcut import create
        try:
            path = create(PACKAGE, DATA)
            dialogs.showinfo("Desktop shortcut", f"Launcher shortcut ready at {path}")
        except (ValueError,OSError,subprocess.SubprocessError) as exc:
            dialogs.showerror("Desktop shortcut", str(exc))
    from native_ui import NativePages
    from types import SimpleNamespace
    api=SimpleNamespace(DATA=DATA,PACKAGE=PACKAGE,read=read,save=save,prepare=prepare,
                        headset=headset,hardware=hardware)
    actions=dict(state=lambda:(values(),info.get(),status.get(),running,verified,dlc_found),launch=launch,browse=browse,
                 apply_result=apply_result,updates=check_updates,
                 saves=save_manager,textures=textures,**{"saves-backup":backup_saves,"saves-home":choose_save_home,
                    "saves-restore":restore_saves,"textures-run":run_textures},
                 shortcut=shortcut,data=lambda:open_folder(DATA),
                 open_folder=open_folder,modules=lambda:open_folder(DATA/"user/sys_modules"),logs=lambda:open_folder(DATA/"user/log"))
    native=NativePages(root,api,values,store_profile,actions,ui_scale,dialogs,first_graphics)
    for var in (info,status): var.trace_add("write",lambda *_:native.sync())
    root.mainloop()
    return 0


def refresh_rate(text):
    if text == "Auto" or (text.isascii() and text.isdecimal() and 30 <= int(text) <= 240):
        return text
    raise argparse.ArgumentTypeError("Expected Auto or a refresh rate from 30 to 240 Hz.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--play", metavar="GAME_FOLDER")
    # (Its own name: the saved profile has a "headset" too, the one picked for the controls.)
    action.add_argument("--headset", dest="detect_headset", action="store_true")
    parser.add_argument("--stereo", choices=("Auto", "Native stereo", "DIBR"))
    parser.add_argument("--dlc")
    parser.add_argument("--without-imported-mods", action="store_true", help="Skip launcher-managed mods for one --play session")
    parser.add_argument("--hz", type=refresh_rate)
    parser.add_argument("--mirror", action=argparse.BooleanOptionalAction, default=None)
    parser.add_argument("--style", choices=("motion", "gamepad_first", "gamepad_third"))
    parser.add_argument("--views", choices=("auto", "multiview", "layers"))
    for key in ("free-camera", "non-aggro", "sfx", "fullscreen", "mirror-stabilization"):
        parser.add_argument("--" + key, action=argparse.BooleanOptionalAction, default=None)
    args = parser.parse_args()
    (DATA / "user").mkdir(parents=True, exist_ok=True)
    if args.detect_headset:
        print(json.dumps(headset(), indent=2))
        return 0
    options = dict(game="", dlc="", hz="Auto", stereo="Auto", mirror=False, mirror_stabilization=False,
                   views="auto", free_camera=False, non_aggro=False, sfx=True, headset_panel=True,
                   headset_panel_default=True)
    first_graphics = None
    saved = json.loads(read(PROFILE, "{}"))
    if not PROFILE.exists() or "style" in saved:
        with (DATA/"play.lock").open("a") as lock:
            fcntl.flock(lock,fcntl.LOCK_EX | fcntl.LOCK_NB)
            saved = json.loads(read(PROFILE, "{}"))
            ini_path = DATA/"user/vr.ini"
            ini = read(ini_path,"")
            if not PROFILE.exists():
                initial = hardware(dict(action="initial-graphics",ini=ini))
                if initial["ini"] != ini:
                    save(ini_path, initial["ini"])
                    first_graphics = {key: initial[key] for key in ("upscaler", "reduced_shadows")}
                save(PROFILE,json.dumps(options,indent=2))
            elif "style" in saved:
                # Older launchers kept a second copy of play_style. Prefer the
                # game's own setting, including values from imported profiles.
                style = saved.pop("style")
                migrated = prepare(dict(action="migrate-style",ini=ini,style=style))
                if migrated != ini: save(ini_path,migrated)
                save(PROFILE,json.dumps(saved,indent=2))
    # Legacy profiles stored fullscreen separately. The desktop mirror now chooses it.
    saved.pop("fullscreen", None)
    # The headset's panel was off by default at first: on once for those profiles, then the
    # player's own choice stays.
    if "headset_panel_default" not in saved: saved.pop("headset_panel", None)
    options.update(saved)
    options.update({key: value for key, value in vars(args).items() if key in options and value is not None})
    if args.play:
        options["game"] = args.play
        return play(options, args.style, args.fullscreen, args.without_imported_mods)
    if args.style is not None:
        with (DATA/"play.lock").open("a") as lock:
            fcntl.flock(lock,fcntl.LOCK_EX | fcntl.LOCK_NB)
            ini_path=DATA/"user/vr.ini"
            save(ini_path,prepare(dict(action="edit",ini=read(ini_path,""),values={"play_style":args.style})))
    return gui(options, first_graphics, args.fullscreen)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.SubprocessError, ImportError) as exc:
        sys.exit(str(exc))
