// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <miniz.h>

#include "core/vr/flame_spray.h"
#include "core/vr/tpf_patch.h"

namespace VR::FlameSpray {

// The game's effect archive unpacks to 44 MB; a header claiming more than this is not it.
inline constexpr u32 MaxUnpacked = 128u << 20;

// The archive's file with the flames of `serve` in it (flame_spray.h ServeFlames), packed fast: it
// is only ever read from memory; `serve` becomes what of it could be done. Empty: the game's own is
// served. At its peak it holds the archive unpacked and a third of it for the new stream.
inline Bytes Build(View file, Serve& serve) {
    const auto dcx = TpfPatch::ParseDcx(file);
    if (!dcx || dcx->unpacked > MaxUnpacked) {
        return {};
    }
    Bytes stream;
    u32 size{};
    {
        Bytes raw;
        raw.reserve(std::size_t{dcx->unpacked} + Room); // (the appended effects: no second copy)
        raw.resize(dcx->unpacked);
        mz_ulong length = dcx->unpacked;
        if (mz_uncompress(raw.data(), &length, file.data() + dcx->stream, dcx->packed) != MZ_OK ||
            length != dcx->unpacked) {
            return {};
        }
        const auto served = ServeFlames(raw, serve);
        if (!served) {
            return {};
        }
        serve = *served;
        size = static_cast<u32>(raw.size());
        // (A third of its size does; the whole bound only if not.)
        for (const mz_ulong room : {mz_ulong{size / 3 + 1024}, mz_compressBound(size)}) {
            stream.resize(room);
            mz_ulong packed = room;
            const int result = mz_compress2(stream.data(), &packed, raw.data(), size, 1);
            if (result == MZ_OK) {
                stream.resize(packed);
                break;
            }
            stream.clear();
            if (result != MZ_BUF_ERROR) {
                break;
            }
        }
    }
    return stream.empty() ? Bytes{} : TpfPatch::RebuildDcx(file, *dcx, stream, size);
}

} // namespace VR::FlameSpray
