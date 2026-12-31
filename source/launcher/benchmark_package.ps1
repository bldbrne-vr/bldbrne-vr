# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
# Shared by release packaging and local integrity tests. Only explicit fixture files ship.
function Copy-BenchmarkPackage {
    param([Parameter(Mandatory)][string]$SourceDirectory,
          [Parameter(Mandatory)][string]$DestinationDirectory)
    $ErrorActionPreference='Stop'
    $benchmark=(Resolve-Path -LiteralPath $SourceDirectory).Path
    if((Get-Item -LiteralPath $benchmark).Attributes -band [IO.FileAttributes]::ReparsePoint){throw 'Redirected benchmark package root.'}
    if((Get-Item -LiteralPath (Join-Path $benchmark 'home')).Attributes -band [IO.FileAttributes]::ReparsePoint){throw 'Redirected benchmark save root.'}
    $manifest=Get-Content -LiteralPath (Join-Path $benchmark 'manifest.json') -Raw | ConvertFrom-Json
    if ($manifest.schema -ne 1 -or !$manifest.files.Count) { throw 'Invalid benchmark manifest.' }
    if($manifest.startup_navigation -and $manifest.startup_navigation -notin @('timed','presentation-v1')) {
        throw 'Unsupported benchmark startup protocol.'
    }
    if(!$manifest.game_versions.Count){throw 'Benchmark fixture has no validated game version.'}
    $dll=Join-Path $benchmark 'benchmark_xr.dll'
    if ((Get-FileHash -LiteralPath $dll).Hash.ToLowerInvariant() -ne $manifest.runtime_sha256) { throw 'Benchmark runtime hash mismatch.' }
    $runtimeManifest=Get-Content -LiteralPath (Join-Path $benchmark 'runtime.json') -Raw | ConvertFrom-Json
    if ($runtimeManifest.runtime.library_path -ne './benchmark_xr.dll') { throw 'Unexpected benchmark runtime library.' }
    $target=[IO.Path]::GetFullPath($DestinationDirectory)
    if(Test-Path -LiteralPath $target){throw 'Benchmark package destination already exists.'}
    New-Item -ItemType Directory -Path $target | Out-Null
    foreach($file in $manifest.files) {
        if($file.path -notmatch '^1000/savedata/CUSA[0-9]+/SPRJ0005/' -or $file.path -match '(^|[\\/])\.\.([\\/]|$)|:') { throw 'Invalid benchmark save path.' }
        $source=Join-Path (Join-Path $benchmark 'home') $file.path
        $relative=$file.path.Replace('/',[IO.Path]::DirectorySeparatorChar)
        $walk=Join-Path $benchmark 'home'
        foreach($part in $relative.Split([IO.Path]::DirectorySeparatorChar)) {
            $walk=Join-Path $walk $part
            if((Get-Item -LiteralPath $walk).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Redirected benchmark fixture path.' }
        }
        if((Get-FileHash -LiteralPath $source).Hash.ToLowerInvariant() -ne $file.sha256) { throw 'Benchmark fixture hash mismatch.' }
        $dest=Join-Path (Join-Path $target 'home') $file.path
        New-Item -ItemType Directory -Path (Split-Path $dest) -Force | Out-Null
        Copy-Item -LiteralPath $source -Destination $dest
    }
    foreach($name in @('manifest.json','runtime.json','benchmark_xr.dll')) {
        Copy-Item -LiteralPath (Join-Path $benchmark $name) -Destination (Join-Path $target $name)
    }
}

# Shared by make_release.ps1 and direct package.ps1 runs. All paths except the
# supplied package are private to this release. Never fall back to its old DLL.
function New-ReleaseBenchmarkPackage {
    param([Parameter(Mandatory)][string]$SourceDirectory,
          [Parameter(Mandatory)][string]$WorkDirectory,
          [Parameter(Mandatory)][string]$DestinationDirectory)
    $ErrorActionPreference = 'Stop'
    $fixture = Join-Path $WorkDirectory 'xr-input'
    $build = Join-Path $WorkDirectory 'xr-build'
    $fresh = Join-Path $WorkDirectory 'xr-package'
    if (Test-Path -LiteralPath $build) { throw 'Benchmark build directory must be new.' }

    # Validate the existing package and isolate only the listed save files.
    Copy-BenchmarkPackage -SourceDirectory $SourceDirectory -DestinationDirectory $fixture
    $manifest = Get-Content -LiteralPath (Join-Path $fixture 'manifest.json') -Raw | ConvertFrom-Json
    $navigation = if ($manifest.startup_navigation) { $manifest.startup_navigation } else { 'timed' }

    cmake -S (Join-Path $PSScriptRoot 'benchmark_runtime') -B $build -A x64 | Out-Host
    if ($LASTEXITCODE) { throw 'Perf Scan runtime configure failed. Check the Vulkan SDK and submodules.' }
    cmake --build $build --config Release --target benchmark_xr | Out-Host
    if ($LASTEXITCODE) { throw 'Perf Scan runtime build failed.' }
    $dll = Join-Path $build 'Release/benchmark_xr.dll'
    if (!(Test-Path -LiteralPath $dll -PathType Leaf) -or !(Get-Item -LiteralPath $dll).Length) {
        throw 'Perf Scan build produced no usable benchmark_xr.dll.'
    }

    # Recheck the save against the trusted fixture and regenerate both hashes.
    & (Join-Path $PSScriptRoot 'make_benchmark_fixture.ps1') -SaveHome (Join-Path $fixture 'home') `
        -TestRuntime $dll -OutputDirectory $fresh -GameVersions $manifest.game_versions `
        -StartupNavigation $navigation | Out-Host
    Copy-BenchmarkPackage -SourceDirectory $fresh -DestinationDirectory $DestinationDirectory
}
