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
        try:
            subprocess.run([binary("shadps4"), f"--benchmark-headset={report}"],
                           cwd=DATA, stdout=sys.stderr, timeout=25, check=True)
        except subprocess.CalledProcessError as exc:
            if exc.returncode != 2:
                raise
            try:
                failure = json.loads(report.read_text())
            except (OSError, ValueError):
                failure = {}
            message = failure.get("error") if isinstance(failure, dict) else None
            if not isinstance(message, str) or not message:
                message = "OpenXR could not confirm a headset. Check the active OpenXR runtime."
            raise ValueError(message) from exc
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
    if not game.is_dir():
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
        stereo_auto = stereo == "Auto"
        # Use the same adapter for the stereo choice and the game's VRAM defaults.
        # An explicit stereo mode must still start if the optional hardware probe fails.
        try:
            if stereo_auto:
                gpu = hardware(dict(action="hardware"), detected)
            else:
                # Manual refresh and stereo should never start a separate XR session here.
                gpu = hardware(dict(action="hardware"), detected or {})
        except (OSError, ValueError, subprocess.SubprocessError):
            if stereo_auto:
                raise
            gpu = {}
        if stereo_auto:
            stereo = gpu["auto_stereo"]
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
        snapshot = saves.backup(home, DATA / "save_backups")
        patch = user / "patches/bbvr_patch.xml"
        save(patch, plan["patch"])
        save(user / "config.json", plan["config"])
        save(user / "vr.ini", plan["ini"])
        save(PROFILE, json.dumps(options, indent=2))
        env = {k: v for k, v in os.environ.items()
               if not k.startswith(("VR_", "FAST_", "MOCKXR_", "BBVR_BENCHMARK", "BBVR_SHADER_CACHE_ROOT"))}
        env.update(plan["env"], VR_INI=str(user / "vr.ini"))
        # Don't size defaults from a guessed GPU on a multi-adapter PC.
        uuid = (detected or {}).get("gpu_uuid", "")
        if detected is None and stereo_auto and gpu.get("multiple_gpus"):
            uuid = startup_headset_gpu()  # cached by hardware()
        identified = not gpu.get("multiple_gpus") or (uuid and uuid == gpu.get("gpu_uuid"))
        if identified and gpu.get("base_vr_lighting"):
            env["VR_BASE_LIGHTING"] = "1"
        if identified and gpu.get("vram", 0) > 0:
            env["VR_CARD_GB"] = str(gpu["vram"] / (1 << 30))
        if (PACKAGE / "voice").is_dir():
            env["VR_VOICE_DIR"] = str(PACKAGE / "voice")
        if snapshot:
            env["VR_SOFT_SAVE_LAUNCHER_BACKUP"] = str(snapshot)
        print("The Old Hunters:", "found" if plan["dlc_found"] else "not detected", flush=True)
        window_fullscreen = options["mirror"] if fullscreen is None else fullscreen
        result = run_game(runtime, ["--openxr", "--fullscreen", str(window_fullscreen).lower(),
                                    "-p", "bbvr_patch.xml", "--game", plan["launch_path"]], env)
        if result == 86:  # VR::SoftSave::RecoveryExitCode
            raise ValueError("Soft-save recovery was interrupted. The game closed to protect "
                             "your saves. Restart to retry recovery. If this continues, keep "
                             "your backups and use Save backups or contact support.")
        return result


