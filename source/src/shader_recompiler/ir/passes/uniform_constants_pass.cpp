// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

// Which of a program's buffers become uniform buffers (shader_recompiler/uniform_constants.h).

#include <algorithm>
#include <atomic>
#include <vector>

#include "common/logging/log.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/uniform_constants.h"

namespace Shader::Optimization {

namespace {

// Operations that name a buffer by their first argument.
bool NamesBuffer(IR::Opcode op) {
    const auto name = IR::NameOf(op);
    return name.starts_with("LoadBuffer") || name.starts_with("StoreBuffer") ||
           name.starts_with("BufferAtomic") || op == IR::Opcode::ReadConstBuffer ||
           op == IR::Opcode::DataAppend || op == IR::Opcode::DataConsume;
}

} // namespace

void UniformConstantsPass(IR::Program& program, const Profile& profile) {
    auto& info = program.info;
    if (!profile.uniform_constants || info.l_stage == LogicalStage::Compute) {
        return;
    }
    constexpr u32 MaxDwords = UniformConstants::MaxBytes / sizeof(u32);
    std::vector<u32> dwords(info.buffers.size());
    std::vector<bool> keep(info.buffers.size());
    const auto keep_storage = [&](const IR::Value& handle) {
        if (!handle.IsImmediate()) { // which one is not known: none changes
            std::ranges::fill(keep, true);
        } else if (handle.U32() < keep.size()) {
            keep[handle.U32()] = true;
        }
    };
    for (const IR::Block* const block : program.blocks) {
        for (const IR::Inst& inst : block->Instructions()) {
            const auto op = inst.GetOpcode();
            if (op == IR::Opcode::VrSpecularAa) {
                keep_storage(inst.Arg(3)); // reads it itself (emit_spirv_specular_aa.cpp)
                continue;
            }
            if (!NamesBuffer(op)) {
                continue;
            }
            const IR::Value handle = inst.Arg(0).Resolve();
            const IR::Value index = inst.NumArgs() > 1 ? inst.Arg(1).Resolve() : IR::Value{};
            if (op != IR::Opcode::ReadConstBuffer || !handle.IsImmediate() || index.IsEmpty() ||
                !index.IsImmediate() || index.U32() >= MaxDwords) {
                keep_storage(handle);
            } else if (handle.U32() < dwords.size()) {
                dwords[handle.U32()] = std::max(dwords[handle.U32()], index.U32() + 1);
            }
        }
    }
    // The buffers our own effects read beside the program's code, some of them at any place.
    const auto effect = [&](bool on, u32 buffer) {
        if (on && buffer < keep.size()) {
            keep[buffer] = true;
        }
    };
    const auto& light = info.vr_light_shadow;
    effect(light.on || light.matrix_buffer != 0, light.matrix_buffer);
    effect(light.on || light.light_buffer != 0, light.light_buffer);
    const auto& moon = info.vr_moon_shadow;
    effect(moon.on || moon.cascades_buffer != 0, moon.cascades_buffer);
    effect(true, moon.params_buffer);
    effect(info.vr_reflection.on || info.vr_reflection.buffer != 0, info.vr_reflection.buffer);
    effect(info.vr_reflection_upsample.on || info.vr_reflection_upsample.buffer != 0,
           info.vr_reflection_upsample.buffer);

    [[maybe_unused]] u32 changed = 0;
    for (u32 i = 0; i < info.buffers.size(); ++i) {
        auto& buffer = info.buffers[i];
        const bool uniform = dwords[i] != 0 && !keep[i] &&
                             buffer.buffer_type == BufferType::Guest && !buffer.IsVrHost() &&
                             !buffer.is_written && !buffer.is_formatted &&
                             buffer.used_types == IR::Type::U32;
        buffer.uniform_dwords = uniform ? static_cast<u16>(dwords[i]) : 0;
        changed += uniform;
    }
    if constexpr (Common::Log::Enabled) {
        static std::atomic<u32> programs{}, all{}, uniform{};
        all += static_cast<u32>(info.buffers.size());
        uniform += changed;
        if (const u32 n = ++programs; n % 256 == 0) {
            LOG_INFO(Render_Recompiler, "Uniform constants: {} of {} buffers in {} programs",
                     uniform.load(), all.load(), n);
        }
    }
}

} // namespace Shader::Optimization
