# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
# Public domain LZMA SDK. Build only the in-process 7z decoder, never run an
# archiver or delegate destination paths to a third-party extraction tool.
include(FetchContent)
FetchContent_Declare(bbvr_lzma
    URL https://github.com/ip7z/7zip/releases/download/26.06/lzma2606.7z
    URL_HASH SHA256=1d9da340870b12712e9068be178a4436fbad785486b62aed6e2aa88ea1e3bb65
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(bbvr_lzma)
set(sdk_sources 7zArcIn 7zBuf 7zBuf2 7zCrc 7zCrcOpt 7zDec 7zStream Bcj2 Bra Bra86 BraIA64
    CpuArch Delta Lzma2Dec LzmaDec Ppmd7 Ppmd7Dec 7zFile)
list(TRANSFORM sdk_sources APPEND ".c")
list(TRANSFORM sdk_sources PREPEND "${bbvr_lzma_SOURCE_DIR}/C/")
add_library(bbvr_7z STATIC "${CMAKE_CURRENT_LIST_DIR}/mod_7z.cpp" ${sdk_sources})
target_include_directories(bbvr_7z PRIVATE "${bbvr_lzma_SOURCE_DIR}/C")
target_compile_features(bbvr_7z PRIVATE cxx_std_20)
target_compile_definitions(bbvr_7z PRIVATE Z7_PPMD_SUPPORT Z7_EXTRACT_ONLY)
