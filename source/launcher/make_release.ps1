# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
# One release of the launcher and the game, ready to upload to a GitHub Release of
# bldbrne-vr/bldbrne-vr (the launcher's update feed: releases/latest/download).
#   .\launcher\make_release.ps1 -Version 0.2.8 -Runtime <shadps4.exe> [-ReleaseNotes notes.md]
# Then: a new GitHub Release tagged v<version>, not a draft or pre-release, with every file of
# Build/launcher-release/<version> attached. Installed launchers offer it on their next start.
#
# Launchers up to 0.2.6 were installed as BloodborneVR (update channel vr-win). They update to the
# bridge (0.2.7, built once with -Bridge), which moves them to the Bldbrne-VR installer. Every
# release carries the bridge's update feed (BridgeFeed) so they still find it at latest/download.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^\d+\.\d+\.\d+$')][string]$Version,
    [Parameter(Mandatory)][string]$Runtime,
    [string]$ReleaseNotes,
    # Supply the validated Perf Scan package. package.ps1 rebuilds its test DLL from this checkout.
    [string]$BenchmarkDirectory,
    # Also build the bridge at this version and keep its feed in BridgeFeed (0.2.7 only).
    [switch]$Bridge,
    [string]$BridgeFeed,
    # DLSS Super Resolution's folder (default: the verified one in temporal-staging); -NoDlss leaves it out.
    [string]$Dlss,
    [switch]$NoDlss,
    # Verified FSR 4 runtime; built with tools/upscalers/build_fsr4.cmd.
    [string]$Fsr4,
    [switch]$NoFsr4,
    [string]$Fsr31,
    # Include FSR 4.1.2 and rebuild our bridge. A custom package supplies only the pinned AMD DLLs.
    [string]$Fsr41,
    # The startup shader build's list; -NoShaderList leaves it out.
    [string]$ShaderList,
    [switch]$NoShaderList,
    # The Old Hunters' list (shader_list_dlc, read only when the add-on is installed); optional.
    [string]$DlcShaderList
)
$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$runtimeExe = (Resolve-Path -LiteralPath $Runtime).Path
if (!$BridgeFeed) { $BridgeFeed = Join-Path $repo 'Build/launcher-bridge-feed' }
$BridgeFeed = [IO.Path]::GetFullPath($BridgeFeed)
if (!$Bridge -and !(Test-Path -LiteralPath (Join-Path $BridgeFeed 'releases.vr-win.json'))) {
    throw "No bridge feed in $BridgeFeed. Download releases.vr-win.json, RELEASES-vr-win and the BloodborneVR-*-vr-win-full.nupkg from the bridge's GitHub Release (v0.2.7) into it."
}
if (!$ShaderList -and !$NoShaderList) {
    throw 'Give -ShaderList <folder> (the recorded list) or -NoShaderList.'
}
$work = Join-Path $repo "Build/launcher-stage-$Version"
if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }

# The launcher, stamped with the version (package.ps1 checks it).
function Build-Launcher([string]$dir, [bool]$bridge) {
    $flag = if ($bridge) { 'ON' } else { 'OFF' }
    cmake -S (Join-Path $repo 'launcher') -B $dir -A x64 "-DBBVR_VERSION=$Version" "-DBBVR_BRIDGE=$flag" | Out-Host
    if ($LASTEXITCODE) { throw 'Launcher configure failed.' }
    cmake --build $dir --config Release | Out-Host
    if ($LASTEXITCODE) { throw 'Launcher build failed.' }
    ctest --test-dir $dir -C Release --output-on-failure | Out-Host
    if ($LASTEXITCODE) { throw 'Launcher tests failed.' }

    Join-Path $dir 'Release/Bldbrne-VR.exe'
}
$launcher = Build-Launcher (Join-Path $work 'launcher') $false

