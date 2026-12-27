# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Exercise the installed Linux frontend with disposable game and runtime fixtures."""
import json
import os
from pathlib import Path
import shutil
import struct
import importlib.util
import subprocess
import sys
import tempfile
import zipfile
from unittest.mock import patch
import desktop_shortcut
import perf_scan

installed = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    pkg = root / "portable"
    pkg.mkdir()
    for name in ("Bldbrne-VR", "bbvr-prepare", "bbvr_patch.xml", "saves.py", "updates.py", "perf_scan.py"):
        shutil.copy2(installed / name, pkg / name)
    stub = pkg / "shadps4"
    stub.write_text("""#!/usr/bin/env python3
import json, os, pathlib, sys
if sys.argv[1].startswith('--benchmark-headset='):
    print("Runtime probe diagnostic")
    pathlib.Path(sys.argv[1].split('=',1)[1]).write_text('{"refresh_hz":80}')
else:
    pathlib.Path("observed.json").write_text(json.dumps([sys.argv[1:], dict(os.environ)]))
""")
    stub.chmod(0o755)
    game = root / "Bloodborne 獣"
    meta = game / "sce_sys"
    meta.mkdir(parents=True)
    data = root / "data"
    profile = data / "Bldbrne-VR"
    env = dict(os.environ, XDG_DATA_HOME=str(data), VR_NATIVE_STEREO="stale", VR_MIRROR_STABILIZE="1")
    probe = subprocess.run([pkg / "Bldbrne-VR", "--headset"], env=env, capture_output=True, check=True)
    assert json.loads(probe.stdout) == {"refresh_hz": 80}
    assert b"Runtime probe diagnostic" in probe.stderr
    def cli(*args, good=True):
        proc = subprocess.run([pkg / "Bldbrne-VR", "--play", game, *args], env=env, capture_output=True)
        assert (proc.returncode == 0) == good, proc.stderr
    def helper(action, **kwargs):
        proc = subprocess.run([pkg / "bbvr-prepare"], text=True, capture_output=True,
                              input=json.dumps(dict(game=str(game), action=action, **kwargs)))
        assert proc.returncode == 0, proc.stderr
        return json.loads(proc.stdout)
    # The --headset probe above creates user/, but no profile or game data.
    def initial_dodge(folder, ini=""):
        result = helper("initial-graphics", data_root=str(folder), ini=ini)
        return [line for line in result["ini"].splitlines() if line.startswith("dodge_iframes_extra=")]

    returning = root / "returning"
    (returning / "user/home/1000").mkdir(parents=True)
    assert not initial_dodge(returning)
    assert initial_dodge(profile, "dodge_iframes_extra=0\n") == ["dodge_iframes_extra=0"]
    exe = game / "eboot.bin"
    exe.touch()
    cli("--hz", "90", good=False)
    assert "dodge_iframes_extra=1" in (profile / "user/vr.ini").read_text().splitlines()
    assert not (profile / "user/config.json").exists()
    # Exercise an alternate layout, including the SFX site and a separately mapped data segment.
    def write_image(path, wrapped):
        with path.open("wb") as file:
            segments = [(0x2000, 0x2034000, 0x1000), (0x4000, 0x28f8000, 0x1000),
                        (0x6000, 0x4929000, 0x1000)]
            if wrapped:
                file.write(struct.pack("<I6B14xH6x", 0x1d3d154f, 0, 1, 1, 0x12, 1, 1, len(segments)))
                for i, (offset, start, size) in enumerate(segments):
                    file.write(struct.pack("<4Q", 0x800 | (i << 20), offset + 0x1000, size, size))
            file.write(struct.pack("<16sHHIQQQI6H", b"\x7fELF\x02\x01\x01\x09", 0xfe10, 62, 1,
                                   0, 64, 0, 0, 64, 56, len(segments), 0, 0, 0))
            for offset, start, size in segments:
                file.write(struct.pack("<II6Q", 1, 5, offset, start, 0, size, size, 0x1000))
            for address, signature in (
                    (0x02434ADA, "0f849a000000"), (0x02434BAC, "e4478f02"),
                    (0x02434BB6, "de478f02"), (0x04D29390, "6f12833a"),
                    (0x04D29558, "6f1283ba"), (0x02CF83E0, "554889e54157415641554154534881ecc8000000")):
                rva = address - 0x400000
                offset, start, _ = next(s for s in segments if s[1] <= rva < s[1] + s[2])
                file.seek(offset + rva - start + (0x1000 if wrapped else 0))
                file.write(bytes.fromhex(signature))
            file.truncate(0x8000)
    write_image(exe, True)
    keys = b"APP_VER\0TITLE_ID\0"
    values = b"01.09\0CUSA03173\0"
    (meta / "param.sfo").write_bytes(struct.pack("<4sIIII", b"\0PSF", 257, 52, 52+len(keys), 2)
        + struct.pack("<HHIII", 0, 0x204, 6, 6, 0) + struct.pack("<HHIII", 8, 0x204, 10, 10, 6)
        + keys + values)
    # Resolve the sibling automatically, leaving the selected base untouched.
    split = root / "split"
    base = split / "CUSA03173"
    update = split / "CUSA03173-UPDATE"
    for folder in (base, update):
        (folder / "sce_sys").mkdir(parents=True)
        shutil.copyfile(meta / "param.sfo", folder / "sce_sys/param.sfo")
    (base / "eboot.bin").write_bytes(b"short")
    write_image(update / "eboot.bin", False)
    result = subprocess.run([pkg / "bbvr-prepare"], text=True, capture_output=True,
                            input=json.dumps(dict(game=str(base), action="inspect",
                                                  user=str(profile / "user"), config="")))
    assert result.returncode == 0, result.stderr
    inspected = json.loads(result.stdout)
    assert inspected["source"] == "-UPDATE"
    assert Path(inspected["executable"]) == update / "eboot.bin"
    assert Path(inspected["metadata"]) == update / "sce_sys/param.sfo"
    assert (base / "eboot.bin").read_bytes() == b"short"
    assert Path(inspected["launch_path"]) == base / "eboot.bin"
    (base / "eboot.bin").unlink()
    (update / "eboot.bin").rename(update / "EBOOT.BIN")
    (update / "sce_sys/param.sfo").rename(update / "sce_sys/PARAM.SFO")
    (update / "sce_sys").rename(update / "SCE_SYS")
    result = subprocess.run([pkg / "bbvr-prepare"], text=True, capture_output=True,
                            input=json.dumps(dict(game=str(base), action="inspect",
                                                  user=str(profile / "user"), config="")))
    assert result.returncode == 0, result.stderr
    inspected = json.loads(result.stdout)
    assert Path(inspected["launch_path"]) == base
    assert Path(inspected["executable"]).samefile(update / "EBOOT.BIN")
    assert Path(inspected["metadata"]).samefile(update / "SCE_SYS/PARAM.SFO")
    # An invalid SELF block id cannot name a program header. Reject it before launch.
    with exe.open("r+b") as file:
        file.seek(32)
        file.write(struct.pack("<Q", 0x800 | (99 << 20)))
    result = subprocess.run([pkg / "bbvr-prepare"], text=True, capture_output=True,
                            input=json.dumps(dict(game=str(game), action="inspect",
                                                  user=str(profile / "user"), config="")))
    assert result.returncode == 1 and "does not match" in result.stderr
    write_image(exe, True)
    info = helper("inspect", user=str(profile / "user"), config="")
    assert info["enabled_mods"] == 0
    assert info["title"] == "CUSA03173" and not info["dlc_found"] and not info["addon_root"]
    # The runtime resolves relative addon_install_dir entries from the data directory.
    meta_dir = profile / "external-content" / "sce_sys"
    meta_dir.mkdir(parents=True)
    addon_keys = b"CATEGORY\0CONTENT_ID\0"
    content = b"EP9000-CUSA03173_00-SPEXPANSIONDLC03\0"
    (meta_dir / "param.sfo").write_bytes(
        struct.pack("<4sIIII", b"\0PSF", 257, 52, 52+len(addon_keys), 2)
        + struct.pack("<HHIII", 0, 0x204, 3, 3, 0)
        + struct.pack("<HHIII", 9, 0x204, len(content), len(content), 3)
        + addon_keys + b"ac\0" + content)
    external = helper("inspect", user=str(profile / "user"),
                      config=json.dumps({"General": {"addon_install_dir": "external-content"}}))
    assert external["dlc_found"] and Path(external["addon_root"]) == meta_dir.parent
    # Perf Scan reuses the selected add-on, with its own disposable save home.
    scan_user = root / "trial/user"
    trial = helper("play", user=str(scan_user), config="", ini="", patch=(pkg/"bbvr_patch.xml").read_text(),
                   hz=90, native=True, follow=False, mirror=False, dlc=external["addon_root"])
    paths = json.loads(trial["config"])["General"]
    assert trial["dlc_found"] and Path(paths["addon_install_dir"]) == meta_dir.parent
    assert Path(paths["home_dir"]) == scan_user / "home"
    cli("--stereo", "Native stereo")
    args, variables = json.loads((profile / "observed.json").read_text())
    assert variables["VR_NATIVE_STEREO"] == "1" and args[-1] == str(exe)
    assert json.loads((profile / "user/config.json").read_text())["GPU"]["vblank_frequency"] == 80
    assert args[args.index("--fullscreen")+1] == "false"
    cli("--mirror")
    args, variables = json.loads((profile / "observed.json").read_text())
    assert "VR_MIRROR_STABILIZE" not in variables
    cli("--mirror-stabilization")
    args, variables = json.loads((profile / "observed.json").read_text())
    assert variables["VR_MIRROR_STABILIZE"] == "1"
    assert args[args.index("--fullscreen")+1] == "true"
    assert "desktop_mirror_view=wide" in (profile / "user/vr.ini").read_text().splitlines()
    cli("--stereo", "DIBR", "--no-mirror")
    args, variables = json.loads((profile / "observed.json").read_text())
    assert "VR_NATIVE_STEREO" not in variables and "VR_MIRROR_STABILIZE" not in variables
    assert args[args.index("--fullscreen")+1] == "false"
    assert "desktop_mirror_view=wide" not in (profile / "user/vr.ini").read_text().splitlines()
    archive = root / "sample.zip"
    with zipfile.ZipFile(archive, "w") as zip_file:
        zip_file.writestr("dvdroot_ps4/chr/c0000.chrbnd.dcx", "fixture")
    item, = helper("import", zip=str(archive))
    assert not item["enabled"]
    report = helper("review", package=item["path"])
    item, = helper("toggle", package=item["path"], **report)
    assert item["enabled"]
    assert helper("inspect", user=str(profile / "user"), config="")["enabled_mods"] == 1
    cli("--without-imported-mods")
    assert json.loads((profile / "observed.json").read_text())[1]["VR_SKIP_MANAGED_MODS"] == "1"
    cli()
    assert "VR_SKIP_MANAGED_MODS" not in json.loads((profile / "observed.json").read_text())[1]
    assert helper("list") == [item]
    other = root / "other.zip"
    with zipfile.ZipFile(other, "w") as modzip:
        modzip.writestr("chr/c0000.chrbnd.dcx", "replacement")
    first, second = helper("import", zip=str(other))
    assert first["enabled"] and not second["enabled"]
    strict = helper("review", package=second["path"], mode="strict")
    assert strict["conflicts"] and strict["priority_changed"]
    proposed = helper("review", package=second["path"], mode="smart", position=0)
    assert proposed["warnings"] and proposed["position"] == 0 and proposed["priority_changed"]
    first, second = helper("toggle", package=second["path"], **proposed)
    assert Path(first["path"]).stem == "other"
    assert not helper("review", package=first["path"])["priority_changed"]
    reordered = helper("review", package=second["path"], mode="priority", position=0)
    first, second = helper("apply-order", package=second["path"], **reordered)
    assert first == item
    first, second = helper("toggle", package=second["path"], **reordered)
    helper("remove", package=second["path"])
    item, = helper("toggle", package=item["path"], **report)
    assert not helper("remove", package=item["path"])
    mixed = root / "mixed.zip"
    with zipfile.ZipFile(mixed, "w") as modzip:
        modzip.writestr("Main/dvdroot_ps4/chr/c0000.anibnd.dcx", "main")
        modzip.writestr("Main/plugins/weather.dll", "unsupported")
        modzip.writestr("Main/patches/weather.toml", "unsupported")
        modzip.writestr("Gems/dvdroot_ps4/chr/c0000.anibnd.dcx", "option")
        modzip.writestr("_data/chr/c0000.anibnd.dcx", "patcher data")
        modzip.writestr("setup.exe", "unsupported")
    preview = helper("import", zip=str(mixed), details=True)
    assert len(preview["folders"]) == 2 and preview["skipped"] == 4
    assert preview["bbhost_folders"] == [0]
    assert not helper("list")
    main_mod = helper("select-zip", zip=str(mixed), token=preview["token"], folder=0, details=True)
    assert main_mod["review"]["bbhost_extras"] and main_mod["review"]["files"] == 1
    assert helper("review", package=main_mod["selected"])["bbhost_extras"]
    assert not helper("remove", package=main_mod["selected"])
    chosen = helper("select-zip", zip=str(mixed), token=preview["token"], folder=1, details=True)
    assert chosen["review"]["cautions"] and not chosen["review"]["bbhost_extras"]
    content = Path(chosen["selected"]) / "content"
    assert (content / "dvdroot_ps4/chr/c0000.anibnd.dcx").read_text() == "option"
    assert sum(file.is_file() for file in content.rglob("*")) == 1
    assert not helper("remove", package=chosen["selected"])
    rows = helper("settings", ini="dynamic_resolution=0\n")
    assert {"Combat", "Controls", "Picture", "Graphics", "Items & world"} <= {r["category"] for r in rows}
    assert any(row["keys"] == ["dynamic_resolution"] and row["current"] == ["0"] for row in rows)
    turn_ini = "play_style=gamepad_third\nsnap_turn_deg=45\nsmooth_turn_deg_per_s=180\n"
    turn_keys = ["snap_turn_deg", "smooth_turn_deg_per_s"]
    turn = next(r for r in helper("settings", ini=turn_ini) if r["keys"] == turn_keys)
    assert not turn["locked"] and turn["current"] == ["0", "180"]
    assert {tuple(o["values"]) for o in turn["options"]} == {
        ("*", "90"), ("*", "120"), ("*", "180"), ("*", "240")}
    motion = next(r for r in helper("settings", ini=turn_ini, style="motion") if r["keys"] == turn_keys)
    assert not motion["locked"] and motion["current"] == ["45", "180"]
    assert any(o["values"] == ["45", "*"] for o in motion["options"])
    for provider in (0, 1, 2, 3):
        edited = helper("graphics", ini="dynamic_resolution=0\n", provider=provider, preset=2, scale=-15)
        settings = helper("graphics", ini=edited)
        assert settings["provider"] == provider and settings["scale"] == -15
        assert provider == 0 or settings["preset"] == 2
        assert "dynamic_resolution=0" in edited
    # Editing scale preserves saved providers that aren't available on Linux.
    for fields in ([1,0,4,1,2,0,1,100,80,85], [1,0,1,1,2,1,1,100,80,85]):
        ini="graphics_config="+",".join(map(str,fields))+"\n"
        changed=fields.copy()
        changed[1]=-20
        assert helper("graphics",ini=helper("graphics",ini=ini,fields=changed))["fields"]==changed
    scan_player = ("frame_hooks=0\nframe_hooks_seen=1\nwater_reflections=0\nnewgfx_096_seen=1\n"
                   "frame_overlap=1\nskip_hidden=1\nshadows_busy=0\ndynamic_resolution=1\n")
    assert helper("scan-timing", ini="frame_hooks=0\n")
    assert not helper("scan-timing", ini=scan_player)
    for native in (True, False):
        measured_ini = helper("scan-config", ini=scan_player, patch=(pkg/"bbvr_patch.xml").read_text(),
                              graphics="1,0,0,1,1,0,1,100,80,85", native=native, hz=80)["ini"]
        for required in ("refresh_hz=80", "frame_hooks=0", "frame_hooks_seen=1", "game_fps=360",
                         "frame_cap=off", "late_warp=0" if native else "late_warp=1", "fov_margin_deg=6",
                         "water_reflections=0", "newgfx_096_seen=1", "skip_hidden=1", "shadows_busy=0",
                         "frame_overlap=1", "dynamic_resolution=0"):
            assert required in measured_ini.splitlines(), required
    assert helper("scan-candidates")
    hmd = dict(name="MockXR", benchmark_telemetry=1, width=[1800,1799], height=[1900,1899],
               max_width=16384, max_height=16384, refresh_hz=0)
    perf_scan.check_headset(hmd)
    active = dict(hmd, refresh_hz=90)
    perf_scan.check_rescan(hmd, hmd)
    perf_scan.check_rescan(hmd, active)
    perf_scan.check_rescan(active, dict(active, refresh_hz=80))
    for change in (dict(refresh_hz=0), dict(refresh_hz=300), dict(name="Other"),
                   dict(width=[1800,1800]), dict(gpu_uuid="other")):
        try:
            perf_scan.check_rescan(active, dict(active, **change))
        except ValueError:
            pass
        else:
            raise AssertionError(f"Unexpected rescan accepted: {change}")
    for invalid in (dict(width=[1800]), dict(height=["1900",1900]), dict(width=[1800,True]),
                    dict(max_width=1799), dict(refresh_hz=float("nan")), dict(benchmark_telemetry=0)):
        try:
            perf_scan.check_headset(dict(hmd, **invalid))
        except ValueError:
            pass
        else:
            raise AssertionError(f"Invalid headset accepted: {invalid}")
    r = helper("scan-result", runs=[], hz=80, headset=dict(name="test", width=[1000,1000],
               height=[1000,1000], max_width=2000, max_height=2000, refresh_hz=80))
    assert r == {"results": [], "recommended": None}
    seed = helper("scan-result", runs=[], thorough=False, hardware={"multiview_limited": True},
                  hz=80, headset=dict(name="test", width=[1000,1000], height=[1000,1000],
                                      max_width=2000, max_height=2000, refresh_hz=80))
    assert seed["next"] and not seed["next"]["native"] and seed["recommended"] is None
    # A slow thorough scan must reserve a confirmation run. A failed attempt
    # still consumes time, even though its measurements cannot be recommended.
    scan = dict(hz=90, headset=active, hardware={"dlss": True, "vram": 16 << 30}, thorough=True)
    first = helper("scan-result", runs=[], **scan)["next"]
    empty = root / "empty-scan.log"
    empty.touch()
    failed = dict(id=first["id"], candidate=first, log=str(empty), cpu=[], completed=False)
    attempts = [failed] * 16
    assert helper("scan-result", runs=attempts, elapsed_seconds=1200, **scan)["next"]
    stopped = helper("scan-result", runs=attempts, elapsed_seconds=1600, **scan)
    assert stopped["time_limited"] and stopped["next"] is None

    # Synthetic native telemetry with headroom. Both scans should try Light
    # only when the runtime supports it and the player allows foveation.
    headset = dict(active, width=[1680, 1680], height=[1680, 1680])
    scan = dict(hz=90, headset=headset, hardware={"dlss": True, "vram": 16 << 30})
    base = helper("scan-result", thorough=False, runs=[], **scan)["next"]
    log = root / "foveation.log"
    window = ("VR gpu frame: 300 game frames: GPU busy per frame avg 8.0 / p50 8.0 / p99 8.1\n"
              "VR native stereo: 300 pairs, 1120x1120 per-eye source\n"
              "VR temporal native: frame 31 both eyes recorded 1680x1680, raster 1120x1120 -> 1680x1680,\n"
              "VR perf: game frames 125/s, XR frames 90/s; VRAM 4000/15000 MB\n"
              "class locomotion\nVR melee: #1 right open (attack ok=1\n"
              "VR frame times: 300 intervals (ms):" + " 8.0" * 300 + "\n")
    run = dict(id=base["id"], candidate=base, log=str(log), cpu=[], completed=True)
    for available in (True, False):
        log.write_text(("VR foveation: available\n" if available else "") +
                       "VR resolution: headset L 1680x1680 R 1680x1680, scale +0%, scene/post/output 1120x1120\n"
                       "VR resolution: S1 (FAST bit 51) whole frame 1120x1120 per eye, reconstructed by "
                       "DLSS preset 2 to 1680x1680 after the composite\n"
                       "VR projection: image 1120x1120,\n" + window * 8)
        for thorough in (False, True):
            for level in (0, 1):
                result = helper("scan-result", thorough=thorough, ini=f"foveation={level}\n",
                                runs=[run] * (2 if thorough else 1), **scan)
                assert result["results"][0]["meets_target"]
                assert (result["next"] or {}).get("light_foveation", False) == (available and level == 1)

    handle = importlib.util.spec_from_file_location("saved", pkg / "saves.py")
    saved = importlib.util.module_from_spec(handle)
    handle.loader.exec_module(saved)
    home = profile / "user/home"
    slot = home / "1000/savedata/CUSA00207/SPRJ0005/userdata0000"
    slot.parent.mkdir(parents=True)
    slot.write_bytes(b"before")
    cli("--views", "layers", "--style", "gamepad_third")
    _, variables = json.loads((profile / "observed.json").read_text())
    assert "play_style=gamepad_third" in (profile/"user/vr.ini").read_text().splitlines()
    config_path = profile/"launcher.json"
    ini_path = profile/"user/vr.ini"
    for original, expected in (("play_style=gamepad_first\n", "gamepad_first"), ("", "gamepad_third")):
        config_path.write_text(json.dumps(dict(json.loads(config_path.read_text()), style="gamepad_third")))
        ini_path.write_text(original)
        cli()
        assert "style" not in json.loads(config_path.read_text())
        assert "play_style="+expected in ini_path.read_text().splitlines()
    ini_path.write_text("play_style=motion\n")
    cli()
    assert "play_style=motion" in ini_path.read_text().splitlines()
    snapshot = Path(variables["VR_SOFT_SAVE_LAUNCHER_BACKUP"])
    assert variables["VR_NATIVE_VIEWS"] == "layers"
    assert (snapshot / slot.relative_to(home)).read_bytes() == b"before"
    slot.write_bytes(b"after")
    saved.restore(home, profile / "save_backups", snapshot)
    assert slot.read_bytes() == b"before"
    assert any((p / slot.relative_to(home)).read_bytes() == b"after"
               for p in saved.history(profile / "save_backups"))
    # Restoring by hand during interrupted soft-save recovery.
    with tempfile.TemporaryDirectory() as temp:
        base = Path(temp).resolve()
        for name in ("home", "custom home"):
            target = base / name
            backups = base / ("backups-" + name)
            marker = base / ("soft_save" if name == "home" else "soft_save_" + name) / "restore_pending"
            marker.parent.mkdir()
            marker.write_bytes(b"before_load_1_1\n0")
            unrelated = target / "1000/savedata/CUSA03173/other"
            unrelated.parent.mkdir(parents=True)
            unrelated.write_bytes(b"other")
            saved.restore(target, backups, saved.backup(target, backups))
            assert marker.exists()
            hunter = target / "1000/savedata/CUSA00207/SPRJ0005/userdata0002"
            hunter.parent.mkdir(parents=True)
            hunter.write_bytes(b"a" * 0x140000)
            incomplete = saved.backup(target, backups)
            try:
                saved.restore(target, backups, incomplete)
                raise AssertionError("incomplete save superseded recovery")
            except ValueError:
                assert marker.exists()
            hunter.with_name("userdata0010").write_bytes(b"s" * 0x40000)
            manual = saved.backup(target, backups)
            hunter.write_bytes(b"current")
            rename = Path.rename
            def locked(path, dest):
                if path == marker:
                    raise PermissionError
                return rename(path, dest)
            with patch.object(Path, "rename", locked):
                try:
                    saved.restore(target, backups, manual)
                    raise AssertionError("expected a locked journal")
                except PermissionError:
                    assert marker.exists() and hunter.read_bytes() == b"current"
            saved.restore(target, backups, manual)
            assert not marker.exists() and hunter.read_bytes() == b"a" * 0x140000

            regional = target / "1000/savedata/CUSA00900/SPRJ0005/userdata0000"
            regional.parent.mkdir(parents=True)
            regional.write_bytes(b"r" * 0x140000)
            regional.with_name("userdata0010").write_bytes(b"s" * 0x40000)
            second = marker.parent / "1000_CUSA00900" / "restore_pending"
            second.parent.mkdir()
            second.write_bytes(b"before_load_2_2\n0\n1000_CUSA00900")
            saved.restore(target, backups, manual)
            assert second.exists()
            both = saved.backup(target, backups)
            marker.write_bytes(b"before_load_1_1\n0")
            regional.write_bytes(b"interrupted")
            def locked_second(path, dest):
                if path == second:
                    raise PermissionError
                return rename(path, dest)
            with patch.object(Path, "rename", locked_second):
                try:
                    saved.restore(target, backups, both)
                    raise AssertionError("expected a locked second journal")
                except PermissionError:
                    assert marker.exists() and second.exists()
                    assert regional.read_bytes() == b"interrupted"
            saved.restore(target, backups, both)
            assert not marker.exists() and not second.exists()
            assert regional.read_bytes() == b"r" * 0x140000
    for controller in range(6):
        assert len(helper("controls", ini="", controller=controller)) > 100
        assert helper("guide", ini="", controller=controller)[0]["rows"]
        for menus in (False, True):
            pins = helper("diagram", ini="", controller=controller, menus=menus)
            assert {pin["right"] for pin in pins} == {True, False}
            assert all(0 <= pin["x"] <= 1 and 0 <= pin["y"] <= 1 for pin in pins)

    choice = seed["next"]
    applied = helper("apply-scan", ini="camera_roll=1\n", graphics=choice["graphics"],
                     native=choice["native"], focus=choice["focus"], hz=80)
    assert "camera_roll=1" in applied and "refresh_hz=80" in applied and "dlss_model=builtin" in applied
    summary = dict(recommended=choice, target_hz=80, cancelled=False)
    setup = {"schema":2,"headset":{"refresh_hz":80.01,"width":[2000,2000]},"runtime":"A"}
    hardware = dict(identity=setup, target_hz=80)
    measured = dict(id=choice["id"], label=choice["label"], target_hz=80, reliable=True,
                    meets_target=True, stereo="native" if choice["native"] else "dibr",
                    graphics=choice["graphics"], dlss_model=choice["model"], upscale_focus=choice["focus"])
    assert perf_scan.confirmed(summary,hardware,[measured]) == choice
    assert perf_scan.confirmed(dict(summary,cancelled=True),hardware,[measured]) is None
    assert perf_scan.confirmed(summary,hardware,[dict(measured,reliable=False)]) is None
    assert perf_scan.confirmed(summary,{},[measured]) is None
    single=dict(measured,reliable=False,provisional=True)
    tentative=dict(summary,recommended=None,provisional=choice)
    assert perf_scan.suggestion(tentative,hardware,[single])==choice
    assert perf_scan.suggestion(tentative,dict(hardware,identity={"schema":1}),[single]) is None
    assert perf_scan.suggestion(tentative,hardware,[dict(single,meets_target=False,near_target=False)]) is None
    assert perf_scan.confirmed(tentative,hardware,[single]) is None
    assert perf_scan.same_setup(dict(setup,headset=dict(setup["headset"],refresh_hz=80)),setup)
    assert not perf_scan.same_setup(dict(setup,runtime="B"),setup)
    assert not perf_scan.same_setup(dict(setup,headset=dict(setup["headset"],refresh_hz=90)),setup)

    # Light is measured in the isolated scan, then applied only when its report says so.
    assert choice["light_foveation"] is False
    light = dict(choice, light_foveation=True)
    assert perf_scan.confirmed(dict(summary,recommended=light),hardware,[measured]) is None
    assert perf_scan.confirmed(dict(summary,recommended=light),hardware,
                               [dict(measured,light_foveation=True)]) == light
    options = dict(graphics=light["graphics"], native=light["native"], focus=light["focus"],
                   light_foveation=True, hz=80)
    original = "foveation=1\ncolor_gamma=5\n"
    trial = helper("scan-config", ini=original, patch=(pkg/"bbvr_patch.xml").read_text(), **options)
    assert "foveation=3" in trial["ini"].splitlines()
    edited = helper("apply-scan", ini=original, **options)
    assert "foveation=3" in edited.splitlines() and "color_gamma=5" in edited.splitlines()
    preview = dict(options, before_stereo="DIBR", before_hz="80")
    assert helper("scan-preview", ini=edited, **preview)["in_use"]
    assert not helper("scan-preview", ini=edited.replace("foveation=3","foveation=1"), **preview)["in_use"]

    def picture_setup(ini):
        return dict(setup, picture=helper("picture-settings", ini=ini))
    def compare(request):
        return helper(**request)
    previous = picture_setup(original)
    recoloured = picture_setup("foveation=1\ncolor_contrast=20\ncolor_saturation=-10\n")
    assert recoloured != previous and perf_scan.same_setup(recoloured, previous, compare)
    assert not perf_scan.same_setup(dict(recoloured, runtime="B"), previous, compare)
    assert not perf_scan.same_setup(picture_setup(edited), previous, compare)
    assert perf_scan.same_setup(picture_setup(edited), previous, compare, light_foveation=True)
    assert not perf_scan.same_setup(picture_setup(edited+"\nnative_turn_warp=1\n"), previous, compare,
                                    light_foveation=True)

    test_desktop = root / "My desktop"
    with patch("desktop_shortcut.shutil.which",return_value="/mock/xdg-user-dir"), patch(
            "desktop_shortcut.subprocess.check_output",return_value=str(test_desktop)+"\n"):
        special = root / 'Hunter "VR" 100% 獣'
        target = desktop_shortcut.create(special)
        assert target.parent == test_desktop and os.access(target,os.X_OK)
        assert "100%% 獣/Bldbrne-VR" in target.read_text()
        assert desktop_shortcut.create(pkg) == target
        target.write_text("Other app")
        for existing in ("foreign","symlink"):
            if existing == "symlink":
                target.unlink()
                target.symlink_to(root / "other-app")
            try:
                desktop_shortcut.create(pkg)
            except ValueError:
                pass
            else:
                raise AssertionError("Replaced another shortcut")
print("Linux launcher smoke tests passed")
