// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <miniz.h>
#include "core/vr/ebrietas_effect_codec.h"
#include "core/vr/star_sheet.h"

namespace VR::StarSheet {
// `sheet`'s area effect archive (as the game ships it: the retail DCX container) with the sheet
// sized to `fit`; empty, when it is not that archive or its effect is not the retail one. Packed
// fast (level 1): it is made while the area loads and only ever read from memory.
inline Bytes Build(View file, const Sheet& sheet, const Fit& fit) {
    const auto dcx = EbrietasEffect::Container(file);
    if (!dcx) {
        return {};
    }
    auto raw = EbrietasEffect::Unpack(file);
    if (!raw || !Patch(*raw, sheet, fit)) {
        return {};
    }
    mz_ulong size = mz_compressBound(static_cast<mz_ulong>(raw->size()));
    Bytes stream(size);
    if (mz_compress2(stream.data(), &size, raw->data(), static_cast<mz_ulong>(raw->size()), 1) !=
        MZ_OK) {
        return {};
    }
    stream.resize(size);
    return TpfPatch::RebuildDcx(file, *dcx, stream, static_cast<std::uint32_t>(raw->size()));
}
} // namespace VR::StarSheet
