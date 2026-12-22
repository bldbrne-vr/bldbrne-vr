// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <boost/container/static_vector.hpp>
#include "shader_recompiler/backend/spirv/emit_spirv_instructions.h"
#include "shader_recompiler/backend/spirv/spirv_emit_context.h"
#include "shader_recompiler/vr_push_data.h"

namespace Shader::Backend::SPIRV {

struct ImageOperands {
    void Add(spv::ImageOperandsMask new_mask, Id value) {
        if (!Sirit::ValidId(value)) {
            return;
        }
        mask = static_cast<spv::ImageOperandsMask>(static_cast<u32>(mask) |
                                                   static_cast<u32>(new_mask));
        operands.push_back(value);
    }
    void Add(spv::ImageOperandsMask new_mask, Id value1, Id value2) {
        mask = static_cast<spv::ImageOperandsMask>(static_cast<u32>(mask) |
                                                   static_cast<u32>(new_mask));
        operands.push_back(value1);
        operands.push_back(value2);
    }

    void AddOffset(EmitContext& ctx, const IR::Value& offset,
                   bool can_use_runtime_offsets = false) {
        if (offset.IsEmpty()) {
            return;
        }
        if (offset.IsImmediate()) {
            const s32 operand = offset.U32();
            Add(spv::ImageOperandsMask::ConstOffset, ctx.ConstS32(operand));
            return;
        }
        IR::Inst* const inst{offset.InstRecursive()};
        if (inst->AreAllArgsImmediates()) {
            switch (inst->GetOpcode()) {
            case IR::Opcode::CompositeConstructU32x2:
                Add(spv::ImageOperandsMask::ConstOffset,
                    ctx.ConstS32(static_cast<s32>(inst->Arg(0).U32()),
                                 static_cast<s32>(inst->Arg(1).U32())));
                return;
            case IR::Opcode::CompositeConstructU32x3:
                Add(spv::ImageOperandsMask::ConstOffset,
                    ctx.ConstS32(static_cast<s32>(inst->Arg(0).U32()),
                                 static_cast<s32>(inst->Arg(1).U32()),
                                 static_cast<s32>(inst->Arg(2).U32())));
                return;
            default:
                break;
            }
        }
        if (can_use_runtime_offsets) {
            Add(spv::ImageOperandsMask::Offset, ctx.Def(offset));
        } else {
            LOG_WARNING(Render_Vulkan,
                        "Runtime offset provided to unsupported image sample instruction");
        }
    }

    void AddDerivatives(EmitContext& ctx, Id derivatives_dx, Id derivatives_dy) {
        if (!Sirit::ValidId(derivatives_dx) || !Sirit::ValidId(derivatives_dy)) {
            return;
        }
        Add(spv::ImageOperandsMask::Grad, derivatives_dx, derivatives_dy);
    }