def gui(options, first_graphics=None, fullscreen=None):
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk
    root = tk.Tk()
    root.title("Bldbrne-VR")
    from theme import configure, window_layout
    configure(root)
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
        selected=filedialog.askdirectory(parent=root)
        if selected:
            from native_ui import stopped
            with stopped(DATA): store_profile({key:selected})
            inspect()
    pending = None
    verified = False
    dlc_found = False

    def inspect():
        nonlocal verified, dlc_found, pending
        if pending:
            root.after_cancel(pending)
            pending = None
        if native is not None:
            native.state["game_source"] = ""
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
                native.state["game_source"] = values.get("source", "")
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

    # Keep Play usable while refreshing an unchanged selection. A real field edit
    # still invalidates it immediately, and launch always checks the files again.
    def refresh_on_return():
        nonlocal pending
        pending = None
        if not running:
            inspect()

    def on_focus(event):
        nonlocal pending
        if running or pending or not fields["game"].get():
            return
        if event.widget is root or (native and event.widget is native.frame):
            pending = root.after(350, refresh_on_return)

    root.bind("<FocusIn>", on_focus, add="+")
    schedule_inspection()

    def launch(bypass_mods=False):
        nonlocal running
        if running: return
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
            messagebox.showerror("Launch failed", str(e), parent=root)
            return
        running=True
        status.set("Starting headset and game…")

        def poll():
            nonlocal running
            if child.poll() is None:
                root.after(350, poll)
                return
            running=False
            if native: native.refresh()
            status.set("Game closed." if child.returncode == 0 else "Launch failed.")
            if child.returncode:
                errors.seek(max(0, os.fstat(errors.fileno()).st_size - 4096))
                messagebox.showerror("Launch failed", errors.read().decode(errors="replace")
                                     or f"Game exited with code {child.returncode}.", parent=root)
            errors.close()
        poll()

    def save_manager():
        try:
            config = json.loads(read(DATA / "user/config.json", "{}"))
            home = Path(config.get("General", {}).get("home_dir") or DATA / "user/home")
            if not home.is_absolute():
                home = DATA / home
        except (ValueError, OSError) as exc:
            messagebox.showerror("Saves", str(exc), parent=root)
            return
        archive = DATA / "save_backups"
        window = tk.Toplevel(root)
        window.title("Save backups")
        listing = tk.Listbox(window, width=55)
        listing.pack(fill="both", expand=True)
        items = []

        save_home = tk.StringVar(value=str(home))
        ttk.Label(window, textvariable=save_home, wraplength=540).pack()
        def choose_home():
            nonlocal home
            selected = filedialog.askdirectory(parent=window, title="Select the save home containing account folders")
            if not selected:
                return
            try:
                with (DATA / "play.lock").open("a") as lock:
                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    target = Path(selected).resolve(strict=True)
                    if not saves.folders(target) and any(target.iterdir()):
                        raise ValueError("Select an empty directory or a save home containing Bloodborne account saves.")
                    if target.is_relative_to(archive) or archive.is_relative_to(target):
                        raise ValueError("Keep the save home separate from the backup folder.")
                    path = DATA / "user/config.json"
                    config = json.loads(read(path, "{}"))
                    config.setdefault("General", {})["home_dir"] = str(target)
                    save(path, json.dumps(config, indent=2))
                    home = target
                    save_home.set(str(target))
            except (ValueError, OSError) as exc:
                messagebox.showerror("Save location", str(exc), parent=window)
        ttk.Button(window, text="Select save home…", command=choose_home).pack()

        def refresh():
            items[:] = saves.history(archive)
            listing.delete(0, tk.END)
            for item in items:
                listing.insert(tk.END, item.name.removeprefix("snapshot-") + " UTC")

        def perform(load):
            try:
                with (DATA / "play.lock").open("a") as lock:
                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    if load:
                        selected = listing.curselection()
                        if not selected or not messagebox.askyesno("Restore saves?",
                                "Back up your current saves and restore the selected snapshot?", parent=window):
                            return
                        saves.restore(home, archive, items[selected[0]])
                    else:
                        if not saves.backup(home, archive):
                            messagebox.showinfo("Saves", "No Bloodborne saves found yet.", parent=window)
                    refresh()
            except BlockingIOError:
                messagebox.showerror("Saves", "Close the running game first.", parent=window)
            except (OSError, ValueError) as exc:
                messagebox.showerror("Saves", str(exc), parent=window)
        ttk.Button(window, text="Back up now", command=lambda: perform(False)).pack(side="left")
        ttk.Button(window, text="Restore selected…", command=lambda: perform(True)).pack(side="left")
        refresh()

    def textures():
        window = tk.Toplevel(root)
        window.title("Sharper textures")
        kind = tk.StringVar(value="Skies")
        ttk.Combobox(window, state="readonly", textvariable=kind, values=("Skies", "Weapons")).pack()
        label = tk.StringVar()
        ttk.Label(window, textvariable=label, wraplength=480).pack()
        def run(remove):
            if remove and not messagebox.askyesno("Remove generated textures?",
                    f"Remove this launcher's generated {kind.get().lower()} textures?", parent=window):
                return
            lock = (DATA / "play.lock").open("a")
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                args = [binary("bbvr-textures")]
                if kind.get() == "Weapons":
                    args.append("--weapons")
                args += ["--remove"] if remove else [str(Path(fields["game"].get()).expanduser().resolve())]
                args.append(str(DATA / "user"))
                output = tempfile.TemporaryFile()
                try:
                    child = subprocess.Popen(args, stdout=output, stderr=subprocess.STDOUT, pass_fds=(lock.fileno(),))
                except OSError:
                    output.close()
                    raise
            except (OSError, ValueError) as exc:
                lock.close()
                messagebox.showerror("Textures", str(exc), parent=window)
                return
            build.configure(state="disabled")
            delete.configure(state="disabled")
            window.protocol("WM_DELETE_WINDOW", lambda: None)
            def poll():
                last = os.pread(output.fileno(), 2048, max(0, os.fstat(output.fileno()).st_size-2048))
                if last:
                    label.set(last.decode(errors="replace").strip().splitlines()[-1])
                if child.poll() is None:
                    root.after(500, poll)
                    return
                output.close()
                lock.close()
                window.protocol("WM_DELETE_WINDOW", window.destroy)
                build.configure(state="normal")
                delete.configure(state="normal")
            poll()
        build = ttk.Button(window, text="Generate", command=lambda: run(False))
        build.pack(side="left")
        delete = ttk.Button(window, text="Remove…", command=lambda: run(True))
        delete.pack(side="left")

    def apply_result(values, choice, hz, original):
        # The caller holds play.lock from before reading original until both writes finish.
        ini = DATA / "user/vr.ini"
        if read(ini, "") != original:
            raise ValueError("Settings changed. Reopen the report before applying.")
        changed = prepare(dict(action="apply-scan", ini=original, graphics=choice["graphics"],
                               light_foveation=choice.get("light_foveation", False),
                               reduced_effects=choice.get("reduced_effects", False),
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
                messagebox.showerror("Updates", str(exc), parent=root)
                finish("Update check failed.")

        def finish(label):
            nonlocal updating
            worker.shutdown(wait=False)
            updating=False
            status.set(label)

        def checked(result):
            version, asset = result
            if not asset:
                finish(f"{version} has no official Linux package.")
                return
            if read(PACKAGE / "VERSION", "").strip().lstrip("v") == version.lstrip("v"):
                finish(f"Running the latest release, {version}.")
                return
            if not messagebox.askyesno("Updates", f"Install {version} alongside this copy?", parent=root):
                finish("Update cancelled.")
                return
            status.set(f"Verifying and installing {version}…")
            watch(worker.submit(updates.install, DATA / "releases", version, asset), installed)

        def installed(folder):
            finish(f"Installed {folder.name}.")
            if messagebox.askyesno("Update installed", "Open the updated launcher?", parent=root):
                subprocess.Popen([str(folder / "Bldbrne-VR")], cwd=folder)
                native.close()

        watch(worker.submit(updates.latest), checked)

    def open_folder(path):
        try:
            path.mkdir(parents=True, exist_ok=True)
            subprocess.Popen(["xdg-open", str(path)])
        except OSError as exc:
            messagebox.showerror("Open folder", str(exc), parent=root)
    def shortcut():
        from desktop_shortcut import create
        try:
            path = create(PACKAGE)
            messagebox.showinfo("Desktop shortcut", f"Launcher shortcut ready at {path}", parent=root)
        except (ValueError,OSError,subprocess.SubprocessError) as exc:
            messagebox.showerror("Desktop shortcut", str(exc), parent=root)
    from native_ui import NativePages
    from types import SimpleNamespace
    api=SimpleNamespace(DATA=DATA,PACKAGE=PACKAGE,read=read,save=save,prepare=prepare,
                        headset=headset,hardware=hardware)
    actions=dict(state=lambda:(values(),info.get(),status.get(),running,verified,dlc_found),launch=launch,browse=browse,
                 apply_result=apply_result,updates=check_updates,
                 saves=save_manager,textures=textures,shortcut=shortcut,data=lambda:open_folder(DATA),
                 open_folder=open_folder,modules=lambda:open_folder(DATA/"user/sys_modules"),logs=lambda:open_folder(DATA/"user/log"))
    native=NativePages(root,api,values,store_profile,actions,ui_scale,first_graphics)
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
    action.add_argument("--headset", action="store_true")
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
    if args.headset:
        print(json.dumps(headset(), indent=2))
        return 0
    options = dict(game="", dlc="", hz="Auto", stereo="Auto", mirror=False, mirror_stabilization=False,
                   views="auto", free_camera=False, non_aggro=False, sfx=True)
    first_graphics = None
    saved = json.loads(read(PROFILE, "{}"))
    if not PROFILE.exists() or "style" in saved:
        with (DATA/"play.lock").open("a") as lock:
            fcntl.flock(lock,fcntl.LOCK_EX | fcntl.LOCK_NB)
            saved = json.loads(read(PROFILE, "{}"))
            ini_path = DATA/"user/vr.ini"
            original = read(ini_path, None)
            ini = original or ""
            if not PROFILE.exists():
                initial = hardware(dict(action="initial-graphics", ini=ini, data_root=str(DATA)))
                # The headset probe can take seconds. Keep settings imported in the meantime.
                if read(ini_path, None) != original or PROFILE.exists():
                    raise ValueError("Settings changed during setup. Reopen the launcher.")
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
