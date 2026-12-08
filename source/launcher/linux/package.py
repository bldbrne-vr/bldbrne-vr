# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Assemble a verified x86-64 Linux portable archive from native build products."""
import argparse
import json
import os
import re
from pathlib import Path
import shutil
import struct
import subprocess
import tarfile
import tempfile
import zipfile

from perf_scan import copy_fixture, digest


def elf(path, kind):
    with path.open("rb") as stream:
        header = stream.read(20)
    if (header[:6] != b"\x7fELF\x02\x01" or len(header) != 20 or
            struct.unpack_from("<HH", header, 16) not in [(t, 62) for t in kind]):
        raise ValueError(f"Expected an x86-64 Linux binary: {path}")


def runtime_requirements(stage):
    # Inspect only imports. A library can export newer versions than it needs.
    lines = ["This x86-64 Linux build imports the following system library versions.",
             "Run ldd --version to check your installed glibc.", "",
             "Component | glibc | libstdc++ (GLIBCXX)"]
    for name in ("shadps4", "bbvr-prepare", "libbbvr-ui.so", "bbvr-textures",
                 "benchmark/libbenchmark_xr.so", "dlss/libvr_dlss_stereo.so",
                 "dlss/libnvidia-ngx-dlss.so.310.9.1", "fsr31/libvr_fsr31_stereo.so",
                 "fsr4/libvr_fsr4_stereo.so", "realesrgan/realesrgan-ncnn-vulkan"):
        info = subprocess.check_output(["readelf", "--wide", "--version-info", stage/name],
                                      env=dict(os.environ, LC_ALL="C"), text=True)
        needs = info.partition("Version needs section")[2]
        versions = []
        for abi in ("GLIBC", "GLIBCXX"):
            matches = re.findall(r"\bName: " + abi + r"_([0-9]+(?:\.[0-9]+)+)\b", needs)
            versions.append(max(matches, key=lambda s: tuple(map(int, s.split("."))), default="—"))
        lines.append(" | ".join([name, *versions]))
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("launcher", "runtime", "mock", "fixture-home", "licenses", "output"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--upscaler-zip", required=True, type=Path)
    parser.add_argument("--shader-lists", type=Path, help="Runtime directory with the two prebuilt shader lists")
    parser.add_argument("--dlss-bridge", required=True, type=Path)
    parser.add_argument("--dlss-sdk", required=True, type=Path)
    parser.add_argument("--fsr31-bridge", required=True, type=Path)
    parser.add_argument("--fsr31-notices", required=True, type=Path)
    parser.add_argument("--fsr4-bridge", required=True, type=Path)
    parser.add_argument("--fsr4-manifest", required=True, type=Path,
                        help="Windows release fsr4/package.json beside its fsr4_shaders directory")
    args = parser.parse_args()
    if digest(args.upscaler_zip) != "e5aa6eb131234b87c0c51f82b89390f5e3e642b7b70f2b9bbe95b6a285a40c96":
        raise ValueError("Expected the pinned official Real-ESRGAN 20220424 Ubuntu ZIP.")
    elf(args.runtime, (2, 3))
    elf(args.mock, (3,))
    elf(args.launcher / "bbvr-prepare", (2, 3))
    elf(args.launcher / "bbvr-textures", (2, 3))
    elf(args.launcher / "libbbvr-ui.so", (3,))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent) as temp:
        temp = Path(temp)
        stage = temp / "package"
        shutil.copytree(args.launcher, stage, ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
        shutil.copytree(args.licenses, stage / "LICENSES")
        repo = Path(__file__).resolve().parents[2]
        for name in ("LICENSE", "NOTICE.md", "CREDITS.md"):
            shutil.copy2(repo / name, stage / name)
        shutil.copy2(args.runtime, stage / "shadps4")
        for folder, bridge in (("dlss", args.dlss_bridge), ("fsr4", args.fsr4_bridge), ("fsr31", args.fsr31_bridge)):
            elf(bridge, (3,))
            (stage / folder).mkdir()
            shutil.copy2(bridge, stage / folder / ("libvr_" + folder + "_stereo.so"))
        for name in ("LICENSE-AMD.txt","LICENSE-bridge.txt","LICENSE-port.txt","NOTICE-port.md","UPSTREAM.md"):
            shutil.copy2(args.fsr31_notices / name, stage / "fsr31" / name)
        ngx = args.dlss_sdk / "lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.310.9.1"
        elf(ngx, (3,))
        manifest = json.loads((args.dlss_sdk / "manifest.json").read_text())
        if manifest["commit"] != "374959484e79a640feaba44c93ac8cfb0a03f5b5" or not any(
            f["path"] == ngx.relative_to(args.dlss_sdk).as_posix() and f["sha256"] == digest(ngx)
            for f in manifest["files"]
        ):
            raise ValueError("Linux NGX library differs from the verified SDK.")
        shutil.copy2(ngx, stage / "dlss" / ngx.name)
        shutil.copy2(args.dlss_sdk / "LICENSE.txt", stage / "dlss/LICENSE.txt")
        assets = json.loads(args.fsr4_manifest.read_text())["files"]
        for filename, sha in assets.items():
            rel = Path(filename)
            if rel.parts[:1] != ("fsr4_shaders",):
                continue
            source = args.fsr4_manifest.parent / rel
            if ".." in rel.parts or source.resolve() != source.absolute() or digest(source) != sha:
                raise ValueError(f"Invalid FSR shader asset: {filename}")
            target = stage / "fsr4" / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, target)
        for model in ("native","quality","balanced","performance"):
            for size in ("1080","2160","4320"):
                guarded = f"fsr4_shaders/opt/fsr4_model_v07_i8_{model}_{size}_pass11.spv"
                if guarded not in assets:
                    raise ValueError(f"Missing guarded FSR shader: {guarded}")
        with zipfile.ZipFile(args.upscaler_zip) as archive:
            for name in ("realesrgan-ncnn-vulkan", "models/realesrgan-x4plus.param", "models/realesrgan-x4plus.bin"):
                archive.extract(name, stage / "realesrgan")
        (stage / "realesrgan/realesrgan-ncnn-vulkan").chmod(0o755)
        if args.shader_lists:
            for name in ("shader_list", "shader_list_dlc"):
                shutil.copytree(args.shader_lists / name, stage / name)
        bench = stage / "benchmark"
        shutil.copy2(args.mock, bench / "libbenchmark_xr.so")
        inputs = temp / "fixture"
        inputs.mkdir()
        shutil.copy2(bench / "fixture.json", inputs / "fixture.json")
        # Validate against the repository manifest; the source may contain other files.
        source = args.fixture_home.resolve(strict=True)
        manifest = json.loads((inputs / "fixture.json").read_text())
        for entry in manifest["files"]:
            relative = Path(entry["path"])
            file = source / relative
            if (relative.is_absolute() or ".." in relative.parts or file.resolve() != file
                    or digest(file) != entry["sha256"]):
                raise ValueError(f"Invalid benchmark fixture: {relative}")
            target = inputs / "home" / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(file, target)
        copy_fixture(inputs, bench / "home", "CUSA00207")
        (bench / "runtime.sha256").write_text(digest(bench / "libbenchmark_xr.so") + "\n")
        (stage / "LINUX-RUNTIME.txt").write_text(runtime_requirements(stage), encoding="utf-8")
        with tarfile.open(temp / "portable.tar.gz", "w:gz") as out:
            for item in sorted(stage.iterdir()):
                out.add(item, arcname=item.name)
        (temp / "portable.tar.gz").replace(args.output)


if __name__ == "__main__":
    main()
