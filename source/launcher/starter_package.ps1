# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
# The install folder's starter for package.ps1: a copy of the launcher itself (launcher/install_root.h
# says why). vpk takes the stub it ships from its own vendor folder: a private copy of the tool gets
# the launcher there, so the shared tool is never changed.
#
# The exes carry only their program (2026-11-29: nothing inside them that trips an antivirus):
# resources limited to the small icon, the publisher block and the manifest, no pictures anywhere
# in them (launcher/asset_files.h), and no C++ runtime DLLs to find (the install root has none).
# Assert-ProgramOnly checks the launcher before packing and the starter vpk wrote into the package.

function Get-PeSections([byte[]]$bytes) {
    $pe = [BitConverter]::ToInt32($bytes, 0x3c)
    if ([Text.Encoding]::ASCII.GetString($bytes, $pe, 4) -ne "PE`0`0") { throw 'Not a PE file.' }
    $count = [BitConverter]::ToUInt16($bytes, $pe + 6)
    $optional = $pe + 24
    $table = $optional + [BitConverter]::ToUInt16($bytes, $pe + 20)
    $sections = for ($i = 0; $i -lt $count; $i++) {
        $o = $table + 40 * $i
        [pscustomobject]@{
            Name = [Text.Encoding]::ASCII.GetString($bytes, $o, 8).TrimEnd([char]0)
            VirtualSize = [BitConverter]::ToUInt32($bytes, $o + 8)
            VirtualAddress = [BitConverter]::ToUInt32($bytes, $o + 12)
            RawSize = [BitConverter]::ToUInt32($bytes, $o + 16)
            RawOffset = [BitConverter]::ToUInt32($bytes, $o + 20)
        }
    }
    [pscustomobject]@{ Sections = @($sections); Optional = $optional; Checksum = [BitConverter]::ToUInt32($bytes, $optional + 64) }
}

function Get-SectionBytes([byte[]]$bytes, $section) {
    $copy = [byte[]]::new($section.RawSize)
    [Array]::Copy($bytes, $section.RawOffset, $copy, 0, $section.RawSize)
    return ,$copy
}

function Get-FileOffset($info, [uint32]$rva) {
    foreach ($s in $info.Sections) {
        $span = [Math]::Max($s.VirtualSize, $s.RawSize)
        if ($rva -ge $s.VirtualAddress -and $rva -lt $s.VirtualAddress + $span) { return [int]($rva - $s.VirtualAddress + $s.RawOffset) }
    }
    throw "Address $rva is in no section."
}

# The DLLs the program needs to start: its imports and delay-loaded imports.
function Get-ImportedDlls([byte[]]$bytes, $info) {
    if ([BitConverter]::ToUInt16($bytes, $info.Optional) -ne 0x20b) { throw 'Not a 64-bit program.' }
    $directories = $info.Optional + 112
    foreach ($table in @(@{ Index = 1; Entry = 20; Name = 12 }, @{ Index = 13; Entry = 32; Name = 4 })) {
        $rva = [BitConverter]::ToUInt32($bytes, $directories + 8 * $table.Index)
        if (!$rva) { continue }
        $at = Get-FileOffset $info $rva
        while ($true) {
            $nameRva = [BitConverter]::ToUInt32($bytes, $at + $table.Name)
            if (!$nameRva) { break }
            $name = Get-FileOffset $info $nameRva
            $end = [Array]::IndexOf($bytes, [byte]0, $name)
            [Text.Encoding]::ASCII.GetString($bytes, $name, $end - $name)
            $at += $table.Entry
        }
    }
}

# A PNG or JPEG picture anywhere outside the resources (the small icon's frames are PNGs there).
function Find-PackedPicture([byte[]]$bytes, $info) {
    $latin = [Text.Encoding]::GetEncoding(28591)
    $png = $latin.GetString([byte[]](0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 0x0D, 0x49, 0x48, 0x44, 0x52))
    $jpeg = $latin.GetString([byte[]](0xFF, 0xD8, 0xFF))
    foreach ($s in $info.Sections) {
        if ($s.Name -eq '.rsrc' -or !$s.RawSize) { continue }
        $text = $latin.GetString($bytes, $s.RawOffset, $s.RawSize)
        $at = 0
        while (($at = $text.IndexOf($png, $at, [StringComparison]::Ordinal)) -ge 0) {
            # A picture has a size; code that writes PNGs keeps the header with width and height 0
            # (miniz's template).
            if ($at + 24 -le $text.Length) {
                $width = [uint32]0; $height = [uint32]0
                for ($k = 0; $k -lt 4; $k++) {
                    $width = $width * 256 + [int]$text[$at + 16 + $k]; $height = $height * 256 + [int]$text[$at + 20 + $k]
                }
                if ($width -ge 1 -and $height -ge 1 -and $width -le 16384 -and $height -le 16384) {
                    return "a $width x $height PNG picture in its $($s.Name) section"
                }
            }
            $at++
        }
        $at = 0
        while (($at = $text.IndexOf($jpeg, $at, [StringComparison]::Ordinal)) -ge 0) {
            # A JPEG: FF D8, then segments (FF, marker, length) up to its frame header (C0 to C2)
            # with a size. Code that writes JPEGs keeps only the first segments (stb's template).
            $p = $at + 2
            for ($n = 0; $n -lt 32 -and $p + 9 -lt $text.Length; $n++) {
                if ([int]$text[$p] -ne 0xFF) { break }
                $marker = [int]$text[$p + 1]
                $length = 256 * [int]$text[$p + 2] + [int]$text[$p + 3]
                if ($length -lt 2) { break }
                if ($marker -ge 0xC0 -and $marker -le 0xC2) {
                    $height = 256 * [int]$text[$p + 5] + [int]$text[$p + 6]
                    $width = 256 * [int]$text[$p + 7] + [int]$text[$p + 8]
                    if ($width -ge 1 -and $height -ge 1) { return "a $width x $height JPEG picture in its $($s.Name) section" }
                    break
                }
                $p += 2 + $length
            }
            $at++
        }
    }
    $null
}