    spv::ImageOperandsMask mask{};
    boost::container::static_vector<Id, 4> operands;
};

Id EmitImageSampleRaw(EmitContext& ctx, IR::Inst* inst, u32 handle, Id address1, Id address2,
                      Id address3, Id address4) {
    UNREACHABLE_MSG("Unreachable instruction");
}

Id EmitImageSampleImplicitLod(EmitContext& ctx, IR::Inst* inst, u32 handle, Id coords, Id bias,
                              const IR::Value& offset) {
    const auto& texture = ctx.images[handle & 0xFFFF];
    const Id image = ctx.NativeNonUniform(
        ctx.OpLoad(texture.image_type, ctx.NativeImagePointer(texture.image_type, texture.id)));
    const Id result_type = texture.data_types->Get(4);
    const Id sampler = ctx.OpLoad(ctx.sampler_type, ctx.samplers[handle >> 16]);
    const Id sampled_image =
        ctx.NativeNonUniform(ctx.OpSampledImage(texture.sampled_type, image, sampler));
    ImageOperands operands;
    operands.Add(spv::ImageOperandsMask::Bias, bias);
    operands.AddOffset(ctx, offset);
    const Id sample = ctx.OpImageSampleImplicitLod(result_type, sampled_image, coords,
                                                   operands.mask, operands.operands);
    return texture.is_integer ? ctx.OpBitcast(ctx.F32[4], sample) : sample;
}

Id EmitImageSampleExplicitLod(EmitContext& ctx, IR::Inst* inst, u32 handle, Id coords, Id lod,
                              const IR::Value& offset) {
    const auto& texture = ctx.images[handle & 0xFFFF];
    const Id image = ctx.NativeNonUniform(
        ctx.OpLoad(texture.image_type, ctx.NativeImagePointer(texture.image_type, texture.id)));
    const Id result_type = texture.data_types->Get(4);
    const Id sampler = ctx.OpLoad(ctx.sampler_type, ctx.samplers[handle >> 16]);
    const Id sampled_image =
        ctx.NativeNonUniform(ctx.OpSampledImage(texture.sampled_type, image, sampler));
    ImageOperands operands;
    operands.Add(spv::ImageOperandsMask::Lod, lod);
    operands.AddOffset(ctx, offset);
    const Id sample = ctx.OpImageSampleExplicitLod(result_type, sampled_image, coords,
                                                   operands.mask, operands.operands);
    return texture.is_integer ? ctx.OpBitcast(ctx.F32[4], sample) : sample;
}

Id EmitImageSampleDrefImplicitLod(EmitContext& ctx, IR::Inst* inst, u32 handle, Id coords, Id dref,
                                  Id bias, const IR::Value& offset) {
    const auto& texture = ctx.images[handle & 0xFFFF];
    const Id image = ctx.NativeNonUniform(
        ctx.OpLoad(texture.image_type, ctx.NativeImagePointer(texture.image_type, texture.id)));
    const Id result_type = texture.data_types->Get(1);
    const Id sampler = ctx.OpLoad(ctx.sampler_type, ctx.samplers[handle >> 16]);
    const Id sampled_image =
        ctx.NativeNonUniform(ctx.OpSampledImage(texture.sampled_type, image, sampler));
    ImageOperands operands;
    operands.Add(spv::ImageOperandsMask::Bias, bias);
    operands.AddOffset(ctx, offset);
    const Id sample = ctx.OpImageSampleDrefImplicitLod(result_type, sampled_image, coords, dref,
                                                       operands.mask, operands.operands);
    const Id sample_typed = texture.is_integer ? ctx.OpBitcast(ctx.F32[1], sample) : sample;
    return ctx.OpCompositeConstruct(ctx.F32[4], sample_typed, ctx.f32_zero_value,
                                    ctx.f32_zero_value, ctx.f32_zero_value);
}

Id EmitImageSampleDrefExplicitLod(EmitContext& ctx, IR::Inst* inst, u32 handle, Id coords, Id dref,
                                  Id lod, const IR::Value& offset) {
    const auto& texture = ctx.images[handle & 0xFFFF];
    const Id image = ctx.NativeNonUniform(
        ctx.OpLoad(texture.image_type, ctx.NativeImagePointer(texture.image_type, texture.id)));
    const Id result_type = texture.data_types->Get(1);
    const Id sampler = ctx.OpLoad(ctx.sampler_type, ctx.samplers[handle >> 16]);
    const Id sampled_image =
        ctx.NativeNonUniform(ctx.OpSampledImage(texture.sampled_type, image, sampler));
    ImageOperands operands;
    operands.Add(spv::ImageOperandsMask::Lod, lod);
    operands.AddOffset(ctx, offset);
    const Id sample = ctx.OpImageSampleDrefExplicitLod(result_type, sampled_image, coords, dref,
                                                       operands.mask, operands.operands);
    const Id sample_typed = texture.is_integer ? ctx.OpBitcast(ctx.F32[1], sample) : sample;
    return ctx.OpCompositeConstruct(ctx.F32[4], sample_typed, ctx.f32_zero_value,
                                    ctx.f32_zero_value, ctx.f32_zero_value);
}

Id EmitImageGather(EmitContext& ctx, IR::Inst* inst, u32 handle, Id coords,
                   const IR::Value& offset) {
    const auto& texture = ctx.images[handle & 0xFFFF];
    const Id image = ctx.NativeNonUniform(
        ctx.OpLoad(texture.image_type, ctx.NativeImagePointer(texture.image_type, texture.id)));
    const Id result_type = texture.data_types->Get(4);
    const Id sampler = ctx.OpLoad(ctx.sampler_type, ctx.samplers[handle >> 16]);
    const Id sampled_image =
        ctx.NativeNonUniform(ctx.OpSampledImage(texture.sampled_type, image, sampler));
    const u32 comp = inst->Flags<IR::TextureInstInfo>().gather_comp.Value();
    ImageOperands operands;
    operands.AddOffset(ctx, offset, true);
    const Id texels = ctx.OpImageGather(result_type, sampled_image, coords, ctx.ConstU32(comp),
                                        operands.mask, operands.operands);
    return texture.is_integer ? ctx.OpBitcast(ctx.F32[4], texels) : texels;
}

Id EmitImageGatherDref(EmitContext& ctx, IR::Inst* inst, u32 handle, Id coords,
                       const IR::Value& offset, Id dref) {
    const auto& texture = ctx.images[handle & 0xFFFF];
    const Id image = ctx.NativeNonUniform(
        ctx.OpLoad(texture.image_type, ctx.NativeImagePointer(texture.image_type, texture.id)));
    const Id result_type = texture.data_types->Get(4);
    const Id sampler = ctx.OpLoad(ctx.sampler_type, ctx.samplers[handle >> 16]);
    const Id sampled_image =
        ctx.NativeNonUniform(ctx.OpSampledImage(texture.sampled_type, image, sampler));
    ImageOperands operands;
    operands.AddOffset(ctx, offset, true);
    const Id texels = ctx.OpImageDrefGather(result_type, sampled_image, coords, dref, operands.mask,
                                            operands.operands);
    return texture.is_integer ? ctx.OpBitcast(ctx.F32[4], texels) : texels;
}

Id EmitImageQueryDimensions(EmitContext& ctx, IR::Inst* inst, u32 handle, Id lod, bool has_mips) {
    const auto& texture = ctx.images[handle & 0xFFFF];
    const Id image = ctx.NativeNonUniform(
        ctx.OpLoad(texture.image_type, ctx.NativeImagePointer(texture.image_type, texture.id)));
    const auto sharp = ctx.info.images[handle & 0xFFFF].GetSharp(ctx.info);
    const Id zero = ctx.u32_zero_value;
    const auto mips{[&] { return has_mips ? ctx.OpImageQueryLevels(ctx.U32[1], image) : zero; }};
    const bool uses_lod{texture.view_type != AmdGpu::ImageType::Color2DMsaa && !texture.is_storage};
    const auto query{[&](Id type) {
        return uses_lod ? ctx.OpImageQuerySizeLod(type, image, lod)
                        : ctx.OpImageQuerySize(type, image);
    }};
    switch (texture.view_type) {
    case AmdGpu::ImageType::Color1D:
        return ctx.OpCompositeConstruct(ctx.U32[4], query(ctx.U32[1]), zero, zero, mips());
    case AmdGpu::ImageType::Color1DArray:
    case AmdGpu::ImageType::Color2D:
    case AmdGpu::ImageType::Color2DMsaa:
        return ctx.OpCompositeConstruct(ctx.U32[4], query(ctx.U32[2]), zero, mips());
    case AmdGpu::ImageType::Color2DArray:
    case AmdGpu::ImageType::Color3D:
        return ctx.OpCompositeConstruct(ctx.U32[4], query(ctx.U32[3]), mips());
    default:
        UNREACHABLE_MSG("SPIR-V Instruction");
    }
}

Id EmitImageQueryLod(EmitContext& ctx, IR::Inst* inst, u32 handle, Id coords) {
    const auto& texture = ctx.images[handle & 0xFFFF];
    const Id image = ctx.NativeNonUniform(
        ctx.OpLoad(texture.image_type, ctx.NativeImagePointer(texture.image_type, texture.id)));
    const Id sampler = ctx.OpLoad(ctx.sampler_type, ctx.samplers[handle >> 16]);
    const Id sampled_image =
        ctx.NativeNonUniform(ctx.OpSampledImage(texture.sampled_type, image, sampler));
    const Id zero{ctx.f32_zero_value};
    return ctx.OpImageQueryLod(ctx.F32[2], sampled_image, coords);
}

Id EmitImageGradient(EmitContext& ctx, IR::Inst* inst, u32 handle, Id coords, Id derivatives_dx,
                     Id derivatives_dy, const IR::Value& offset, const IR::Value& lod_clamp) {
    const auto& texture = ctx.images[handle & 0xFFFF];
    const Id image = ctx.NativeNonUniform(
        ctx.OpLoad(texture.image_type, ctx.NativeImagePointer(texture.image_type, texture.id)));
    const Id result_type = texture.data_types->Get(4);
    const Id sampler = ctx.OpLoad(ctx.sampler_type, ctx.samplers[handle >> 16]);
    const Id sampled_image =
        ctx.NativeNonUniform(ctx.OpSampledImage(texture.sampled_type, image, sampler));
    ImageOperands operands;
    operands.AddDerivatives(ctx, derivatives_dx, derivatives_dy);
    operands.AddOffset(ctx, offset);
    const Id sample = ctx.OpImageSampleExplicitLod(result_type, sampled_image, coords,
                                                   operands.mask, operands.operands);
    return texture.is_integer ? ctx.OpBitcast(ctx.F32[4], sample) : sample;
}

// VrBumpSample (ir/passes/parallax.h BumpGaps; parallax_pass.cpp MoveReads): a 2D implicit-detail
// read of a material whose bump map may be a height map. For a draw that moves (its pushed depth
// above 0, the same for every pixel of the draw) the read is made at `moved` with `coords`' own
// change across the pixel (times 2^bias) as its gradients: the spot the view ray met, at the
// detail level of the unmoved surface. For every other draw, and without the push data, it is
// the game's own read at `coords`, untouched.
Id EmitVrBumpSample(EmitContext& ctx, IR::Inst* inst, u32 handle, Id coords, Id moved, Id bias,
                    const IR::Value& offset) {
    const auto& texture = ctx.images[handle & 0xFFFF];
    const Id image = ctx.NativeNonUniform(
        ctx.OpLoad(texture.image_type, ctx.NativeImagePointer(texture.image_type, texture.id)));
    const Id result_type = texture.data_types->Get(4);
    const Id sampler = ctx.OpLoad(ctx.sampler_type, ctx.samplers[handle >> 16]);
    // (Paired where it is read: an OpSampledImage must be in the block that uses it.)
    const auto sampled_image = [&] {
        return ctx.NativeNonUniform(ctx.OpSampledImage(texture.sampled_type, image, sampler));
    };
    const auto plain = [&] {
        ImageOperands operands;
        operands.Add(spv::ImageOperandsMask::Bias, bias);
        operands.AddOffset(ctx, offset);
        const Id sample = ctx.OpImageSampleImplicitLod(result_type, sampled_image(), coords,
                                                       operands.mask, operands.operands);
        return texture.is_integer ? ctx.OpBitcast(ctx.F32[4], sample) : sample;
    };
    if (!ctx.UsesVrPushData()) {
        return plain();
    }
    const Id result = ctx.AddGlobalVariable(
        ctx.TypePointer(spv::StorageClass::Private, ctx.F32[4]), spv::StorageClass::Private);
    ctx.interfaces.push_back(result);
    const Id moves = ctx.OpFOrdGreaterThan(ctx.U1[1], ctx.PushF32(VrPushData::BumpDepthIndex),
                                           ctx.ConstF32(0.0f));
    const Id moved_label = ctx.OpLabel(), plain_label = ctx.OpLabel(), merge = ctx.OpLabel();
    ctx.OpSelectionMerge(merge, spv::SelectionControlMask::MaskNone);
    ctx.OpBranchConditional(moves, moved_label, plain_label);
    ctx.AddLabel(moved_label);
    {
        // (The plain derivatives, as an implicit read takes them: a flat blue drawn on this
        // path reads the same detail level as on the plain one.)
        Id dx = ctx.OpDPdx(ctx.F32[2], coords);
        Id dy = ctx.OpDPdy(ctx.F32[2], coords);
        if (Sirit::ValidId(bias)) {
            const Id grow = ctx.OpExp2(ctx.F32[1], bias);
            dx = ctx.OpVectorTimesScalar(ctx.F32[2], dx, grow);
            dy = ctx.OpVectorTimesScalar(ctx.F32[2], dy, grow);
        }
        ImageOperands operands;
        operands.AddDerivatives(ctx, dx, dy);
        operands.AddOffset(ctx, offset);
        const Id sample = ctx.OpImageSampleExplicitLod(result_type, sampled_image(), moved,
                                                       operands.mask, operands.operands);
        ctx.OpStore(result, texture.is_integer ? ctx.OpBitcast(ctx.F32[4], sample) : sample);
    }
    ctx.OpBranch(merge);
    ctx.AddLabel(plain_label);
    ctx.OpStore(result, plain());
    ctx.OpBranch(merge);
    ctx.AddLabel(merge);
    // Only the recognized normal map of a map material. The draw-uniform switch
    // keeps the extra texture fetch out of the off path, including on flat tiles.
    if (!texture.is_integer && ctx.info.vr_bump_image != 0xff &&
        (handle & 0xffffu) == ctx.info.vr_bump_image) {
        const Id strength = ctx.PushF32(VrPushData::StoneDetailIndex);
        const Id detail = ctx.OpLabel(), done = ctx.OpLabel();
        const Id enabled = ctx.OpFOrdGreaterThan(ctx.U1[1], strength, ctx.ConstF32(0.0f));
        ctx.OpSelectionMerge(done, spv::SelectionControlMask::DontFlatten);
        ctx.OpBranchConditional(enabled, detail, done);
        ctx.AddLabel(detail);
        const auto f = ctx.F32[1];
        const auto scale = [&](Id uv) {
            return ctx.OpVectorTimesScalar(ctx.F32[2], uv, ctx.ConstF32(6.0f));
        };
        const auto saturate = [&](Id x) {
            return ctx.OpFClamp(f, x, ctx.ConstF32(0.0f), ctx.ConstF32(1.0f));
        };
        Id dx = ctx.OpDPdx(ctx.F32[2], coords);
        Id dy = ctx.OpDPdy(ctx.F32[2], coords);
        if (Sirit::ValidId(bias)) {
            const Id grow = ctx.OpSelect(f, moves, ctx.OpExp2(f, bias), ctx.ConstF32(1.0f));
            dx = ctx.OpVectorTimesScalar(ctx.F32[2], dx, grow);
            dy = ctx.OpVectorTimesScalar(ctx.F32[2], dy, grow);
        }
        const Id footprint = ctx.OpFMax(f, ctx.OpDot(f, dx, dx), ctx.OpDot(f, dy, dy));
        const Id fade = saturate(ctx.OpFSub(f, ctx.ConstF32(1.15f),
                                             ctx.OpFMul(f, ctx.ConstF32(106250.0f), footprint)));
        // Distant surfaces contribute nothing. Compute derivatives above this
        // per-pixel branch and use explicit gradients inside it.
        const Id near_label = ctx.OpLabel(), near_done = ctx.OpLabel();
        const Id visible = ctx.OpFOrdGreaterThan(ctx.U1[1], fade, ctx.ConstF32(0.0f));
        ctx.OpSelectionMerge(near_done, spv::SelectionControlMask::DontFlatten);
        ctx.OpBranchConditional(visible, near_label, near_done);
        ctx.AddLabel(near_label);
        const Id amount = ctx.OpFMul(f, strength, fade);
        const Id uv = scale(ctx.OpSelect(ctx.F32[2], moves, moved, coords));
        ImageOperands grad;
        grad.AddDerivatives(ctx, scale(dx), scale(dy));
        const Id extra = ctx.OpImageSampleExplicitLod(result_type, sampled_image(), uv, grad.mask,
                                                      grad.operands);
        Id value = ctx.OpLoad(ctx.F32[4], result);
        // Preserve the height and material mask in blue and alpha.
        for (u32 i = 0; i < 2; ++i) {
            const Id grain = ctx.OpFSub(f, ctx.OpCompositeExtract(f, extra, i), ctx.ConstF32(0.5f));
            const Id base = ctx.OpCompositeExtract(f, value, i);
            const Id channel = saturate(ctx.OpFAdd(f, base, ctx.OpFMul(f, grain, amount)));
            value = ctx.OpCompositeInsert(ctx.F32[4], channel, value, i);
        }
        ctx.OpStore(result, value);
        ctx.OpBranch(near_done);
        ctx.AddLabel(near_done);
        ctx.OpBranch(done);
        ctx.AddLabel(done);
    }
    return ctx.OpLoad(ctx.F32[4], result);
}

Id EmitImageRead(EmitContext& ctx, IR::Inst* inst, u32 handle, Id coords, Id lod, Id ms) {
    const auto& texture = ctx.images[handle & 0xFFFF];
    const Id color_type = texture.data_types->Get(4);
    ImageOperands operands;
    Id texel;
    if (!texture.is_storage) {
        const Id image = ctx.NativeNonUniform(
            ctx.OpLoad(texture.image_type, ctx.NativeImagePointer(texture.image_type, texture.id)));
        if (texture.view_type == AmdGpu::ImageType::Color2DMsaa) {
            // GCN hardware wraps out-of-range MSAA sample indices
            if (Sirit::ValidId(ms)) {
                const Id sample_count = ctx.OpImageQuerySamples(ctx.U32[1], image);
                const Id wrapped_ms = ctx.OpUMod(ctx.U32[1], ms, sample_count);
                operands.Add(spv::ImageOperandsMask::Sample, wrapped_ms);
            }
        } else {
            if (Sirit::ValidId(ms)) {
                LOG_ERROR(Render_Recompiler, "image is not MS but ms operand is provided");
            }
            operands.Add(spv::ImageOperandsMask::Lod, lod);
            operands.Add(spv::ImageOperandsMask::Sample, ms);
        }
        texel = ctx.OpImageFetch(color_type, image, coords, operands.mask, operands.operands);
    } else {
        Id image_ptr = ctx.NativeImagePointer(texture.image_type, texture.id);
        if (ctx.profile.supports_image_load_store_lod) {
            operands.Add(spv::ImageOperandsMask::Lod, lod);
        } else if (Sirit::ValidId(lod)) {
#if 1
            // It's confusing what interactions will cause this code path so leave it as
            // unreachable until a case is found.
            // Normally IMAGE_LOAD_MIP should translate -> OpImageFetch
            UNREACHABLE_MSG("Unsupported ImageRead with Lod");
#else
            LOG_WARNING(Render, "Fallback for ImageRead with LOD");
            ASSERT(texture.mip_fallback_mode == MipStorageFallbackMode::DynamicIndex);
            const Id single_image_ptr_type =
                ctx.TypePointer(spv::StorageClass::UniformConstant, texture.image_type);
            image_ptr = ctx.runtime_info.native_stereo ? ctx.NativeImagePointer(texture.image_type, texture.id, lod) : ctx.OpAccessChain(single_image_ptr_type, image_ptr, std::array{lod});
#endif
        }
        const Id image = ctx.NativeNonUniform(ctx.OpLoad(texture.image_type, image_ptr));
        texel = ctx.OpImageRead(color_type, image, coords, operands.mask, operands.operands);
    }
    return texture.is_integer ? ctx.OpBitcast(ctx.F32[4], texel) : texel;
}

void EmitImageWrite(EmitContext& ctx, IR::Inst* inst, u32 handle, Id coords, Id lod, Id ms,
                    Id color) {
    const auto& texture = ctx.images[handle & 0xFFFF];
    Id image_ptr = ctx.NativeImagePointer(texture.image_type, texture.id);
    const Id color_type = texture.data_types->Get(4);
    ImageOperands operands;
    operands.Add(spv::ImageOperandsMask::Sample, ms);
    if (ctx.profile.supports_image_load_store_lod) {
        operands.Add(spv::ImageOperandsMask::Lod, lod);
    } else if (Sirit::ValidId(lod)) {
        LOG_WARNING(Render, "Fallback for ImageWrite with LOD");
        ASSERT(texture.mip_fallback_mode == MipStorageFallbackMode::DynamicIndex);
        const Id single_image_ptr_type =
            ctx.TypePointer(spv::StorageClass::UniformConstant, texture.image_type);
        image_ptr = ctx.runtime_info.native_stereo ? ctx.NativeImagePointer(texture.image_type, texture.id, lod) : ctx.OpAccessChain(single_image_ptr_type, image_ptr, std::array{lod});
    }
    const Id image = ctx.NativeNonUniform(ctx.OpLoad(texture.image_type, image_ptr));
    const Id texel = texture.is_integer ? ctx.OpBitcast(color_type, color) : color;
    ctx.OpImageWrite(image, coords, texel, operands.mask, operands.operands);
}

Id EmitCubeFaceIndex(EmitContext& ctx, IR::Inst* inst, Id cube_coords) {
    if (ctx.profile.supports_native_cube_calc) {
        return ctx.OpCubeFaceIndexAMD(ctx.F32[1], cube_coords);
    } else {
        UNREACHABLE_MSG("SPIR-V Instruction");
    }
}

} // namespace Shader::Backend::SPIRV
