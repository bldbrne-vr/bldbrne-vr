// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#include "core/vr/s1_dynamic_resolution.h"
#include "video_core/renderer_vulkan/vr_temporal_scene.h"
#include "video_core/renderer_vulkan/vr_fsr4_interleave.h"
#include "video_core/renderer_vulkan/vr_dlss_direct.h"
#include "video_core/renderer_vulkan/vr_upscaler_fast.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdlib>
#include <nlohmann/json.hpp>
#include "common/logging/log.h"
#include "common/render_diagnostic.h"
#include "video_core/renderer_vulkan/vr_temporal_optimizations.h"
#include "core/vr/tonitrus_charge.h"
namespace Vulkan {
namespace {
float Halton(uint32_t n, uint32_t base) {
    float value = 0, step = 1;
    while (n) {
        step /= float(base);
        value += step * float(n % base);
        n /= base;
    }
    return value;
}
} // namespace
VrTemporalScene::VrTemporalScene(const Instance &i, Scheduler &s)
    : runtime(i, s), images(i, s), objects(i, s), camera_motion(i, s), focus_pass(i, s) {}

VrTemporalScene::Result VrTemporalScene::Begin(uint64_t id, const VR::Graphics::Config &config,
                                               const VrTemporalPair::Plan &next, bool cut, bool probe) {
    // Do not apply a menu acceptance midway through a stereo frame or begin history twice.
    if (begun && id == frame)
        return begin_result;
    if (begun && id < frame) {
        active = false;
        published = false;
        have_previous = false;
        runtime.ResetHistory();
        return begin_result = Result::Invalid;
    }
    recovery_probe = probe;
    cut = cut || recovery_probe;
    history_cut = cut;
    const bool consecutive = begun && frame != UINT64_MAX && id == frame + 1;
    const bool provider_changed = config.upscaler != accepted.upscaler || config.dlss5 != accepted.dlss5;
    const bool plan_changed = next != plan;
    if (!consecutive || cut || plan_changed || provider_changed ||
        VR::Graphics::EffectiveProfile(config) != VR::Graphics::EffectiveProfile(accepted)) {
        have_previous = false;
        runtime.ResetHistory();
    }
    problem.clear();
    frame = id;
    begun = true;
    // Retire old whole-eye staging on a provider or size change, never for a
    // transient loss of eligibility (menus, a missing layer or a missed capture).
    if ((plan_changed || provider_changed) && accepted.upscaler != VR::Graphics::Upscaler::Off) {
        const bool retire_whole = !plan.focus[0].On() && (provider_changed || plan.eyes[0] != next.eyes[0]);
        if (retire_whole || config.upscaler == VR::Graphics::Upscaler::Off ||
            (plan.focus[0].On() && !next.focus[0].On()))
            focus_pass.Release();
    }
    accepted = config;
    plan = next;
    active = false;
    have_camera = false;
    camera_bytes_valid = false;
    valid_scene = true;
    attempted = false;
    published = false;
    output = {};
    const auto result = runtime.Begin(accepted, plan);
    if (result != Result::Ready) {
        objects.Begin(accepted, false, frame, runtime.Epoch());
        if (result == Result::Pending && !provider_changed)
            images.Suspend(plan);
        else
            images.Release();
        have_previous = false;
        return begin_result = result;
    }
    // Native multiview renders one size for both eyes. Reject unsupported reverse-depth
    // cameras rather than feeding the normal-depth motion shader incorrect reprojection.
    if (plan.inverted || plan.eyes[0].input_width != plan.eyes[1].input_width ||
        plan.eyes[0].input_height != plan.eyes[1].input_height) {
        have_previous = false;
        return begin_result = Result::Invalid;
    }
    if (epoch != runtime.Epoch())
        have_previous = false;
    epoch = runtime.Epoch();
    // Object history is optional. A busy history slot or unavailable buffers must not
    // stop reconstruction: PrepareRead returns no stale targets while objects is inactive,
    // and the composer generates camera-only vectors for both eyes.
    objects.Begin(accepted, true, frame, epoch, cut);
    const auto &size = plan.eyes[0];
    const uint32_t phases = Motion::JitterPhases(size.input_width, size.output_width);
    const uint32_t sample = uint32_t(frame % phases) + 1;
    jitter = recovery_probe ? std::array<float, 2>{}
                            : std::array<float, 2>{Halton(sample, 2) - .5f,
                                                   Halton(sample, 3) - .5f};
    active = true;
    return begin_result = Result::Ready;
}
bool VrTemporalScene::CaptureCamera(const CameraPair &data, float xs, float ys) {
    return CaptureCameraBytes(std::as_bytes(std::span(data[0])), std::as_bytes(std::span(data[1])),
                              xs, ys);
}
bool VrTemporalScene::CaptureCameraBytes(CameraBytes left, CameraBytes right, float xs, float ys) {
    if (!active || attempted)
        return false;
    const bool fast = FastRender::On(MotionFast);
    bool verify = false;
    if (fast) {
        ++g_motion_fast.camera_calls;
        if (camera_bytes_valid && xs == camera_x_sign && ys == camera_y_sign &&
            camera_inputs[0].Matches(left) && camera_inputs[1].Matches(right)) {
            ++g_motion_fast.camera_reused;
            if (!MotionVerifySample())
                return true;
            verify = true;
        }
    }
    const CameraInputs inputs{VrMotionCamera::Input(left), VrMotionCamera::Input(right)};
    if (!CaptureCameraFull(inputs, xs, ys)) {
        if (verify) {
            ++g_motion_fast.verify_mismatches;
            camera_bytes_valid = false;
            LOG_ERROR(Render_Vulkan, "FAST motion verify: reused scene camera refused: {}",
                      problem);
        }
        return false;
    }
    if (fast && !verify) {
        camera_inputs = inputs;
        camera_x_sign = xs;
        camera_y_sign = ys;
        camera_bytes_valid = true;
    }
    return true;
}
bool VrTemporalScene::CaptureCameraFull(const CameraInputs &data, float xs, float ys) {
    std::array<VrMotionCamera::Camera, 2> pair;
    for (uint32_t eye = 0; eye < 2; ++eye) {
        // Only the first pair is used for reprojection. Later pairs must match its
        // validated linear transform exactly, so they never need a second inverse.
        if (!VrMotionCamera::ReadViewProjection(data[eye], xs, ys, pair[eye]) ||
            (!have_camera && !VrMotionCamera::PrepareInverse(pair[eye]))) {
            problem = "invalid captured scene camera";
            valid_scene = false;
            return false;
        }
    }
    // Multiple scene cameras in one frame need separate histories. Refuse ambiguous
    // captures instead of silently pairing the last camera with earlier geometry/depth.
    if (have_camera) {
        for (uint32_t eye = 0; eye < 2; ++eye)
            if (pair[eye].view != current[eye].view ||
                pair[eye].projection != current[eye].projection ||
                pair[eye].offset != current[eye].offset) {
                // Always compare to the first capture, so rounding cannot accumulate.
                if (VrMotionCamera::IpdRoundingOnly(
                        current, pair, {plan.eyes[0].output_width, plan.eyes[1].output_width}))
                    return true;
#ifndef BBVR_NO_LOGS
                static const bool trace = [] {
                    const char* value = std::getenv("VR_TEMPORAL_TRACE");
                    return value && *value && *value != '0';
                }();
                if (trace && problem != "multiple different scene cameras in one frame") {
                    const auto delta = [](const auto& a, const auto& b) {
                        double largest = 0.0;
                        for (size_t i = 0; i < a.size(); ++i)
                            largest = std::max(largest, std::abs(double(a[i]) - double(b[i])));
                        return largest;
                    };
                    LOG_INFO(Render_Vulkan,
                             "VR temporal camera conflict: frame {} eye {} max absolute delta "
                             "view={:.9g} projection={:.9g} offset={:.9g}",
                             frame, eye, delta(pair[eye].view, current[eye].view),
                             delta(pair[eye].projection, current[eye].projection),
                             delta(pair[eye].offset, current[eye].offset));
                }
#endif
                problem = "multiple different scene cameras in one frame";
                valid_scene = false;
                return false;
            }
        return true;
    }
    current = pair;
    have_camera = true;
    return true;
}
VrTemporalScene::Result
VrTemporalScene::Resolve(const std::array<VrTemporalImages::Source, 2> &sources, float frame_ms,
                         unsigned render_drop, bool allow_dynamic_region,
                         VrDlssFocusPass::SceneTarget* scene) {
    if (scene)
        scene->written = false;
    if (!active || attempted)
        return Result::Pending;
    attempted = true;
    if (!have_camera || !valid_scene || !std::isfinite(frame_ms) || frame_ms <= 0) {
        if (problem.empty()) problem = !have_camera ? "scene camera not captured" :
            !valid_scene ? "invalid scene camera/depth" : "invalid frame interval";
        runtime.ResetHistory();
        have_previous = false;
        return Result::Invalid;
    }
    const auto &size = plan.eyes[0];
    auto object_views = objects.PrepareRead(size.input_width, size.input_height);
    // A static-only scene legitimately has no object attachment this frame.
    // PrepareRead never returns stale targets; use camera vectors for both eyes.
    const bool have_objects = object_views[0] && object_views[1];
    VrTemporalPair::Frame provider_frame;
    // The same near/far planes must describe both eyes; asymmetric projection changes XY only.
    for (uint32_t eye = 0; eye < 2; ++eye) {
        const auto &p = current[eye].projection;
        if (!(p[2] >= 1 && p[3] < 0) || p[2] != current[0].projection[2] ||
            p[3] != current[0].projection[3]) {
            problem = "unsupported or mismatched eye depth projection";
            runtime.ResetHistory();
            have_previous = false;
            return Result::Invalid;
        }
        provider_frame.vertical_fov[eye] = 2 * std::atan(1 / std::abs(p[1]));
    }
    provider_frame.near_plane = -current[0].projection[3] / current[0].projection[2];
    provider_frame.far_plane = current[0].projection[2] > 1
                                   ? -current[0].projection[3] / (current[0].projection[2] - 1)
                                   : std::numeric_limits<float>::max();
    // Bit 46: plain DLSS reads the scene's own layer views (vr_dlss_direct.h). The
    // FAST_DLSS_DIRECT_VERIFY twin's eye is still copied, for the twin.
    const bool dlss = accepted.upscaler == VR::Graphics::Upscaler::Dlss;
    const bool fsr = VR::Graphics::IsFsr(accepted.upscaler);
    const bool focus = runtime.FocusOn();
    const bool direct_bit = dlss && FastRender::On(DlssDirect); // read once for this frame
    const bool twin = dlss && (plan.provider_flags & VrTemporalPair::DlssVerifyTwin) != 0;
    const uint32_t twin_eye = VrTemporalPair::DlssTwinEye(plan.provider_flags);
    // Only the S1 crop consumes a reduced input. Captures and verification
    // can read full surfaces even when the displayed pair uses a smaller region.
    static const bool capture = std::getenv("VR_TEMPORAL_CAPTURE_DIR") != nullptr;
    constexpr auto verification = VrTemporalPair::DlssVerifyTwin | VrTemporalPair::Fsr4VerifyTwin |
                                  VrTemporalPair::Fsr4VerifyInterleave;
    const bool full_inputs = capture || (plan.provider_flags & verification);
    const unsigned prepare_drop = full_inputs ? 0 : render_drop;
    // Both S1 paths below must crop successfully before evaluating either eye.
    // Only our shaders read the scene layers. The provider still gets single-layer images.
    const bool crop = focus || render_drop;
    const bool crop_from_scene = crop && !full_inputs && TemporalOptimizations() &&
        (fsr || (direct_bit && !accepted.dlss5 && DlssDirectLayerCopy() == DlssDirectDepth));
    const auto prepared = images.Prepare(accepted, runtime.CanProduceMotion(), plan, sources,
                                         direct_bit && DlssDirectEligible(dlss, accepted.dlss5),
                                         twin ? 1u << twin_eye : 0u, prepare_drop, crop_from_scene);
    if (prepared != Result::Ready) {
        problem = prepared == Result::CopyPressure ? "out of memory for upscaler input copies"
                                                   : "canonical eye image preparation failed";
        runtime.ResetHistory();
        have_previous = false;
        return prepared;
    }
    provider_frame.eyes = images.Images();
    provider_frame.direct_inputs = images.Direct();
    // Empty unless FAST_UPSCALER_VERIFY (FSR) or FAST_DLSS_DIRECT_VERIFY (DLSS).
    provider_frame.verify_output = images.VerifyOutput();
    if (twin) {
        provider_frame.verify_inputs = images.TwinInputs(twin_eye);
        provider_frame.verify_eye = twin_eye;
    }
    provider_frame.fsr4_pair = FastRender::On(Fsr4Interleave);
    const bool verify_interleave = (plan.provider_flags & VrTemporalPair::Fsr4VerifyInterleave) != 0;

    S1Drs::SetRegion region = nullptr;
    dynamic_region_supported = false;
    // Eligibility governs the next pair. A queued pair still needs its actual
    // render region even if a setting or the projection has since changed.
    if (S1Drs::enabled && (allow_dynamic_region || render_drop)) {
        // (Foveated upscaling too, 2026-11-22: DLSS's features are then the rectangles', and the
        // cut-outs hold each rectangle's part of the narrower view in their corner,
        // vr_dlss_focus.h DrsSpan. The floor stays the whole eye's.)
        if (dlss && !VR::Graphics::Neural(accepted))
            region = S1Drs::dlss_region.load(std::memory_order_acquire);
        unsigned reported = region ? region(0) : 100;
        // FSR 3.1.5's context takes nothing larger than its first frame: a full-scale one first.
        if (fsr && plan.views == 2 && fsr_full_epoch == runtime.Epoch() &&
            runtime.FsrDynamicResolution())
            reported = std::max(S1Drs::FsrFloor(size.input_width, size.output_width),
                                S1Drs::FsrFloor(size.input_height, size.output_height));
        if (twin) // it has the whole eye's inputs only
            reported = 100;
        const unsigned short_side = std::min(size.input_width, size.input_height);
        if (short_side != quality_short_side) {
            quality_short_side = short_side;
            quality_floor = S1Drs::QualityFloor(short_side);
        }
        unsigned floor = S1Drs::UpscalerFloor(reported, quality_floor, focus);
        // Focus has its cut-outs from its first frame; the whole eyes' are made here, ahead of the
        // first step.
        if (floor < 100 && !focus &&
            !focus_pass.PrepareWhole(provider_frame.eyes, size.input_width, size.input_height,
                                     frame, fsr))
            floor = 100;
        dynamic_region_supported = allow_dynamic_region && floor < 100;
        S1Drs::floor_percent.store(allow_dynamic_region ? floor : 100u, std::memory_order_relaxed);
        if (render_drop > 100 - floor) {
            // The provider was reconfigured after this pair was queued. Both eyes
            // were drawn at the old scale; do not evaluate them at a different one.
            problem = "upscaler input region no longer supported for this pair";
            runtime.ResetHistory();
            have_previous = false;
            return Result::Invalid;
        }
    } else if (S1Drs::enabled) {
        S1Drs::floor_percent.store(100, std::memory_order_relaxed);
    }
    const bool rescaled = render_drop != last_render_drop;
    bool reset = (rescaled && !S1Drs::keep_history) || !have_previous || last_frame == UINT64_MAX ||
                 last_frame + 1 != frame;
    // Tonitrus' strike: a frame where its world flash jumps (the flicker's on, its dip, its second
    // flash) starts the history afresh, or the upscaler and the TAA would average the jump away;
    // through its smooth fade the history is kept (core/vr/tonitrus_charge.h FlashJumped). The
    // level is this frame's own (SetFlashLevel), not the clock's at this resolve.
    const bool flash_jump = VR::TonitrusCharge::FlashJumped(flash_level, flash_next);
    if (flash_jump)
        reset = true;
    flash_level = flash_next;
    // FAST_FSR4_INTERLEAVE_VERIFY_RESET (diagnostic): the eyes and the twin restart together
    // halfway between comparisons, so each comparison covers only frames since that reset.
    const bool verify_reset = verify_interleave && Fsr4InterleaveVerifyReset() &&
        frame % Fsr4InterleaveVerifyPeriod() == Fsr4InterleaveVerifyPeriod() / 2;
    if (verify_reset)
        reset = true;
    if (reset)
        runtime.ResetHistory();
    // FAST_UPSCALER_VERIFY_RESET (diagnostic): both eyes and the twin (which copies the left
    // eye's frame) restart together half a period before each comparison. FSR ignores its
    // history and recurrent state on a reset frame, so both start from the same state. Only
    // while the twin still runs: without comparisons the restarts would just cost history.
    const auto verify_period = UpscalerFastVerifyPeriod();
    const bool lockstep = provider_frame.verify_output.image && verify_period &&
                          UpscalerFastVerifyLockstep() && runtime.VerifyTwinValid() &&
                          frame % verify_period == verify_period / 2;
    // What the upscaler gets of each eye: its rectangle with focus, else the whole eye; of it, the
    // part this frame drew (DrsWindow).
    const DlssFocus::Rect whole_eye{0, 0, size.input_width, size.input_height,
                                    0, 0, size.output_width, size.output_height};
    const std::array<DlssFocus::Rect, 2> rects{focus ? plan.focus[0] : whole_eye,
                                               focus ? plan.focus[1] : whole_eye};
    const auto windows_at = [&](unsigned drop) {
        return std::array<DlssFocus::DrsWindow, 2>{
            DlssFocus::Window(size.input_width, size.input_height, rects[0], drop),
            DlssFocus::Window(size.input_width, size.input_height, rects[1], drop)};
    };
    const auto windows = windows_at(render_drop);
    // A step of dynamic resolution between the two frames: each eye's last camera brought to this
    // frame's scale, as the upscaler reads the two frames, and the objects' own vectors with it
    // (vr_temporal_motion.comp).
    std::array<VrMotionCamera::Step, 2> steps;
    const bool stepped = rescaled && !reset;
    if (stepped) {
        const auto last_windows = windows_at(last_render_drop);
        for (uint32_t eye = 0; eye < 2; ++eye) {
            const auto &then = last_windows[eye], &now = windows[eye];
            const auto x = DlssFocus::Between(then.x, now.x), y = DlssFocus::Between(then.y, now.y);
            steps[eye] = {{x.scale, y.scale}, {x.shift, y.shift}};
            previous[eye] = VrMotionCamera::Rescaled(previous[eye], steps[eye], size.input_width,
                                                     size.input_height);
        }
    }
    std::array<VrCameraMotion::Eye, 2> eyes;
    std::optional<VrCameraMotion::Eye> twin_motion;
    for (uint32_t eye = 0; eye < 2; ++eye) {
        auto &f = provider_frame.eyes[eye];
        f.jitter_x = jitter[0];
        f.jitter_y = jitter[1];
        f.frame_ms = frame_ms;
        f.reset = reset || lockstep;
        const auto constants = VrMotionCamera::Build(
            current[eye], reset ? current[eye] : previous[eye], size.input_width, size.input_height,
            jitter, reset ? jitter : previous_jitter, have_objects, stepped ? &steps[eye] : nullptr);
        eyes[eye] = {f.depth.view, object_views[eye], f.motion.view, f.motion.image, constants};
        // The twin's vectors come from the copied depth, as the old path's did.
        if (const auto &t = provider_frame.verify_inputs; twin && eye == twin_eye && t.motion.image)
            twin_motion = VrCameraMotion::Eye{t.depth.view, object_views[eye], t.motion.view,
                                              t.motion.image, constants};
    }
    // Focus still needs the full motion image for its peripheral TAA. Captures,
    // verification and non-layer inputs never qualify for CropInputs().
    const bool fuse_motion = render_drop && !focus && images.CropInputs() &&
        focus_pass.CanFuseMotion(windows, size.input_width, size.input_height);
    if (!camera_motion.Record(accepted, runtime.CanProduceMotion(), eyes,
                              twin_motion ? &*twin_motion : nullptr, 2, render_drop, fuse_motion)) {
        problem = "camera/object motion composition failed";
        runtime.ResetHistory();
        have_previous = false;
        return Result::Failed;
    }
    // DLSS focus: the pair made each eye's feature its rectangle's size, so DLSS gets the
    // rectangles cut out into images of their own (origin at the corner, as any whole eye: the
    // same for both eyes), and the whole eyes are composed after it. A failure skips this frame
    // and turns focus off from the next (whole-eye DLSS again). Dynamic resolution's smaller view
    // is cut out the same way, focus or not: the upscaler reads it from the corner (DrsSpan).
    const auto whole = provider_frame.eyes;
    if (crop) {
        if (!focus_pass.Crop(provider_frame.eyes, rects, windows, !focus, fsr,
                             fuse_motion ? &eyes : nullptr)) {
            if (focus)
                DlssFocus::Off("the rectangles could not be cut out");
            problem = focus ? "DLSS focus: the rectangles could not be cut out"
                            : "dynamic resolution: the view could not be cut out";
            runtime.ResetHistory();
            have_previous = false;
            return Result::Invalid;
        }
        provider_frame.direct_inputs = false; // the cut-outs are this frame's inputs
        for (uint32_t eye = 0; eye < 2; ++eye) {
            // FSR rebuilds view positions from the vertical field of view and the input's aspect:
            // the cut-out's own (its share of the eye's height), not the whole eye's.
            provider_frame.vertical_fov[eye] =
                2 * std::atan(std::tan(provider_frame.vertical_fov[eye] / 2) *
                              float(windows[eye].y.count) / float(size.input_height));
            if (fsr && render_drop)
                provider_frame.view[eye] = {windows[eye].x.count, windows[eye].y.count};
        }
    }
    // The bridge records both evaluations synchronously on this thread. Scope the
    // region to this pair so a menu or later provider call always starts full.
    if (region && render_drop) region(render_drop);
    const auto result = runtime.Resolve(frame, provider_frame);
    if (region && render_drop) region(0);
    // PrepareViews selects AMD or the fallback for the lifetime of the pair.
    // Only a failed dispatch can change that status in flight. Avoid the DLL's
    // status lock and string copies on ordinary frames, including scale changes.
    if (accepted.upscaler == VR::Graphics::Upscaler::Fsr41 &&
        ((result == Result::Ready && bridge_status_epoch != epoch) || result == Result::Failed)) {
        if (result == Result::Ready)
            bridge_status_epoch = epoch;
        if (auto status = runtime.FsrBridgeStatus(); !status.empty() && status != bridge_status) {
            bridge_status = std::move(status);
            LOG_INFO(Render_Vulkan, "FSR 4.1 bridge: {}", bridge_status);
            Common::RenderDiagnostic::Write("FSR 4.1 bridge: " + bridge_status);
        }
    }
    if (result == Result::Ready && focus) {
        std::array<VrDlssFocusPass::Eye, 2> composed{};
        for (uint32_t eye = 0; eye < 2; ++eye)
            composed[eye] = {sources[eye].color, vk::ImageView{whole[eye].motion.view},
                             provider_frame.eyes[eye].output, whole[eye].output, plan.focus[eye],
                             windows[eye]};
        std::array<BbDlssImage, 2> written{};
        if (!focus_pass.Compose(composed, size.input_width, size.input_height, jitter,
                                reset || lockstep, frame, written, render_drop,
                                full_inputs ? nullptr : scene)) {
            DlssFocus::Off("the eyes could not be composed");
            problem = "DLSS focus: the eyes could not be composed";
            runtime.ResetHistory();
            have_previous = false;
            return Result::Invalid;
        }
        for (uint32_t eye = 0; eye < 2; ++eye)
            provider_frame.eyes[eye].output = written[eye]; // published below
    }
    previous = current;
    previous_jitter = jitter;
    last_frame = frame;
    have_previous = result == Result::Ready;
    if (result == Result::Ready) {
        evaluation = runtime.Evaluation();
        evaluation.render_percent = static_cast<uint8_t>(100 - render_drop);
        if (evaluation.reset && evaluation.cause == VrResetCause::Other) {
            if (history_cut) evaluation.cause = VrResetCause::Cut;
            else if (rescaled && !S1Drs::keep_history) evaluation.cause = VrResetCause::Scale;
            else if (flash_jump || verify_reset || lockstep) evaluation.cause = VrResetCause::Effect;
        }
        last_render_drop = render_drop;
        if (fsr && !render_drop)
            fsr_full_epoch = runtime.Epoch();
        for (uint32_t eye = 0; eye < 2; ++eye)
            output[eye] = provider_frame.eyes[eye].output;
        published = true;
        if (dlss && !focus && !render_drop) { // cut-outs: neither count applies
            // Bit 46 counters: an input read in place did not move its bytes (colour 16, depth 8
            // per input pixel and eye).
            const uint64_t pixels = uint64_t(size.input_width) * size.input_height;
            if (provider_frame.direct_inputs) {
                DlssDirectNote(g_dlss_direct.direct);
                DlssDirectNote(g_dlss_direct.saved_bytes, pixels * images.UncopiedBytesPerPixel());
            } else {
                DlssDirectNote(g_dlss_direct.copied);
                if (direct_bit) // DLSS 5, a capture directory or an unexpected source format
                    DlssDirectNote(g_dlss_direct.fallback);
            }
        }
        if (provider_frame.verify_output.image) {
            if (twin)
                images.Verify(frame, DlssDirectVerifyPeriod(), runtime.DlssTwinCurrent(),
                              VrTemporalImages::VerifyKind::DlssDirect, twin_eye);
            else
                images.Verify(frame,
                              verify_interleave ? Fsr4InterleaveVerifyPeriod()
                                                : UpscalerFastVerifyPeriod(),
                              runtime.VerifyTwinValid(), VrTemporalImages::VerifyKind::Fsr4Post,
                              0, runtime.FsrPairInterleaved());
        }
        if (capture) {
            nlohmann::json meta{{"frame",frame},{"reset",reset},{"jitter",jitter},
                {"recovery_probe",recovery_probe},
                {"input",{size.input_width,size.input_height}},
                {"output",{size.output_width,size.output_height}},
                {"provider",int(accepted.upscaler)},{"dlss5",accepted.dlss5}};
            for (unsigned eye=0;eye<2;++eye)
                meta["cameras"].push_back({{"view",current[eye].view},
                    {"projection",current[eye].projection},{"offset",current[eye].offset}});
            images.DebugCapture(frame,meta.dump(2));
        }
    }
    return result;
}
std::optional<std::array<BbDlssImage, 2>> VrTemporalScene::Output() const {
    if (!published)
        return {};
    return output;
}
} // namespace Vulkan
