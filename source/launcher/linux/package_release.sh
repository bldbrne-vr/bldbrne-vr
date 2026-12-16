#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
# Assemble the portable from this workflow's Linux builds and verified release data.
set -euo pipefail
# Outside the workflow: BBVR_RUNTIME, BBVR_LAUNCHER and BBVR_MOCK name the three builds where they are
# not in build/, linux-launcher/ and build-mock/; BBVR_OUTPUT the archive; BBVR_SKIP_SMOKE=1 leaves out
# the smoke tests at the end (they open a hidden display and the mock headset).
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
cd "$repo"
runtime=${BBVR_RUNTIME:-build/shadps4}
launcher=${BBVR_LAUNCHER:-linux-launcher}
mock=${BBVR_MOCK:-build-mock/libbenchmark_xr.so}
: "${LINUX_VR_VERSION:?Set the public launcher version}"
[[ $(cat "$launcher/VERSION") == "$LINUX_VR_VERSION" ]]
work=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/bbvr-package.XXXXXXXX")
[[ -n "${RUNNER_TEMP:-}" ]] || trap 'rm -rf "$work"' EXIT
strip -o "$work/shadps4" "$runtime"
temporal="$repo/tools/upscalers"
headers="$repo/externals/vulkan-headers/include"

# Only platform-independent data comes from the pinned Windows package.
# Pin the archive before extracting. The packager also verifies the fixture and FSR shaders.
curl --fail --location --retry 3 -o "$work/data.zip" \
    https://github.com/bldbrne-vr/bldbrne-vr/releases/download/v0.9.79/Bldbrne-VR-win-Portable.zip
echo "db3599014753917c66ad70c2488c5e11431f7510f5ec19b08fff6e4e0e5b62a7  $work/data.zip" | sha256sum --check
unzip -q "$work/data.zip" -d "$work" 'current/benchmark/home/*' 'current/LICENSES/*' \
    'current/runtime/fsr4/package.json' 'current/runtime/fsr4/fsr4_shaders/*' \
    'current/runtime/fsr31/*.txt' 'current/runtime/fsr31/*.md' \
    'current/runtime/shader_list/*' 'current/runtime/shader_list_dlc/*'
data="$work/current"
curl --fail --location --retry 3 -o "$work/realesrgan.zip" \
    https://github.com/xinntao/Real-ESRGAN/releases/download/v0.2.5.0/realesrgan-ncnn-vulkan-20220424-ubuntu.zip

python3 "$temporal/fetch_temporal_dependencies.py" --provider dlss-linux
sdk="$temporal/local/dependencies/dlss-linux"
cmake -S "$temporal/adapted/dlss_bridge" -B "$work/dlss" -DCMAKE_BUILD_TYPE=Release \
    -DDLSS_SDK_ROOT="$sdk" -DVULKAN_INCLUDE="$headers" \
    -DVR_DLSS_PROJECT_ID=912f2bf4-a4f6-52b1-ab87-390c03f12ff9
cmake --build "$work/dlss" --target vr_dlss_stereo --parallel
cmake -S "$temporal/adapted/fsr4_bridge" -B "$work/fsr4" -DCMAKE_BUILD_TYPE=Release \
    -DVulkan_INCLUDE_DIR="$headers"
cmake --build "$work/fsr4" --target vr_fsr4_stereo --parallel

# Generate the same eleven validated LDR shader modules used by the native FSR 3.1.5 bridge.
export FSR31_SOURCE="$work/fsr31-source"
fsr_revision=c64f093404125e960813f95f1996c14780f0dd69
git init --quiet "$FSR31_SOURCE"
git -C "$FSR31_SOURCE" fetch --depth=1 https://github.com/FireBurn/FSR-Vulkan.git "$fsr_revision"
git -C "$FSR31_SOURCE" checkout --quiet --detach "$fsr_revision"
curl --fail --location --retry 3 -o "$work/dxc.tgz" \
    https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.8.2505.1/linux_dxc_2025_07_14.x86_64.tar.gz
echo "f2213da1fc99dc8778c8823078e16ba97c7f80f86a1d4520ab1adf4b462bc48c  $work/dxc.tgz" | sha256sum --check
mkdir "$work/dxc"
tar -xzf "$work/dxc.tgz" -C "$work/dxc"
PATH="$work/dxc/bin:$PATH" python3 "$temporal/adapted/fsr31_bridge/build_ldr.py"
cmake -S "$temporal/adapted/fsr31_bridge" -B "$work/fsr31" -DCMAKE_BUILD_TYPE=Release \
    -DFSR31_SOURCE="$FSR31_SOURCE" -DFSR31_PRODUCTION=ON -DVulkan_INCLUDE_DIR="$headers"
cmake --build "$work/fsr31" --target vr_fsr31_probe --parallel
if [[ $(cmake --build "$work/fsr31" --target help) == *fsr31_bridge_test* ]]; then # not in the published source
    cmake --build "$work/fsr31" --target fsr31_bridge_test --parallel
    ctest --test-dir "$work/fsr31" --output-on-failure --no-tests=error
fi

archive=${BBVR_OUTPUT:-"$repo/dist/Bldbrne-VR-linux-portable.tar.gz"}
python3 launcher/linux/package.py --launcher "$launcher" --runtime "$work/shadps4" \
    --mock "$mock" --fixture-home "$data/benchmark/home" \
    --licenses "$data/LICENSES" --shader-lists "$data/runtime" --upscaler-zip "$work/realesrgan.zip" \
    --dlss-bridge "$work/dlss/libvr_dlss_stereo.so" --dlss-sdk "$sdk" \
    --fsr31-bridge "$work/fsr31/libvr_fsr31_stereo.so" --fsr31-notices "$data/runtime/fsr31" \
    --fsr4-bridge "$work/fsr4/libvr_fsr4_stereo.so" --fsr4-manifest "$data/runtime/fsr4/package.json" \
    --output "$archive"

# Test the delivered files with disposable user data and a software X11 display.
mkdir "$work/extracted"
tar -xzf "$archive" -C "$work/extracted"
[[ $(cat "$work/extracted/VERSION") == "$LINUX_VR_VERSION" ]]
test -x "$work/extracted/shadps4"
dependencies=$(ldd "$work/extracted/shadps4")
if [[ "$dependencies" == *"not found"* || "$dependencies" == *"$repo/build/"* ]]; then
    printf 'Unresolved or build-tree runtime dependency:\n%s\n' "$dependencies" >&2
    exit 1
fi
"$work/extracted/shadps4" --help > /dev/null
[[ "${BBVR_SKIP_SMOKE:-}" != 1 ]] || exit 0
python3 launcher/linux/smoke_headset.py "$work/extracted"
python3 launcher/linux/smoke_test.py "$work/extracted"
xvfb-run -a /usr/bin/python3 launcher/linux/smoke_pointer.py "$work/extracted"
