# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Measure native Linux rendering with an isolated save and the project's benchmark XR runtime."""
from contextlib import contextmanager
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import signal
import stat
import subprocess
import tempfile
import time

CRASH_RECORDS = ("crash.txt", "gpu-crash.txt")


def digest(path):
    with path.open("rb") as source:
        h = hashlib.sha256()
        while chunk := source.read(1024*1024):
            h.update(chunk)
        return h.hexdigest()


def copy_fixture(package, home, title):
    if home.exists():
        raise ValueError("Benchmark requires an empty, private save home.")
    manifest = json.loads((package / "fixture.json").read_text())
    for item in manifest["files"]:
        path = Path(item["path"])
        if (len(path.parts) < 5 or path.parts[:4] != ("1000", "savedata", "CUSA00207", "SPRJ0005")
                or ".." in path.parts):
            raise ValueError("Invalid benchmark fixture path.")
        src = package / "home" / path
        if src.resolve() != src or digest(src) != item["sha256"]:
            raise ValueError(f"Benchmark fixture failed integrity verification: {path.name}")
        dest = home / "1000/savedata" / title / Path(*path.parts[3:])
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dest)


def preserve_scan_crashes(user, measured):
    # The Linux report keeps one file per attempt in a shared directory.
    logs = user / "log"
    if user.is_symlink() or logs.is_symlink():
        return
    for name in CRASH_RECORDS:
        source = logs / name
        try:
            if not stat.S_ISREG(source.lstat().st_mode):
                continue
        except FileNotFoundError:
            continue
        destination = measured.with_name(f"{measured.stem}-{name}")
        with source.open("rb") as src, destination.open("xb") as dst:
            shutil.copyfileobj(src, dst)


@contextmanager
def scan_workspace(report, measured, progress):
    work = Path(tempfile.mkdtemp(dir=report))
    try:
        yield work
    finally:
        try:
            preserve_scan_crashes(work / "user", measured)
        except OSError as exc:
            # Keep the originals. Report pruning skips folders with subdirectories.
            progress(f"Could not copy Perf Scan crash records ({exc}). Kept files in {work}")
        else:
            shutil.rmtree(work)


def check_headset(h):
    if not isinstance(h, dict) or h.get("benchmark_telemetry") != 1:
        raise ValueError("Update the game runtime to run Perf Scan.")
    if not isinstance(h.get("name"), str) or not h["name"].strip():
        raise ValueError("The headset did not report a system name.")
    for axis in ("width", "height"):
        limit, eyes = h.get("max_" + axis), h.get(axis)
        if (type(limit) is not int or not isinstance(eyes, list) or len(eyes) != 2
                or any(type(n) is not int or not 64 <= n <= min(8192, limit) for n in eyes)):
            raise ValueError("The headset reported unsupported eye dimensions. Reconnect it and detect again.")
    rate = h.get("refresh_hz")
    if type(rate) not in (int, float) or not math.isfinite(rate) or rate < 0:
        raise ValueError("The headset reported an invalid refresh rate.")


def check_rescan(previous, current):
    # A fresh scan measures the new rate. Applying a saved result still uses same_setup.
    check_headset(current)
    if not previous or current != dict(previous, refresh_hz=current["refresh_hz"]):
        raise ValueError("Headset or resolution changed. Detect the headset again.")
    if (previous["refresh_hz"] or current["refresh_hz"]) and not 30 <= current["refresh_hz"] <= 240:
        raise ValueError("Could not confirm the headset refresh rate. Check the connection and retry.")


def cpu(pid, size):
    # Process and system busy time are both cumulative ticks, sampled together.
    try:
        fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
        proc = int(fields[11]) + int(fields[12])
        system = list(map(int, Path("/proc/stat").read_text().splitlines()[0].split()[1:]))
        busy = sum(system[:8]) - system[3] - system[4]
        return [size, time.monotonic(), (busy-proc)/os.sysconf("SC_CLK_TCK")]
    except (OSError, ValueError, IndexError):
        return None