# The runtime folder: shadps4.exe and DLSS Super Resolution (NVIDIA's signed nvngx_dlss.dll,
# NVIDIA's licence; package.ps1 checks them) with our bridge built with DLSS 5's chain and its
# forwarder (build_dlss5.cmd: local/dlss5-bridge-build). FSR 4 is staged below. NVIDIA's DLSS 5
# runtime is never included: players add their own in the launcher.
$runtimeDir = Join-Path $work 'runtime'
New-Item -ItemType Directory -Path $runtimeDir -Force | Out-Null
Copy-Item -LiteralPath $runtimeExe -Destination $runtimeDir
if (!$NoDlss) {
    if (!$Dlss) { $Dlss = Join-Path $repo 'tools/upscalers/local/runtimes/dlss' }
    $dlssTarget = Join-Path $runtimeDir 'dlss'
    New-Item -ItemType Directory -Path $dlssTarget -Force | Out-Null
    foreach ($file in @('nvngx_dlss.dll', 'LICENSE-NVIDIA.txt')) {
        Copy-Item -LiteralPath (Join-Path $Dlss $file) -Destination $dlssTarget
    }
    $bridgeBuild = Join-Path $repo 'tools/upscalers/local/dlss5-bridge-build'
    foreach ($file in @('vr_dlss_stereo.dll', 'nvngx.dll_dlssnr.dll')) {
        $built = Join-Path $bridgeBuild $file
        if (!(Test-Path -LiteralPath $built)) { throw "Missing $built. Run tools/upscalers/build_dlss5.cmd first." }
        # The game turns dynamic resolution off with a bridge from before 2026-12-28.
        if ($file -eq 'vr_dlss_stereo.dll' -and
            ![Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($built)).Contains('VrDlssSetCornerReductionPercent')) {
            throw "$built is out of date. Run tools/upscalers/build_dlss5.cmd again."
        }
        Copy-Item -LiteralPath $built -Destination $dlssTarget
    }
}