function Assert-ProgramOnly([byte[]]$bytes, [string]$what) {
    $info = Get-PeSections $bytes
    $names = @($info.Sections.Name)
    $rsrc = [array]::IndexOf($names, '.rsrc'); $reloc = [array]::IndexOf($names, '.reloc')
    if ($rsrc -lt 0 -or $reloc -lt 0 -or $rsrc -gt $reloc) {
        throw "${what}: its resources are not before .reloc (sections: $($names -join ' '))."
    }
    if ($info.Checksum -ne 0) { throw "${what} carries a PE checksum; vpk does not update it, so it must be 0." }
    # The resource types at the root of .rsrc: icons (3, 14), the publisher block (16), the manifest
    # (24) and nothing else.
    $section = $info.Sections[$rsrc]; $root = $section.RawOffset
    $named = [BitConverter]::ToUInt16($bytes, $root + 12); $ids = [BitConverter]::ToUInt16($bytes, $root + 14)
    if ($named) { throw "${what} carries named resource types." }
    $types = @(for ($i = 0; $i -lt $ids; $i++) { [BitConverter]::ToUInt32($bytes, $root + 16 + 8 * $i) })
    $extra = @($types | Where-Object { @(3, 14, 16, 24) -notcontains $_ })
    if ($extra.Count) { throw "${what} carries resources other than the icon, publisher block and manifest (types $($extra -join ', '))." }
    foreach ($needed in @(3, 14, 16)) {
        if ($types -notcontains $needed) { throw "${what} lacks resource type $needed (3 icon, 14 icon group, 16 version)." }
    }
    # The small icon only (about 25 KB of resources): with the icon's 128 and 256 px frames (148 KB)
    # Microsoft and others called a small starter packed (VirusTotal 2026-11-29, 5/66).
    if ($section.RawSize -gt 64KB) {
        throw "${what}'s resources are $($section.RawSize) bytes: the exes carry only the small icon (launcher/assets/app-icon-small.ico)."
    }
    $picture = Find-PackedPicture $bytes $info
    if ($picture) { throw "${what} carries ${picture}: pictures ship as files (launcher/asset_files.h)." }
    # It must start alone in the install root, which has no C++ runtime DLLs: only Windows' own.
    $system = Join-Path $env:WINDIR 'System32'
    foreach ($dll in @(Get-ImportedDlls $bytes $info)) {
        $runtime = $dll -match '^(msvcp|vcruntime|vccorlib|concrt|vcomp|ucrtbased|mfc)'
        $windows = $dll -match '^(api|ext)-ms-win-' -or (Test-Path -LiteralPath (Join-Path $system $dll) -PathType Leaf)
        if ($runtime -or !$windows) { throw "${what} needs $dll, which the install root does not have: link the C++ runtime in (launcher/CMakeLists.txt)." }
    }
}

function Use-OwnStarter([string]$vpk, [string]$starter, [string]$work) {
    $copy = Join-Path $work 'vpk'
    Copy-Item -LiteralPath (Split-Path -Parent $vpk) -Destination $copy -Recurse
    $stubs = @(Get-ChildItem -LiteralPath $copy -Recurse -File -Filter 'stub_x64.exe' |
        Where-Object { $_.Directory.Name -eq 'vendor' })
    if ($stubs.Count -ne 1) { throw "Expected one vendor\stub_x64.exe in the packaging tool, found $($stubs.Count)." }
    Copy-Item -LiteralPath $starter -Destination $stubs[0].FullName -Force
    return (Join-Path $copy (Split-Path -Leaf $vpk))
}

# After packing: the install folder's starter in the package is the launcher (vpk only rewrote its
# resources, with the launcher's own), and it still carries only its program.
function Assert-PackagedStarter([string]$package, [string]$launcher) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::OpenRead($package)
    try {
        $entries = @($zip.Entries | Where-Object { $_.FullName -like 'lib/app/*_ExecutionStub.exe' })
        if ($entries.Count -ne 1) { throw "Expected one starter in the package, found $($entries.Count)." }
        $stream = $entries[0].Open(); $memory = [IO.MemoryStream]::new()
        try { $stream.CopyTo($memory) } finally { $stream.Dispose() }
        $packed = $memory.ToArray()
    } finally { $zip.Dispose() }
    $ours = [IO.File]::ReadAllBytes($launcher)
    $p = Get-PeSections $packed; $o = Get-PeSections $ours
    $packedText = Get-SectionBytes $packed ($p.Sections | Where-Object Name -eq '.text')
    $oursText = Get-SectionBytes $ours ($o.Sections | Where-Object Name -eq '.text')
    if (-not [Linq.Enumerable]::SequenceEqual($packedText, $oursText)) {
        throw 'The packaged starter is not the launcher (its code differs): vpk used another stub.'
    }
    Assert-ProgramOnly $packed 'The packaged starter'
    "Starter: the launcher, $($packed.Length) bytes, sections $(@($p.Sections.Name) -join ' ')"
}
