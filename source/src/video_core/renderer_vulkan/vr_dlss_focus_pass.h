// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <array>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vr_camera_motion.h"
#include "video_core/renderer_vulkan/vr_dlss_bridge.h"
#include "video_core/renderer_vulkan/vr_dlss_focus.h"
#include "video_core/texture_cache/image.h"

namespace Vulkan {

class Instance;
class Scheduler;

// Foveated upscaling's two passes around the upscaler (vr_dlss_focus.h), the same for both eyes:
//  - Crop, before it: each eye's rectangle cut out of the upscaler's whole-eye inputs (colour,
//    depth, motion) into images of its own, origin at the corner (vr_dlss_focus_crop.comp), and
//    an output of the rectangle's size: the upscaler gets them as it gets any whole eye.
//  - Compose, after it: each whole eye written from the upscaler's output inside the rectangle
//    and the render enlarged and steadied by a TAA around it, blended over a band
//    (vr_dlss_focus.comp). The TAA's history is the last composed eye: the eye's output and an
//    image of this pass's own (its size and format) take turns, one written while the other is
//    read, and the one written is the eye's output for that frame.
// The images are this pass's own (the rectangles' sizes per eye; made again when a size or
// format changes, the old ones freed after the GPU is done with them). One compute dispatch per
// eye and pass in the draw stream (push descriptors, push constants). Any Vulkan failure: one
// log line, the pass refuses from then on (the owner turns focus off: DlssFocus::Off).
class VrDlssFocusPass {
public:
    VrDlssFocusPass(const Instance& instance, Scheduler& scheduler);
    ~VrDlssFocusPass();
    // Retire crop and history images at their GPU tick when focus is switched off.
    void Release();
    VrDlssFocusPass(const VrDlssFocusPass&) = delete;
    VrDlssFocusPass& operator=(const VrDlssFocusPass&) = delete;

    // `eyes`: the provider frame's whole-eye images (colour, depth, motion sampled, GENERAL;
    // output: its format names the cut-out output's). On true they name this pass's cut-outs
    // (GENERAL), jitter and the rest unchanged; on false nothing was recorded or changed.
    // `windows`: where each cut-out is copied from (vr_dlss_focus.h DrsWindow: the rectangle
    // itself at full scale, its part of the narrower view under dynamic resolution), always into
    // the images' corner. `whole`: the rectangles are the whole eyes (dynamic resolution without
    // focus), and each eye keeps its own output. FSR always takes half-float
    // colour, including when sampling 8-bit scene views directly.
    bool Crop(std::array<BbDlssEvaluate, 2>& eyes, const std::array<DlssFocus::Rect, 2>& rects,
              const std::array<DlssFocus::DrsWindow, 2>& windows, bool whole, bool fsr,
              const std::array<VrCameraMotion::Eye, 2>* motion = nullptr);
    // Only the whole-eye crop has no later consumer of the full motion image.
    bool CanFuseMotion(const std::array<DlssFocus::DrsWindow, 2>& windows, u32 width,
                       u32 height) const;
    // Dynamic resolution without focus: what Crop's `whole` needs for these inputs, made on a
    // full-scale frame, so that the first step under load neither compiles nor allocates. False:
    // not now (too little memory: asked again about ten seconds later) or, once failed, never.
    bool PrepareWhole(const std::array<BbDlssEvaluate, 2>& eyes, u32 width, u32 height, u64 frame,
                      bool fsr);

    struct Eye {
        vk::ImageView render; // the render (the upscaler's colour input), sampled, GENERAL
        vk::ImageView motion; // the whole eye's motion vectors (render pixels), sampled, GENERAL
        BbDlssImage dlss;     // the upscaler's output of the rectangle (Crop's), GENERAL
        BbDlssImage output;   // the whole eye output (RGBA8 or RGBA16F storage), GENERAL
        DlssFocus::Rect rect;
        DlssFocus::DrsWindow window; // Crop's for this eye
    };
    // The scene the UI is drawn on (RGBA8 storage, a view a layer): Compose writes both eyes into it
    // too when it can, which saves the copy after it (-0.03 ms with DLSS and FSR on an RTX 5080,
    // 2026-12-30). `written`: it did, and the image is in GENERAL; else nothing touched it.
    struct SceneTarget {
        vk::Image image{};
        std::array<vk::ImageView, 2> views{};
        u32 width{}, height{};
        bool written{};
    };
    // `render_w/h`: the render's size; `jitter`: the frame's jitter (render pixels); `reset`: no
    // history this frame (the upscaler's own reset); `frame`: the frame's number (the history
    // only from the frame before); `drop`: dynamic resolution's (0: full scale; else the eye's
    // view is the render's middle and the whole eye follows the upscaler's sub-rectangle, its
    // window). On true `written` names each eye's composed image (its output or this pass's twin
    // of it, GENERAL): the eye's output for this frame.
    bool Compose(const std::array<Eye, 2>& eyes, u32 render_w, u32 render_h,
                 std::array<float, 2> jitter, bool reset, u64 frame,
                 std::array<BbDlssImage, 2>& written, u32 drop = 0, SceneTarget* scene = nullptr);

private:
    struct Target {
        VideoCore::UniqueImage image;
        vk::UniqueImageView view;
        vk::Format format{};
        u32 width{}, height{};
        bool fresh{};
    };
    struct EyeTargets {
        Target color, depth, motion, output;
        Target history; // the whole eye output's twin (the TAA's turns)
        VkImage latest{}; // the image holding the last composed eye (the output or the twin)
        u64 latest_frame{}; // its frame
    };
    bool Init(); // the cut-outs' part
    bool InitCompose();
    // A failure: refuse from now on (the owner turns focus off), the images freed.
    void Fail();
    bool Ensure(Target& t, vk::Format format, u32 width, u32 height, const char* name);
    // One eye's cut-out inputs, `width` x `height` each, for this colour format.
    bool EnsureInputs(u32 eye, VkFormat color, u32 width, u32 height);
    static BbDlssImage Image(const Target& t);
    const Instance& instance;
    Scheduler& scheduler;
    vk::Device device;
    vk::UniqueSampler sampler;
    vk::UniqueDescriptorSetLayout crop_set_layout, compose_set_layout;
    vk::UniquePipelineLayout crop_layout, compose_layout;
    // By format: the cut-out colour (crop) and the whole eye output (compose).
    vk::UniquePipeline crop_rgba8, crop_rgba16f, compose_rgba8, compose_rgba16f;
    // Compose with a SceneTarget; without them (a failure) the copy after it, as before.
    vk::UniqueDescriptorSetLayout scene_set_layout;
    vk::UniquePipelineLayout scene_layout;
    vk::UniquePipeline scene_rgba8, scene_rgba16f;
    vk::UniquePipelineLayout fused_layout;
    vk::UniquePipeline fused_rgba8, fused_rgba16f;
    bool fused_tried{};
    std::array<EyeTargets, 2> targets;
    bool tried{}, compose_tried{}, failed{};
    u64 whole_retry{}; // PrepareWhole: the frame to try again at
};

} // namespace Vulkan