# Validate the pinned assets and guarded shaders before staging any FSR runtime.
if (!$NoFsr4) {
    if (!$Fsr4) { $Fsr4 = Join-Path $repo 'tools/upscalers/local/runtimes/fsr4' }
    & python (Join-Path $repo 'tools/upscalers/package_fsr4.py') `
        --assets (Join-Path $Fsr4 'fsr4_shaders') `
        --bridge (Join-Path $Fsr4 'vr_fsr4_stereo.dll') `
        --destination (Join-Path $runtimeDir 'fsr4')
    if ($LASTEXITCODE) { throw 'FSR 4 staging failed. Build its runtime first, or use -NoFsr4.' }
}

# Optional verified FSR 3.1.5 package; never collect unrelated build files.
if ($Fsr31) {
    & python (Join-Path $repo 'tools/upscalers/package_fsr31.py') --check-only $Fsr31
    if ($LASTEXITCODE) { throw 'FSR 3.1.5 package verification failed.' }
    $target = Join-Path $runtimeDir 'fsr31'
    New-Item -ItemType Directory -Path $target -Force | Out-Null
    foreach ($file in @('vr_fsr31_stereo.dll','package.json','LICENSE-bridge.txt','LICENSE-port.txt','LICENSE-AMD.txt','NOTICE-port.md','UPSTREAM.md')) {
        Copy-Item -LiteralPath (Join-Path $Fsr31 $file) -Destination $target
    }
}

# A cached package can pass verification with an older bridge. Build and test from this
# checkout in a fresh directory, separate from both the runtime and any developer build.
if ($Fsr41) {
    if (!(Test-Path -LiteralPath (Join-Path $runtimeDir 'fsr31/vr_fsr31_stereo.dll') -PathType Leaf)) {
        throw 'FSR 4.1 requires the adjacent FSR 3.1.5 fallback package; supply -Fsr31 too.'
    }
    $temporal = Join-Path $repo 'tools/upscalers'
    $verify = Join-Path $temporal 'package_fsr41.py'
    $defaultPackage = [IO.Path]::GetFullPath((Join-Path $temporal 'local/runtimes/fsr41'))
    $requested = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Fsr41)
    $customPackage = [IO.Path]::GetFullPath($requested).TrimEnd('\', '/') -ne $defaultPackage
    if ($customPackage) {
        & python -I $verify --check-only $requested
        if ($LASTEXITCODE) { throw 'Custom FSR 4.1 package verification failed.' }
    }

    $build = Join-Path $work 'fsr41'
    & (Join-Path $temporal 'build_fsr41.cmd') --release $build
    if ($LASTEXITCODE) { throw 'FSR 4.1 bridge build, tests or packaging failed.' }
    $fresh = Join-Path $build 'package'
    $target = Join-Path $runtimeDir 'fsr41'
    New-Item -ItemType Directory -Path $target | Out-Null
    foreach ($file in @('vr_fsr41_stereo.dll','LICENSE-AMD-FSR-SDK.md','LICENSE-bridge.txt','package.json')) {
        Copy-Item -LiteralPath (Join-Path $fresh $file) -Destination $target
    }
    $amdSource = if ($customPackage) { $requested } else { $fresh }
    foreach ($file in @('amd_fidelityfx_loader_vk.dll','amd_fidelityfx_upscaler_vk.dll')) {
        Copy-Item -LiteralPath (Join-Path $amdSource $file) -Destination $target
    }
    & python -I $verify --check-only $target
    if ($LASTEXITCODE) { throw 'Staged FSR 4.1 package verification failed.' }
}

# The shader lists beside shadps4.exe, where the runtime looks for them (package.ps1 checks them).
if ($ShaderList) {
    Copy-Item -LiteralPath (Resolve-Path -LiteralPath $ShaderList).Path -Destination (Join-Path $runtimeDir 'shader_list') -Recurse
}
if ($DlcShaderList) {
    Copy-Item -LiteralPath (Resolve-Path -LiteralPath $DlcShaderList).Path -Destination (Join-Path $runtimeDir 'shader_list_dlc') -Recurse
}

# The Visual C++ runtime of the newest installed Visual Studio.
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products * -property installationPath
$redist = Get-ChildItem -Path (Join-Path $vs 'VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT') -Directory |
    Sort-Object FullName | Select-Object -Last 1
if (!$redist) { throw 'No Visual C++ redistributable found.' }

$output = Join-Path $repo "Build/launcher-release/$Version"
$package = @{
    LauncherExe = $launcher
    RuntimeDirectory = $runtimeDir
    RedistDirectory = $redist.FullName
    Version = $Version
    OutputDirectory = $output
}
if ($BenchmarkDirectory) { $package.BenchmarkDirectory = (Resolve-Path -LiteralPath $BenchmarkDirectory).Path }
if ($ReleaseNotes) { $package.ReleaseNotes = (Resolve-Path -LiteralPath $ReleaseNotes).Path }
& (Join-Path $PSScriptRoot 'package.ps1') @package

if ($Bridge) {
    # The same runtime under the old id and channel. Its Start menu entry is named apart from the
    # new installer's while both exist. Only its update feed is published, never its installer.
    $bridgePackage = $package.Clone()
    $bridgePackage.LauncherExe = Build-Launcher (Join-Path $work 'launcher-bridge') $true
    $bridgePackage.OutputDirectory = Join-Path $repo "Build/launcher-release/$Version-bridge"
    $bridgePackage.PackId = 'BloodborneVR'
    $bridgePackage.Channel = 'vr-win'
    $bridgePackage.PackTitle = 'Bldbrne-VR (old installer)'
    & (Join-Path $PSScriptRoot 'package.ps1') @bridgePackage
    if (Test-Path -LiteralPath $BridgeFeed) { Remove-Item -LiteralPath $BridgeFeed -Recurse -Force }
    New-Item -ItemType Directory -Path $BridgeFeed -Force | Out-Null
    foreach ($name in @('releases.vr-win.json', 'RELEASES-vr-win', "BloodborneVR-$Version-vr-win-full.nupkg")) {
        Copy-Item -LiteralPath (Join-Path $bridgePackage.OutputDirectory $name) -Destination $BridgeFeed
    }
}

# The bridge's feed beside the new files: the JSON names exactly the packages that must be there.
$feed = Get-Content -LiteralPath (Join-Path $BridgeFeed 'releases.vr-win.json') -Raw | ConvertFrom-Json
$carried = @('releases.vr-win.json', 'RELEASES-vr-win') + @($feed.Assets | ForEach-Object { $_.FileName })
foreach ($name in $carried) {
    $file = Join-Path $BridgeFeed $name
    if (!(Test-Path -LiteralPath $file)) { throw "The bridge feed lacks $name." }
    Copy-Item -LiteralPath $file -Destination $output
}
Get-ChildItem -LiteralPath $output -File | Select-Object Name,Length
Write-Host "Upload every file of $output to a GitHub Release tagged v$Version."