def run(package, data, options, headset, prepare, cancelled, progress, thorough, *, reduced_effects=False):
    bench = package / "benchmark"
    if not (bench / "home").is_dir() or not (bench / "libbenchmark_xr.so").is_file():
        raise ValueError("The verified Linux benchmark runtime and save fixture are missing from this package.")
    if digest(bench / "libbenchmark_xr.so") != (bench / "runtime.sha256").read_text().strip():
        raise ValueError("Benchmark runtime failed integrity verification.")
    if json.loads((bench / "runtime.json").read_text())["runtime"]["library_path"] != "./libbenchmark_xr.so":
        raise ValueError("Unexpected benchmark OpenXR runtime path.")
    game = Path(options["game"]).expanduser().resolve()
    check_headset(headset)
    rate = headset["refresh_hz"]
    hz = int(rate + 0.5) if 30 <= rate <= 240 else 90
    if options["hz"] != "Auto":
        hz = int(options["hz"])
    if not 30 <= hz <= 240:
        raise ValueError("Choose a target between 30 and 240 FPS.")
    original = data / "user/vr.ini"
    ini = original.read_text() if original.exists() else ""
    patch = (package / "bbvr_patch.xml").read_text()
    hardware = prepare(dict(action="hardware", gpu_uuid=headset.get("gpu_uuid", "")))
    signature = identity(package, data, options, headset, hardware, ini, prepare)
    report_root = data / "benchmarks"
    report_root.mkdir(parents=True, exist_ok=True)
    # play.lock serializes scans. Reuse only benchmark shader data, outside each
    # disposable save/profile. Linux CacheStorage opens user/cache directly.
    cache = report_root / "shader-cache"
    cache.mkdir(exist_ok=True)
    if cache.is_symlink():
        raise ValueError("The benchmark cache must be a local directory.")
    report = Path(tempfile.mkdtemp(prefix="scan-", dir=report_root))
    (report / "hardware.json").write_text(json.dumps({**hardware, "headset": headset, "target_hz": hz,
        "runtime_sha256": signature["runtime"], "identity": signature}, indent=2))
    candidates = {}
    runs = []
    gpu_name = hardware["gpu"] or None
    query = dict(action="scan-result", runs=runs, headset=headset, hz=hz, hardware=hardware,
                 thorough=thorough, ini=ini, reduced_effects=reduced_effects)
    if reduced_effects:
        progress("Testing with the game's original shadows, fog and lighting.")
    result = prepare(query)
    began=time.monotonic()
    limited=False
    timeout = began + result.get("budget_seconds", 1800 if thorough else 385)
    estimates = []
    while (c := result.get("next")) and not cancelled() and time.monotonic() < timeout:
        if c.get("reduced_effects", False) is not reduced_effects:
            raise ValueError("The benchmark helper did not confirm the requested graphics settings.")
        candidates[c["id"]] = c
        repeat = sum(run["id"] == c["id"] for run in runs)
        remaining = timeout - time.monotonic()
        if not thorough and not repeat and estimates and remaining < 2.2 * max(estimates[-2:]):
            key = result.get("provisional")
            if not key or remaining < max(estimates[-2:]):
                limited=True
                break
            c = candidates[key]
            repeat = sum(run["id"] == key for run in runs)
        if repeat >= (4 if thorough else 3):
            break
        if cancelled() or time.monotonic() >= timeout:
            break
        if shutil.disk_usage(report_root).free < 1<<30:
            raise ValueError("Perf Scan needs at least 1 GiB of free disk space.")
        progress(f"Measuring {c['label']} (attempt {repeat+1})")
        measured = report / f"{c['id']}-{repeat+1}.log"
        with scan_workspace(report, measured, progress) as work:
            user = work / "user"
            user.mkdir()
            (user / "cache").symlink_to(cache.resolve(), target_is_directory=True)
            plan = prepare(dict(game=str(game), user=str(user), config="", ini="", patch=patch,
                                hz=90, follow=False, native=c["native"], mirror=False,
                                views=options.get("views", "auto"), sfx=options.get("sfx", True),
                                dlc=signature["dlc"] or options.get("dlc", "")))
            scan = prepare(dict(action="scan-config", game=str(game), ini=ini, patch=plan["patch"],
                                graphics=c["graphics"], native=c["native"], focus=c.get("focus",0),
                                light_foveation=c["light_foveation"],
                                reduced_effects=reduced_effects, hz=hz))
            copy_fixture(bench, user / "home", scan["save_folder"])
            conf = json.loads(plan["config"])
            config_file=data/"user/config.json"
            general=json.loads(config_file.read_text()).get("General",{}) if config_file.is_file() else {}
            for key,folder in (("sys_modules_dir","sys_modules"),("font_dir","fonts")):
                path=Path(general.get(key) or data/"user"/folder)
                conf["General"][key]=str((data/path).resolve())
            conf["GPU"]["vblank_frequency"] = 360
            conf["Log"] = dict(enable=True, filter="", sync=True, append=False, separate=False)
            conf["General"].update(shad_net_enabled=False, connected_to_network=False, volume_slider=0)
            conf.setdefault("Input", {})["background_controller_input"] = True
            (user / "config.json").write_text(json.dumps(conf))
            (user / "users.json").write_text(json.dumps({"Users": {"commit_hash": "", "user": [
                dict(user_id=1000+i, player_index=1+i, user_color=1+i, user_name="Benchmark",
                     shadnet_enabled=False) for i in range(4)]}}))
            (user / "vr.ini").write_text(scan["ini"])
            (user / "patches").mkdir()
            (user / "patches/bbvr_patch.xml").write_text(scan["patch"])
            env = {k:v for k,v in os.environ.items() if not k.startswith(("VR_", "FAST_", "MOCKXR_", "BBVR_"))}
            env.update(plan["env"], XR_RUNTIME_JSON=str(bench / "runtime.json"),
                BBVR_BENCHMARK="1", BBVR_BENCHMARK_INPUT_LOCK="1", MOCKXR_BENCHMARK_STARTUP="1",
                MOCKXR_QUEST_FOV="1", MOCKXR_DUMPS="0", MOCKXR_HANDS="rest", MOCKXR_DUMP_DIR=str(work),
                MOCKXR_RATES=str(hz), MOCKXR_HEAD="swing:25,nod:6,nodrate:2,period:5",
                MOCKXR_REC=f"{max(headset['width'])}x{max(headset['height'])}",
                MOCKXR_MAXRECT=f"{headset['max_width']}x{headset['max_height']}",
                MOCKXR_MAX_SWAPCHAIN=f"{headset['max_width']}x{headset['max_height']}",
                VR_INI=str(user / "vr.ini"), VR_S1_DRS="0", VR_GPU_TIMING="1", VR_FRAME_TIMES="1",
                VR_GPU_TIMING_WINDOW_S="5", VR_MELEE_LOG="1", VR_ANIM_LOG="1", VR_LATENCY_GPU="1")
            if hardware.get("base_vr_lighting"):
                env["VR_BASE_LIGHTING"] = "1"
            if hardware["vram"] > 0:
                env["VR_CARD_GB"] = str(hardware["vram"] / (1 << 30))
            if os.environ.get("BBVR_RENDER_L3") == "1":
                env["BBVR_RENDER_L3"] = "1"
            if hardware["gpu_uuid"]:
                env["MOCKXR_GPU_UUID"] = hardware["gpu_uuid"]
            log = user / "log/shad_log.txt"
            proc = subprocess.Popen([package / "shadps4", "--openxr", "--fullscreen", "false",
                "-p", "bbvr_patch.xml", "--game", plan["launch_path"]], cwd=work, env=env,
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
            started = time.monotonic()
            gameplay = None
            inspected_bytes=0
            samples = []
            try:
                while proc.poll() is None and not cancelled() and time.monotonic() < min(timeout, started+150):
                    # Only the session log receives gameplay timings after the emulator boots.
                    if log.exists():
                        size = log.stat().st_size
                        if size > 64 << 20:
                            raise ValueError("Benchmark log exceeded the measurement limit.")
                        marker=b"VR projection: "
                        observed=False
                        if gameplay is None and size!=inspected_bytes:
                            # Check only appended bytes and a marker-length overlap.
                            with log.open("rb") as stream:
                                stream.seek(max(0,inspected_bytes-len(marker)) if size>inspected_bytes else 0)
                                observed=marker in stream.read(size-stream.tell())
                            inspected_bytes=size
                        if observed:
                            gameplay = time.monotonic()
                            (work / "pending").write_text(scan["script"])
                            (work / "pending").rename(work / "input.txt")
                        sample = cpu(proc.pid, size)
                        if sample:
                            samples.append(sample)
                    if gameplay and time.monotonic() >= gameplay+44:
                        break
                    time.sleep(1)
                completed = bool(gameplay and proc.poll() is None and time.monotonic() >= gameplay+43)
                if not log.exists():
                    log = user / "log/shadps4.log"  # Preserve diagnostics for early exits.
                if log.exists():
                    shutil.copyfile(log, measured)
                else:
                    measured.touch()
            finally:
                try:
                    os.killpg(proc.pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
                if proc.poll() is None:
                    try:
                        proc.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        os.killpg(proc.pid, signal.SIGKILL)
                        proc.wait()
            import re
            with measured.open(errors="replace") as stream:
                adapter = next((m.group(1).strip() for line in stream
                                if (m := re.search(r"GPU_Model: (.+)", line))), None)
            if gpu_name is None:
                gpu_name = adapter
            if not adapter or adapter != gpu_name:
                completed = False
            mock = work / "mockxr.log"
            if not mock.exists() or b"ERROR" in mock.read_bytes():
                completed = False
            runs.append(dict(id=c["id"], candidate=c, log=str(measured), cpu=samples, completed=completed))
            # Both searches reserve time for confirmation, including prior retries.
            query["elapsed_seconds"] = time.monotonic() - began
            if not thorough:
                estimates.append(time.monotonic() - started)
                query["estimated_run"] = max(estimates[-2:])
            result = prepare(query)
            # The long search expects the runner to confirm each result before
            # asking it to choose the next scale. Quick search schedules its own confirmation.
            if not thorough and any(r["reliable"] and r["meets_target"] for r in result["results"]):
                result["next"]=None
            current = next((r for r in result["results"] if r["id"] == c["id"]), {})
            if thorough and (repeat == 0 or (repeat < 3 and not current.get("reliable")
                    and any(r.get("valid") for r in current.get("repeats",[])))):
                result["next"] = c
            elif thorough and result.get("time_limited"):
                limited = True
            (report / "results.json").write_text(json.dumps(result["results"], indent=2))
    if cancelled():
        result["recommended"] = None

    (report / "results.json").write_text(json.dumps(result["results"], indent=2))
    selected = candidates.get(result["recommended"])
    provisional = candidates.get(result.get("provisional")) if not cancelled() and not selected else None
    # Publish the summary last: readers only list completed reports.
    temp = report / "summary.tmp"
    temp.write_text(json.dumps({"recommended": selected, "provisional": provisional, "target_hz": hz,
                                "time_limited":limited or time.monotonic()>=timeout, "cancelled": cancelled(), "owner": "bbvr-linux-perf-scan-v2"}, indent=2))
    temp.replace(report / "summary.json")
    prune_reports(report_root)
    return report, selected, hz


def identity(package, data, options, headset, hardware, ini, prepare):
    uuid = headset.get("gpu_uuid", "")
    if (uuid and hardware["gpu_uuid"] != uuid) or (not uuid and hardware["multiple_gpus"]):
        raise ValueError("Could not match the headset to a Vulkan GPU. Reconnect the headset and detect it again.")
    game = Path(options["game"]).expanduser().resolve()
    # Resolve add-ons as Play does. Only the content path enters the disposable scan profile.
    config = data / "user/config.json"
    selected = options.get("dlc", "")
    info = prepare(dict(action="inspect", game=str(game), user=str(data / "user"),
                        config=config.read_text() if config.is_file() else "", dlc=selected))
    providers = {str(p.relative_to(package)): digest(p)
                 for folder in ("dlss", "fsr4", "fsr31") for p in sorted((package/folder).rglob("*"))
                 if p.is_file()}
    return dict(schema=2, frame_hooks=prepare(dict(action="scan-timing",ini=ini)), gpu=hardware["gpu"], driver=hardware["driver"], vram=hardware["vram"], ram=hardware["ram"],
                gpu_uuid=hardware["gpu_uuid"],
                dlc=info["addon_root"],
                headset={k: headset[k] for k in ("name","width","height","max_width","max_height","refresh_hz")},
                game=str(game), eboot=digest(Path(info["executable"])), metadata=digest(Path(info["metadata"])),
                patch=digest(package/"bbvr_patch.xml"), runtime=digest(package/"shadps4"),
                providers=providers, picture=prepare(dict(action="picture-settings", ini=ini)),
                views=options.get("views","auto"), sfx=options.get("sfx",True))


def reports(root):
    completed = []
    for folder in root.glob("scan-*"):
        try:
            if folder.is_symlink():
                continue
            summary = (folder/"summary.json").lstat()
            if stat.S_ISREG(summary.st_mode):
                completed.append((summary.st_mtime_ns, folder))
        except (FileNotFoundError, NotADirectoryError):
            continue
    return [folder for _,folder in sorted(completed, reverse=True)]


def prune_reports(root):
    owned = []
    for folder in reports(root):
        try:
            file = folder/"summary.json"
            if not file.is_symlink() and file.stat().st_size < 65536 and json.loads(file.read_text()).get("owner") == "bbvr-linux-perf-scan-v2":
                owned.append(folder)
        except (OSError, ValueError, AttributeError):
            continue
    for folder in owned[3:]:
        # Never recurse into unrecognized subdirectories or externally supplied paths.
        try:
            _, _, rows = report_data(folder)
            names = {"hardware.json", "results.json", "summary.json"}
            for row in rows:
                for i in range(1, 5):
                    attempt = f"{row['id']}-{i}"
                    names.add(f"{attempt}.log")
                    names.update(f"{attempt}-{name}" for name in CRASH_RECORDS)
            files = list(folder.iterdir())
            if all(f.name in names and f.is_file() and not f.is_symlink() for f in files):
                for f in files: f.unlink()
                folder.rmdir()
        except (OSError, ValueError, KeyError, TypeError):
            continue


def report_data(folder):
    def load(name):
        file = folder/name
        if file.is_symlink() or file.stat().st_size > 4*1024*1024:
            raise ValueError("Invalid benchmark report.")
        return json.loads(file.read_text())
    summary, hardware, results = load("summary.json"), load("hardware.json"), load("results.json")
    if not isinstance(summary, dict) or not isinstance(hardware, dict) or not isinstance(results, list):
        raise ValueError("Invalid benchmark report.")
    if any(not isinstance(row, dict) for row in results):
        raise ValueError("Invalid benchmark results.")
    return summary, hardware, results


def confirmed(summary, hardware, results):
    return validated_choice(summary,hardware,results,"recommended")


def suggestion(summary, hardware, results):
    return confirmed(summary,hardware,results) or validated_choice(summary,hardware,results,"provisional")


def validated_choice(summary,hardware,results,kind):
    choice = summary.get(kind)
    hz = summary.get("target_hz")
    if (summary.get("cancelled") is not False or not isinstance(choice, dict) or
            not isinstance(hardware.get("identity"), dict) or hardware["identity"].get("schema") != 2 or type(hz) != int or
            hz != hardware.get("target_hz") or not 30 <= hz <= 240):
        return None
    for row in results:
        if (row.get("reliable" if kind=="recommended" else "provisional") is True and (row.get("meets_target") is True or row.get("near_target") is True)
                and row.get("target_hz") == hz and row.get("id") == choice.get("id")
                and row.get("graphics") == choice.get("graphics")
                and row.get("dlss_model") == choice.get("model") and row.get("upscale_focus") == choice.get("focus")
                and type(choice.get("light_foveation", False)) is bool
                and row.get("light_foveation", False) is choice.get("light_foveation", False)
                and type(choice.get("reduced_effects", False)) is bool
                and row.get("reduced_effects", False) is choice.get("reduced_effects", False)
                and type(choice.get("native")) == bool and row.get("label") == choice.get("label")
                and row.get("stereo") == ("native" if choice["native"] else "dibr")):
            return choice
    return None



def same_setup(current, saved, prepare=None, light_foveation=False, reduced_effects=False):
    if not isinstance(saved.get("headset"), dict):
        return False
    # XR runtimes can round the same nominal refresh rate differently.
    old_hmd, new_hmd = saved["headset"].copy(), current["headset"].copy()
    old_rate, new_rate = old_hmd.pop("refresh_hz", None), new_hmd.pop("refresh_hz", None)
    if not (type(old_rate) in (float, int) and type(new_rate) in (float, int) and
            abs(old_rate - new_rate) < 0.5):
        return False
    old, new = dict(saved, headset=old_hmd), dict(current, headset=new_hmd)
    measured, picture = old.pop("picture", None), new.pop("picture", None)
    if old != new:
        return False
    if measured == picture:
        return True
    # Keep the final Apply check in sync with the shared report UI, including old reports.
    if prepare is None or not isinstance(measured, list) or not isinstance(picture, list):
        return False
    return prepare(dict(action="same-scan-picture", measured=measured, current=picture,
                        light_foveation=light_foveation, reduced_effects=reduced_effects)) is True
