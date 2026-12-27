// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

// Constants through the card's own path for them, on NVIDIA (VR_UNIFORM_CONSTANTS=0 turns it off;
// =1 turns it on for any card that can, for tests: nobody has measured AMD or Intel, or seen their
// drivers draw with it, so since 2026-12-27 they keep the storage buffers of 0.9.9, the user).
// Every buffer of the game was a storage buffer: each number a program reads from it (a material's
// colours, the camera, a lamp's place: 73 a pixel in the main wall program) is then a load from
// memory with its own range check on NVIDIA. A uniform buffer's numbers at fixed places are operands
// there. (AMD reads either kind the same way, as far as we know; not measured, nor is Intel.)
//
// The shader side (ir/passes/uniform_constants_pass.cpp): a buffer that its program only reads, and
// only at places fixed in the code, below MaxBytes, is declared a uniform buffer of just the bytes
// it reads (BufferResource::uniform_dwords; 0: a storage buffer, as before). The choice depends on
// the program's code alone, never on what a draw binds: every permutation that must share a layout
// with another gets the same.
//
// The host side (Rasterizer::BindBuffers): the shader adds no offset and asks for no range, so the
// binding must start at the card's alignment for uniform buffers and hold every byte read. The
// copies we make of the game's constants do (Instance::ConstantAlignment); any other buffer is
// copied to a place that does, with zeros past its end, as a read there gives. Tables the card
// itself writes are the case that matters: the scene's lighting, 176 bytes written once a frame at
// an address 16 past the alignment, is read by nearly every wall. Such a copy ends the pass being
// drawn, so it is made once per write, with every other table that changed (UniformFromGpu).
//
// Measured 2026-12-25 on an RTX 5080, off against on (FPS; the pictures within a run's own noise):
// VR native 2880x3120 Central Yharnam 87.1 -> 90.5, Forbidden Woods 80.8 -> 83.3, DLSS Quality 99.7
// -> 102.0, Old Yharnam 110.9 -> 116.0, Hamlet 169 -> 174; flat 1440p with our graphics 177 -> 187,
// with the game's own 226 -> 235 (GPU time -9%, the CPU close behind).

#include <cstdlib>
#include "common/types.h"

namespace Shader::UniformConstants {

/// The largest uniform buffer every card we use this on takes.
inline constexpr u32 MaxBytes = 64 * 1024;
// BindBuffers appends all stages to one draw-wide buffer_infos array. Each
// binding takes two descriptors in native stereo, one in flat mode or DIBR.
inline constexpr u32 MaxBindings = 40;
constexpr bool FitsLimits(u32 max_range, u32 per_stage, u32 per_set, bool stereo) {
    // Keep the existing per-stage requirement even in single-view modes.
    return max_range >= MaxBytes && per_stage >= 2 * MaxBindings &&
           per_set >= (stereo ? 2u : 1u) * MaxBindings;
}

constexpr bool Wanted(char choice, bool nvidia) {
    return choice == '1' || (nvidia && choice != '0');
}
inline bool Wanted(bool nvidia) {
    static const char choice = [] {
        const char* const value = std::getenv("VR_UNIFORM_CONSTANTS");
        return value ? value[0] : '\0';
    }();
    return Wanted(choice, nvidia);
}

} // namespace Shader::UniformConstants
