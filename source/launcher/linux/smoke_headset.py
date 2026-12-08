# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Exercise the Linux launcher, emulator, Vulkan driver and MockXR together."""
import argparse
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def check(package, work):
    def probe(**settings):
        env = {k: v for k, v in os.environ.items() if not k.startswith("MOCKXR_")}
        env.update(XDG_DATA_HOME=str(work / "data"), XR_RUNTIME_JSON=str(package / "benchmark/runtime.json"),
                   MOCKXR_DUMP_DIR=str(work), MOCKXR_RATES="80", MOCKXR_REC="1800x2000", **settings)
        output = subprocess.check_output([package / "Bldbrne-VR", "--headset"], env=env, timeout=40)
        h = json.loads(output)
        assert h["name"] == "MockXR HMD" and h["benchmark_telemetry"] == 1, h
        assert h["width"] == [1800, 1800] and h["height"] == [2000, 2000], h
        return h

    headset = probe()
    uuid = headset["gpu_uuid"]
    assert re.fullmatch(r"[0-9a-f]{32}", uuid) and int(uuid, 16), headset
    assert math.isclose(headset["refresh_hz"], 80, abs_tol=0.01), headset
    hardware = json.loads(subprocess.check_output([package / "bbvr-prepare"],
        input=json.dumps(dict(action="hardware", gpu_uuid=uuid)).encode()))
    assert hardware["gpu_uuid"] == uuid and hardware["gpu"], hardware
    legacy = probe(MOCKXR_GPU_UUID=uuid, MOCKXR_NO_REFRESH_EXT="1")
    assert legacy["gpu_uuid"] == uuid and legacy["refresh_hz"] == 0, legacy
    missing = probe(MOCKXR_GPU_UUID="unavailable")
    assert not missing.get("gpu_uuid") and missing["refresh_hz"] == 0, missing


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path)
    parser.add_argument("--runtime", type=Path)
    parser.add_argument("--mock", type=Path)
    args = parser.parse_args()
    if bool(args.runtime) != bool(args.mock):
        parser.error("Supply both development binaries or use the extracted portable package.")
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp).resolve()
        package = args.package.resolve()
        if args.runtime:
            stage = work / "app"
            shutil.copytree(package, stage)
            (stage / "shadps4").symlink_to(args.runtime.resolve(strict=True))
            (stage / "benchmark/libbenchmark_xr.so").symlink_to(args.mock.resolve(strict=True))
            package = stage
        check(package, work)
    print("Linux OpenXR headset and GPU selection passed.")
