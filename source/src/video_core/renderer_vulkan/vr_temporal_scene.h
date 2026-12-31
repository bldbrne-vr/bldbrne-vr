// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include "video_core/renderer_vulkan/vr_camera_motion.h"
#include "video_core/renderer_vulkan/vr_dlss_focus_pass.h"
#include "video_core/renderer_vulkan/vr_object_motion.h"
#include "video_core/renderer_vulkan/vr_temporal_images.h"
#include "video_core/renderer_vulkan/vr_temporal_runtime.h"
#include <array>
#include <cstddef>
#include <span>
#include <optional>
namespace Vulkan {
// One renderer-owned stereo frame. The rasterizer supplies scene-sized attachments,
// exact uploaded cameras and draw identities; output is exposed only as a complete pair.
class VrTemporalScene {
  public:
    VrTemporalScene(const Instance &instance, Scheduler &scheduler);
    using CameraPair = std::array<std::array<float, 216>, 2>;
    using CameraBytes = VrMotionCamera::Upload;
    using Result = VrTemporalPair::Result;
    // Recovery probes must remain safe to display even if reconstruction fails: zero jitter
    // and a fresh history for both eyes. This is frame policy, not a provider resource key.
    Result Begin(uint64_t frame, const VR::Graphics::Config &accepted,
                 const VrTemporalPair::Plan &plan, bool camera_cut = false,
                 bool recovery_probe = false);
    // A frame without Begin while the provider waits, configured, for its retry
    // (vr_temporal_failure.h). No objects, jitter, camera or output, as Begin with the provider
    // OFF leaves the frame; the provider and its history are kept (the next Begin is not
    // consecutive, so it restarts the history).
    void Pause() {
        active = false;
        published = false;
        have_camera = false;
        camera_bytes_valid = false;
        output = {};
    }
    bool Preparing() const { return runtime.Preparing(); }
    bool Active() const { return active; }
    VrObjectMotion *Objects() { return active && !attempted && objects.Active() ? &objects : nullptr; }
    std::array<float, 2> Jitter() const {
        return active && !attempted ? jitter : std::array<float, 2>{};
    }
    // Called on the scene G-buffer's exact final per-eye camera upload, not UI or shadows.
    bool CaptureCamera(const CameraPair &data, float viewport_x_sign, float viewport_y_sign);
    bool CaptureCameraBytes(CameraBytes left, CameraBytes right, float viewport_x_sign,
                            float viewport_y_sign);
    // Camera/depth ambiguity is fatal for this frame; missing object vectors are not.
    void InvalidateScene() { valid_scene = false; }
    // Before Resolve: the Tonitrus flash this frame is drawn with (InFrame::StormFor its record).
    void SetFlashLevel(float level) { flash_next = level; }
    Result Resolve(const std::array<VrTemporalImages::Source, 2> &sources, float frame_ms,
                   unsigned render_drop = 0, bool allow_dynamic_region = false,
                   VrDlssFocusPass::SceneTarget* scene = nullptr);
    bool FocusActive() const { return active && runtime.FocusOn(); }
    VrTemporalSample Evaluation() const {
        return published ? evaluation : VrTemporalSample{};
    }
    bool DynamicRegionSupported() const { return dynamic_region_supported; }
    std::optional<std::array<BbDlssImage, 2>> Output() const;
    bool Merge(const std::array<vk::ImageView, 2>& scene) { return published && images.Merge(scene); }
    const std::string &Problem() const { return problem.empty() ? runtime.Problem() : problem; }

  private:
    using CameraInputs = std::array<VrMotionCamera::Input, 2>;
    bool CaptureCameraFull(const CameraInputs &data, float viewport_x_sign, float viewport_y_sign);
    VrTemporalRuntime runtime;
    VrTemporalImages images;
    VrObjectMotion objects;
    VrCameraMotion camera_motion;
    // DLSS focus (Plan::focus, the pair's DlssFocusOn): the rectangles cut out before DLSS and
    // the whole eyes composed after it, in Resolve; Output() names the whole eyes either way.
    // Without focus, dynamic resolution's smaller views cut out for the upscaler.
    VrDlssFocusPass focus_pass;
    std::string problem;
    std::string bridge_status; // the FSR 4.1 bridge's last status, written when it changes
    VR::Graphics::Config accepted;
    VrTemporalPair::Plan plan{};
    std::array<VrMotionCamera::Camera, 2> current{}, previous{};
    // Last accepted inputs for reuse this frame. The first pair remains the
    // motion reference in current, even after a subpixel IPD adjustment.
    CameraInputs camera_inputs{};
    float camera_x_sign{}, camera_y_sign{};
    bool camera_bytes_valid{};
    std::array<float, 2> jitter{}, previous_jitter{};
    std::array<BbDlssImage, 2> output{};
    uint64_t frame{}, last_frame{}, epoch{};
    VrTemporalSample evaluation{};
    bool history_cut{};
    unsigned last_render_drop{};
    uint64_t bridge_status_epoch{}; // last FSR 4.1 configuration reported after a successful resolve
    uint64_t fsr_full_epoch{}; // the provider (runtime.Epoch) whose FSR has had a full-scale frame
    bool dynamic_region_supported{};
    unsigned quality_short_side{}, quality_floor{100};
    float flash_level{}; // Tonitrus' world flash at the last resolve (TonitrusCharge::FlashJumped)
    float flash_next{};  // ... this frame's (SetFlashLevel)
    Result begin_result{Result::Disabled};
    bool begun{}, active{}, have_camera{}, have_previous{}, valid_scene{}, attempted{},
        published{}, recovery_probe{};
};
} // namespace Vulkan
