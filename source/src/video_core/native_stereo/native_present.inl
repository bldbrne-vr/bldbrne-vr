// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
// Scratchpad native stereo: crop/format-copy the two rendered layers; no DIBR reconstruction.
bool Presenter::RecordNativeStereo(vk::CommandBuffer cmd, Frame& frame, VideoCore::Image& source,
                                   vk::Extent2D size, vk::Format guest_view_format, bool mirror_eye) {
    if (!openxr_presenter || !frame.vr_tag.immersive || !source.native_stereo) return false;
    const auto format=openxr_presenter->EyeSwapchainFormat();
    if (format==vk::Format::eUndefined) {
        RENDER_DIAGNOSTIC_ONCE("native eye format unavailable (may be session startup)");
        return false;
    }
    // The guest flip's view describes the stored colour bytes, not the backing image's
    // typeless allocation. A typed blit from that allocation swaps R/B a second time.
    const bool convert_format = format != guest_view_format;
    static vk::Format logged_guest_format = vk::Format::eUndefined;
    static vk::Format logged_xr_format = vk::Format::eUndefined;
    if (guest_view_format != logged_guest_format || format != logged_xr_format) {
        LOG_INFO(Render_Vulkan, "VR native stereo formats: guest {}, XR {}, {}",
                 vk::to_string(guest_view_format), vk::to_string(format),
                 convert_format ? "typed colour conversion" : "direct copy eligible");
        logged_guest_format = guest_view_format;
        logged_xr_format = format;
    }
    // The pre-UI capture contains the two world views already rendered by the game. With S1
    // (FAST bit 51) it is the reconstruction at the output size, larger than the guest frame;
    // a frame without it shows the guest frame at its own (input) size.
    const auto scene = vr_ui_layer->Scene();
    const auto whole = VR::Graphics::S1Output();
    const bool ui_free = frame.vr_ui.valid && scene.image && scene.layers == 2 &&
                         (scene.extent == size ||
                          (whole.width && scene.extent == vk::Extent2D{whole.width, whole.height}));
    const vk::Extent2D world_size = ui_free ? scene.extent : size;
    // This frame's raw guest layers can have a widened projection and unshaded margins.
    // Refuse that source before allocating eye images or recording a swapchain copy.
    if (S1Drs::enabled && rasterizer->DrsFrame().ShouldHold(ui_free)) return false;
    if (ui_free) {
        RENDER_DIAGNOSTIC_ONCE("native scene source={}x{} layers={} guest_format={} eye_format={} upscale={}x{}",
            world_size.width, world_size.height, scene.layers, static_cast<int>(guest_view_format),
            static_cast<int>(format), whole.width, whole.height);
    } else if (!whole.width && !frame.vr_tag.hold) {
        RENDER_DIAGNOSTIC_ONCE("native guest fallback={}x{} ui_valid={} scene_present={} scene_layers={} scene={}x{}",
            size.width, size.height, frame.vr_ui.valid, bool(scene.image), scene.layers,
            scene.extent.width, scene.extent.height);
    }
    // A successful resolve can still be discarded when UI extraction is incomplete.
    // Log source changes so diagnostics distinguish that from a DLSS input failure.
    if (whole.width) {
        static const bool trace = std::getenv("VR_TEMPORAL_TRACE") != nullptr;
        static int previous_source = -1;
        const bool reconstructed = ui_free && scene.extent == vk::Extent2D{whole.width, whole.height};
        const int selected = reconstructed ? 2 : ui_free ? 1 : 0;
        // Both publication paths reject held frames; the headset keeps its previous
        // stereo pair. Do not report their unused candidate as a displayed fallback,
        // or let it replace the last source that was eligible for publication.
        if (trace && frame.vr_tag.hold) {
            LOG_INFO(Render_Vulkan,
                     "VR temporal held frame: keeping previous stereo pair; candidate={} "
                     "size={}x{} ui_valid={} class={}",
                     selected, world_size.width, world_size.height, frame.vr_ui.valid,
                     frame.vr_tag.ui_class);
        } else if (trace && selected != previous_source) {
            previous_source = selected;
            const auto& ui = rasterizer->VrUiFrame();
            const auto status = VR::Graphics::UnpackStatus(
                VR::Graphics::run_status.load(std::memory_order_relaxed));
            LOG_WARNING(Render_Vulkan,
                "VR temporal presented source: selected={} size={}x{} status={} ui_valid={} "
                "class={} marker={} armed={} incomplete={} refusal={} scene={}x{} layers={}",
                selected, world_size.width, world_size.height, static_cast<u32>(status.state),
                frame.vr_ui.valid, frame.vr_tag.ui_class, ui.marker, ui.armed, ui.incomplete,
                ui.refused ? ui.refused : "none", scene.extent.width, scene.extent.height, scene.layers);
        }
    }

    const auto& record = frame.vr_tag.record;
    std::array<OpenXRPresenter::EyeCrop, 2> crops;
    // DrawProjection returns positive scales for both eyes together. Even a narrow fixed
    // guest camera renders full eye textures once remapped. Submit the headset FOV for each
    // entire texture (also when the in-game Monocular magnifies the contents of one eye).
    if (record.driven && NativeStereo::AsymmetricProjection() && NativeStereo::Ipd(record) != 0.f &&
        NativeStereo::DrawProjection(record)[0][0] > 0.f) {
        for (u32 eye = 0; eye < 2; ++eye)
            crops[eye] = {record.eye_fov[eye], {{0, 0}, world_size}};
    } else {
        crops = openxr_presenter->EyeCropsFor(record, world_size);
    }
    // The most one eye image may be for this runtime ({} while not ready). Eyes larger than that
    // went MONO here until 2026-11 (the centre image to both eyes: one camera for both, strong
    // double vision; an RTX 5060 report). The boot resolution patch keeps them inside it when the
    // limit is known then (OutputResolution); any that are not are scaled down to fit before they
    // go to the headset (the fit after the eye loop). Unsupported blit formats retain
    // the existing mono fallback.
    const vk::Extent2D eye_limit = openxr_presenter->NativeEyeLimit();
    if (eye_limit.width < 2 || eye_limit.height < 2 || !crops[0].rect.extent.width ||
        !crops[0].rect.extent.height || !crops[1].rect.extent.width ||
        !crops[1].rect.extent.height) {
        RENDER_DIAGNOSTIC_ONCE("native eyes not sent: L={}x{} R={}x{}, eye limit {}x{} (headset "
                               "not ready, or an empty eye)",
            crops[0].rect.extent.width, crops[0].rect.extent.height,
            crops[1].rect.extent.width, crops[1].rect.extent.height, eye_limit.width,
            eye_limit.height);
        return false;
    }
    // The old feedback path runs in DIBR late warp. Native eyes need their own
    // optional pass; take one game-state sample and apply identical strengths to both eyes.
    const auto& settings = VR::GetSettings();
    const auto color = VR::Color::Get();
    VR::VitalColor::Output feedback{};
    if (settings.health_color || settings.stamina_color || native_feedback_ns != 0) {
        const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        VR::Vitals::Status status{};
        VR::Vitals::LatestStatus(status);
        const bool gameplay = frame.vr_tag.record.driven && !frame.vr_tag.record.menu &&
                              frame.vr_tag.ui_class == static_cast<u8>(VR::UiClass::None) &&
                              !VR::IsGameMenuOpen() && !VR::MenuPanelActive() &&
                              !VR::CinematicActive() && !VR::Page::Runtime::Get().IsOpen();
        feedback = native_feedback_state.Update(status,
            {settings.health_color, settings.stamina_color,
             settings.health_color_strength, settings.stamina_color_strength},
            gameplay, now, native_feedback_ns ? float(now - native_feedback_ns) * 1e-9f : 0.0f);
        native_feedback_ns = (settings.health_color || settings.stamina_color) ? now : 0;
    }
    // vr.ini riposte_style (core/vr/riposte_style.h): a visceral's burst, both eyes alike. The pass
    // and its brightness meter are made with the first eyes while the style is on, so the first
    // burst never waits for them.
    const auto burst_now = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const float visceral = settings.riposte_style ? VR::Riposte::Strength(burst_now) : 0.0f;
    // (The Rifle Spear's impale: the roar's red, smaller; core/vr/rifle_spear.h ImpaleFlash.)
    const float roar = settings.riposte_style && !frame.vr_tag.record.menu
                           ? std::max(VR::Bloodborne::BeastRoarScreenStrength(burst_now),
                                      VR::RifleSpear::ImpaleFlashNow(burst_now))
                           : 0.0f;
    const float riposte = std::max(visceral, roar);
    static bool riposte_shown = false;
    if ((riposte > .0001f) != riposte_shown) {
        riposte_shown = !riposte_shown;
        LOG_INFO(Render_Vulkan, "VR riposte: the look {} (native eyes)",
                 riposte_shown ? "shows" : "is gone");
    }
    // The Kos ritual's vision (kos_visions; core/vr/trick_weapons.h), both eyes alike.
    const auto ritual = VR::IsImmersive() && !VR::IsGameMenuOpen() &&
                            !VR::MenuPanelActive() && !VR::Page::Runtime::Get().IsOpen() &&
                            VR::Tricks::GetTrickSettings().kos_visions
                            ? VR::Tricks::KosRitualVisionAt(burst_now, VR::Body::LatestKosRitualStart(burst_now))
                            : std::array<float, 4>{};
    const bool ritual_on = ritual[0] > .0001f || ritual[1] > .0001f;
    static bool ritual_shown = false;
    if (ritual_on != ritual_shown) {
        ritual_shown = ritual_on;
        LOG_INFO(Render_Vulkan, "VR Kos: the ritual's vision {} (native eyes)",
                 ritual_on ? "shows" : "is gone");
    }
    // The low-HP edges (core/vr/vitals.h EdgeDraw): the frame thread works them out, this pass
    // draws them into the eyes (so the desktop window shows them), and the pair says so
    // (StereoEyes::edges_baked), so the frame thread draws none over it.
    // (TEST, VR_EDGE_OVERLAY_TEST=1: left to the frame thread's overlay as before, for old
    // against new pictures.)
    static const bool edge_here = std::getenv("VR_EDGE_OVERLAY_TEST") == nullptr;
    const VR::Vitals::EdgeDraw edge = edge_here && !frame.vr_tag.record.menu
                                          ? VR::Vitals::EdgeDrawNow(burst_now)
                                          : VR::Vitals::EdgeDraw{};
    const bool edge_on = edge.alpha > .0005f || edge.rim > .0005f;
    std::array<float, 4> edge_field{};
    if (edge_on) {
        constexpr float Deg = 57.2957795f;
        const auto& lf = frame.vr_tag.record.eye_located_fov;
        edge_field = {std::max(-lf[0].angle_left, -lf[1].angle_left) * Deg,
                      std::max(lf[0].angle_right, lf[1].angle_right) * Deg,
                      std::max(lf[0].angle_up, lf[1].angle_up) * Deg,
                      std::max(-lf[0].angle_down, -lf[1].angle_down) * Deg};
    }
    const float edge_shift = edge_on ? .5f * NativeStereo::Ipd(frame.vr_tag.record) / edge.depth_m
                                     : 0.0f;
    const bool process = convert_format || feedback.health > .0001f ||
                         feedback.desaturation > .0001f || color.Active() || riposte > .0001f ||
                         ritual_on || edge_on;
    // (The pass is made with the first eyes too while the edges can come: never at the blow that
    // first takes HP below 60%.)
    const bool riposte_unmade =
        (settings.riposte_style &&
         (!native_feedback_pass || (!native_riposte_meter.Ready() && !native_riposte_meter_failed))) ||
        (settings.vitals_edge && !native_feedback_pass);
    if (process || riposte_unmade) {
        if (!native_feedback_pass) {
            native_feedback_pass = std::make_unique<HostPasses::PostProcessingPass>();
            native_feedback_pass->Create(instance.GetDevice(), format, true, instance.GetAllocator());
            native_feedback_format = format;
        }
        if (settings.riposte_style && !native_riposte_meter.Ready() &&
            !native_riposte_meter_failed) {
            native_riposte_meter_failed =
                !native_riposte_meter.Init(instance.GetDevice(), instance.GetAllocator());
        }
        ASSERT(format == native_feedback_format);
    }
    static const bool fsr1_probe = std::getenv("VR_NATIVE_FSR1_PROBE") != nullptr;
    const bool turn_views = !fsr1_probe && VrNativeTurn::Ready() &&
                            (format == vk::Format::eR8G8B8A8Srgb || format == vk::Format::eB8G8R8A8Srgb);
    // A queued or held pair can outlive present_done. Rotate only on a collision.
    // An expired lease means all XR reads have been submitted to our graphics
    // queue. The overwrite barrier below orders reuse against those reads.
    if (!frame.native_turn_lease.expired()) {
        const auto it = std::find_if(turn_spares.begin(), turn_spares.end(),
                                     [](const TurnSpare& s) { return s.lease.expired(); });
        auto& spare = it == turn_spares.end() ? turn_spares.emplace_back() : *it;
        for (auto& view : frame.native_eye_views)
            view.reset();
        frame.native_eyes.swap(spare.images);
        frame.native_turn_views.swap(spare.views);
        spare.lease = std::move(frame.native_turn_lease);
        u64 bytes = 0;
        for (const auto& pair : turn_spares)
            for (const auto& image : pair.images)
                bytes += image->SizeBytes();
        VrNativeTurn::SetSpareBytes(bytes);
    }
    // Share the cooldown across frame slots. A refused upgrade can use the
    // copy path, while a missing or resized eye always gets storage immediately.
    if (turn_upgrade_cooldown)
        --turn_upgrade_cooldown;
    // Prepare both output targets before changing the source layout or recording
    // draws. The XR reader still owns any live pair parked in turn_spares.
    for (u32 eye = 0; eye < 2; ++eye) {
        const auto crop = crops[eye].rect;
        auto& target = frame.native_eyes[eye];
        const bool fits = target && target->image_ci.extent.width == crop.extent.width &&
                          target->image_ci.extent.height == crop.extent.height &&
                          target->image_ci.format == format;
        if (!fits || (turn_views && !turn_upgrade_cooldown &&
                      !(target->image_ci.flags & vk::ImageCreateFlagBits::eMutableFormat))) {
            // Limit mutable views to the actual formats so the driver can keep
            // compatible compression. UniqueImage retains the create info.
            static constexpr std::array rgba{vk::Format::eR8G8B8A8Srgb, vk::Format::eR8G8B8A8Unorm};
            static constexpr std::array bgra{vk::Format::eB8G8R8A8Srgb, vk::Format::eR8G8B8A8Unorm};
            static const vk::ImageFormatListCreateInfo rgba_list{
                .viewFormatCount = 2, .pViewFormats = rgba.data()};
            static const vk::ImageFormatListCreateInfo bgra_list{
                .viewFormatCount = 2, .pViewFormats = bgra.data()};
            const auto* formats = format == vk::Format::eB8G8R8A8Srgb ? &bgra_list : &rgba_list;
            auto ci = vk::ImageCreateInfo{
                .pNext = turn_views ? formats : nullptr,
                .flags = (fsr1_probe || turn_views) ? vk::ImageCreateFlagBits::eMutableFormat
                                                    : vk::ImageCreateFlags{},
                .imageType = vk::ImageType::e2D,
                .format = format,
                .extent = {crop.extent.width, crop.extent.height, 1},
                .mipLevels = 1,
                .arrayLayers = 1,
                .samples = vk::SampleCountFlagBits::e1,
                .tiling = vk::ImageTiling::eOptimal,
                .usage = vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst |
                         vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eColorAttachment,
                .initialLayout = vk::ImageLayout::eUndefined,
            };
            const auto retire = [&] {
                // A Frame is only reused once its presentation work is complete.
                if (native_fsr1_probe) native_fsr1_probe->ReleaseInput(frame.id, eye);
                frame.native_eye_views[eye].reset();
                if (frame.native_turn_views[eye]) {
                    // A previous warp may still be executing. Retire after this draw tick.
                    draw_scheduler.DeferOperation(
                        [old = std::move(target),
                         view = std::move(frame.native_turn_views[eye])]() mutable {
                            view.reset();
                            old.reset();
                        });
                }
                target.reset();
            };
            // Free obsolete storage first. Retain a usable immutable eye until the
            // optional mutable upgrade succeeds. It can still use the copy path.
            if (!fits)
                retire();
            auto next = std::make_unique<VideoCore::UniqueImage>(instance.GetDevice(),
                                                                  instance.GetAllocator());
            bool created = next->TryCreate(ci);
            if (!created && turn_views)
                turn_upgrade_cooldown = 120;
            if (!created && !fits && turn_views) {
                ci.pNext = nullptr;
                ci.flags = vk::ImageCreateFlags{};
                created = next->TryCreate(ci);
            }
            if (created) {
                if (fits)
                    retire();
                target = std::move(next);
            } else if (!fits) {
                RENDER_DIAGNOSTIC_ONCE("native stereo: no output memory, holding the last pair");
                frame.vr_tag.hold = true;
                return false;
            }
        }
        if (process && !frame.native_eye_views[eye]) {
            auto made = instance.GetDevice().createImageViewUnique({
                .image = target->image,
                .viewType = vk::ImageViewType::e2D,
                .format = format,
                .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
            });
            if (made.result != vk::Result::eSuccess) {
                RENDER_DIAGNOSTIC_ONCE("native stereo: no output view, holding the last pair");
                frame.vr_tag.hold = true;
                return false;
            }
            frame.native_eye_views[eye] = std::move(made.value);
        }
    }
    using S = vk::PipelineStageFlagBits2;
    using A = vk::AccessFlagBits2;
    using L = vk::ImageLayout;
    vk::PipelineStageFlags2 read_stage = process ? S::eFragmentShader : S::eTransfer;
    if (process && riposte > .0001f) {
        read_stage |= S::eComputeShader; // the burst's meter reads the eyes too
    }
    const auto read_access = process ? A::eShaderSampledRead : A::eTransferRead;
    const auto read_layout = process ? L::eShaderReadOnlyOptimal : L::eTransferSrcOptimal;
    // Only the UI draws were replayed into K/W; never put a copy of the world on the menu.
    GpuPassProfiler::MarkAt(draw_scheduler, 0xF11F'0000'0010ull,
                            GpuPassProfiler::Group::NativeStereo,
                            "VR native stereo: eye crop copies from the layered frame");
    vk::Image world = source.GetImage();
    if (ui_free) {
        world = scene.image;
        const vk::ImageMemoryBarrier2 barrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
            .dstStageMask = read_stage,
            .dstAccessMask = read_access,
            .oldLayout = scene.layout, .newLayout = read_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = world, .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 2}};
        cmd.pipelineBarrier2(vk::DependencyInfo{.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
    } else {
        frame.vr_ui = {}; // the fallback eyes already contain the game's UI
        source.Transit(read_layout, read_access, {}, cmd);
    }
    std::array<vk::ImageView, 2> input_views{};
    if (process) {
        if (ui_free) {
            input_views = vr_ui_layer->NativeSceneViews(guest_view_format);
        } else {
            VideoCore::ImageViewInfo view_info{};
            view_info.format = guest_view_format;
            const auto& view = source.FindView(view_info);
            input_views = {*view.image_view, *view.native_right};
        }
    }
    if (process && (!input_views[0] || !input_views[1])) {
        RENDER_DIAGNOSTIC_ONCE("native processing input missing: left={} right={} ui_free={}",
            bool(input_views[0]), bool(input_views[1]), ui_free);
    }
    // The burst's brightness, one value for both eyes (VrRiposteMeter), before either eye's pass.
    vk::Buffer riposte_meter{};
    if (process && riposte > .0001f && native_riposte_meter.Ready() && input_views[0] &&
        input_views[1]) {
        native_riposte_meter.Record(cmd,
                                    {{{input_views[0], read_layout, crops[0].rect},
                                      {input_views[1], read_layout, crops[1].rect}}},
                                    false, false, S::eFragmentShader);
        riposte_meter = native_riposte_meter.Buffer();
    }
    OpenXRPresenter::StereoEyes stereo{};
    stereo.image_format = format;
    stereo.edges_baked = edge_on; // (edge_on makes `process`: the pass below draws them)
    const u64 capture = rasterizer->NativeTurnCapture();
    const auto& cant = record.eye_cant;
    // Keep the normal targets warm. A refused XR pair must be presentable in
    // this same frame without a second acquire or a mid-frame allocation.
    if (settings.desktop_mirror == 0 && mirror_eye && frame.vr_tag.valid && record.driven &&
        !record.menu && frame.vr_tag.ui_class == 0 && !VR::Tune::Active()) {
        const NativeEyeHandoff handoff{
            .ui_free = ui_free,
            .process = process,
            .hold = frame.vr_tag.hold,
            .spatial_probe = fsr1_probe,
            .turn_capture = capture != 0,
            .canted = VR::Cant::Canted(cant[0]) || VR::Cant::Canted(cant[1]),
            .flipped = VR::MirrorWorld(),
            .screenshot = VideoCore::PeekWithOverlaysScreenshotRequests() != 0,
        };
        stereo.native_layers = handoff.CanUseScene(world_size, eye_limit, crops);
    }
    const auto stage_eye = [&](u32 eye) {
        const auto crop=crops[eye].rect;
        ASSERT(crop.offset.x>=0 && crop.offset.y>=0 && u32(crop.offset.x)+crop.extent.width<=world_size.width && u32(crop.offset.y)+crop.extent.height<=world_size.height);
        auto& target=frame.native_eyes[eye];
        vk::ImageMemoryBarrier2 barrier{
            .srcStageMask=vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask=vk::AccessFlagBits2::eMemoryRead,
            .dstStageMask=process ? S::eColorAttachmentOutput : S::eTransfer,
            .dstAccessMask=process ? A::eColorAttachmentWrite : A::eTransferWrite,
            .oldLayout=L::eUndefined,
            .newLayout=process ? L::eColorAttachmentOptimal : L::eTransferDstOptimal,
            .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
            .image=target->image,.subresourceRange={vk::ImageAspectFlagBits::eColor,0,1,0,1}};
        cmd.pipelineBarrier2(vk::DependencyInfo{.imageMemoryBarrierCount=1,.pImageMemoryBarriers=&barrier});
        if (process) {
            auto& view = frame.native_eye_views[eye];
            Frame output{};
            output.width = crop.extent.width;
            output.height = crop.extent.height;
            output.image = target->image;
            output.image_view = *view;
            native_feedback_pass->Render(cmd, input_views[eye], world_size, output,
                {.gamma = 1.0f, .hdr = 1,
                 .health = feedback.health, .desaturation = feedback.desaturation,
                 .color_adjust = color.Push(),
                 .source_offset = {crop.offset.x, crop.offset.y},
                 .riposte = riposte, .roar_palette = roar > visceral ? 1u : 0u,
                 .ritual = ritual,
                 .ritual_view = {float(crop.extent.width), float(crop.extent.height),
                                 eye == 0 ? -edge_shift : edge_shift, 0},
                 .ritual_fov = {std::tan(crops[eye].fov.angle_left), std::tan(crops[eye].fov.angle_right),
                                std::tan(crops[eye].fov.angle_up), std::tan(crops[eye].fov.angle_down)},
                 .edge = {edge.alpha, edge.fit_inner, edge.fit_full, edge.rim},
                 .edge_field = edge_field},
                riposte_meter);
        } else {
            const vk::ImageCopy region{
                .srcSubresource={vk::ImageAspectFlagBits::eColor,0,eye,1},
                .srcOffset={crop.offset.x,crop.offset.y,0},
                .dstSubresource={vk::ImageAspectFlagBits::eColor,0,0,1},
                .dstOffset={0,0,0},.extent={crop.extent.width,crop.extent.height,1}};
            cmd.copyImage(world,vk::ImageLayout::eTransferSrcOptimal,target->image,
                          vk::ImageLayout::eTransferDstOptimal,region);
        }
        barrier.srcStageMask=process ? S::eColorAttachmentOutput : S::eTransfer;
        barrier.srcAccessMask=process ? A::eColorAttachmentWrite : A::eTransferWrite;
        barrier.dstStageMask=S::eTransfer;
        barrier.dstAccessMask=vk::AccessFlagBits2::eTransferRead;
        barrier.oldLayout=process ? L::eGeneral : L::eTransferDstOptimal;
        barrier.newLayout=vk::ImageLayout::eTransferSrcOptimal;
        cmd.pipelineBarrier2(vk::DependencyInfo{.imageMemoryBarrierCount=1,.pImageMemoryBarriers=&barrier});
        frame.vr_eye_image[eye] = target->image;
    };
    for (u32 eye = 0; eye < 2; ++eye) {
        if (stereo.native_layers) {
            frame.vr_eye_image[eye] = nullptr; // never retain the transient scene on Frame
            stereo.image[eye] = world;
        } else {
            stage_eye(eye);
            stereo.image[eye] = frame.vr_eye_image[eye];
        }
        frame.vr_eye_extent[eye] = stereo.extent[eye] = crops[eye].rect.extent;
        frame.vr_eye_rect[eye] = crops[eye].rect;
        frame.vr_eye_fov[eye] = crops[eye].fov;
        stereo.crop[eye] = crops[eye];
    }
    if (fsr1_probe && !frame.vr_tag.hold) {
        const std::array<vk::Extent2D,2> in{stereo.extent[0],stereo.extent[1]};
        // Fit the requested target before allocation/dispatch: the probe writes raw UNORM
        // bytes, so it must not enter the typed sRGB fitting blit below.
        const auto l=VR::Graphics::Headset(0), r=VR::Graphics::Headset(1);
        const auto left = VrXrSize::FitEye({l.width,l.height}, {eye_limit.width,eye_limit.height});
        const auto right = VrXrSize::FitEye({r.width,r.height}, {eye_limit.width,eye_limit.height});
        const std::array<vk::Extent2D,2> out{{{left.width,left.height},{right.width,right.height}}};
        if (!native_fsr1_probe) native_fsr1_probe=std::make_unique<VrNativeFsr1Probe>(instance.GetDevice(),instance.GetAllocator());
        std::array<vk::Image,2> images{};
        GpuPassProfiler::MarkAt(draw_scheduler,0xF11F'0000'0030ull,GpuPassProfiler::Group::VrHost,"Native FSR1 EASU/RCAS probe");
        if (native_fsr1_probe->Record(cmd,frame.id,stereo.image,in,out,VR::GetSettings().eye_sharpen,
                                     format==vk::Format::eB8G8R8A8Srgb,images)) {
            for (u32 e=0;e<2;++e) {
                stereo.image[e]=images[e];stereo.extent[e]=out[e];stereo.crop[e].rect={{0,0},out[e]};
                frame.vr_eye_image[e]=images[e];frame.vr_eye_extent[e]=out[e];
                frame.vr_eye_rect[e]={{0,0},out[e]};
            }
            static u64 spatial_frames=0;
            if (++spatial_frames%300==0) LOG_INFO(Render_Vulkan,"Native FSR1 probe: {}x{} -> {}x{} per eye",in[0].width,in[0].height,out[0].width,out[0].height);
        }
    }
    // The fit: an eye larger than the runtime takes (eye_limit) goes into an image of the largest
    // size of its own aspect inside it (VrXrSize::FitEye), one linear blit in the eye's own format
    // (no channel order or sRGB change), its FOV unchanged. Only such frames pay for it (one blit
    // per eye; they went mono before); eyes that fit run as before and keep no extra image.
    static vk::Format fit_format_checked = vk::Format::eUndefined;
    static bool fit_format_scales = false;
    bool eyes_ok = true; // false: an eye too large that cannot be scaled; nothing is sent (mono)
    for (u32 eye=0;eye<2;++eye) {
        auto& fitted=frame.native_fit_eyes[eye];
        const vk::Extent2D have=stereo.extent[eye];
        const auto fit=VrXrSize::FitEye({have.width,have.height},{eye_limit.width,eye_limit.height});
        const bool own_image=frame.native_eyes[eye] && stereo.image[eye]==frame.native_eyes[eye]->image;
        if (fit.width==have.width && fit.height==have.height) {
            fitted.reset(); // nothing to fit: this frame's earlier work has completed (it is reused)
            continue;
        }
        if (!own_image) {
            // Probe targets are capped before dispatch. Fail closed if another producer ever
            // violates that contract; its raw byte format cannot use this typed sRGB blit.
            RENDER_DIAGNOSTIC_ONCE("native external eye exceeds limit: {}x{}, limit {}x{}",
                                   have.width, have.height, eye_limit.width, eye_limit.height);
            eyes_ok = false;
            break;
        }
        if (format!=fit_format_checked) {
            using F=vk::FormatFeatureFlagBits;
            const vk::FormatFeatureFlags need=F::eBlitSrc|F::eBlitDst|F::eSampledImageFilterLinear;
            fit_format_scales=(instance.GetPhysicalDevice().getFormatProperties(format).optimalTilingFeatures&need)==need;
            fit_format_checked=format;
        }
        if (!fit_format_scales) {
            RENDER_DIAGNOSTIC_ONCE("native eyes too large and format {} cannot be scaled: {}x{}, "
                                   "eye limit {}x{}", static_cast<int>(format), have.width,
                                   have.height, eye_limit.width, eye_limit.height);
            eyes_ok = false; // as before the fit: these frames go mono (the layouts below still
            break;           // go back, so nothing after this frame sees a changed image)
        }
        const vk::Extent2D size{fit.width,fit.height};
        if (!fitted || fitted->image_ci.extent.width!=size.width ||
            fitted->image_ci.extent.height!=size.height || fitted->image_ci.format!=format) {
            fitted=std::make_unique<VideoCore::UniqueImage>(instance.GetDevice(),instance.GetAllocator());
            if (!fitted->TryCreate(vk::ImageCreateInfo{
                .imageType=vk::ImageType::e2D,.format=format,.extent={size.width,size.height,1},
                .mipLevels=1,.arrayLayers=1,.samples=vk::SampleCountFlagBits::e1,
                .tiling=vk::ImageTiling::eOptimal,
                .usage=vk::ImageUsageFlagBits::eTransferSrc|vk::ImageUsageFlagBits::eTransferDst|
                       vk::ImageUsageFlagBits::eSampled,
                .initialLayout=vk::ImageLayout::eUndefined})) {
                fitted.reset();
                eyes_ok = false;
                frame.vr_tag.hold = true;
                break; // restore the input layout below, without publishing either eye
            }
        }
        vk::ImageMemoryBarrier2 fit_barrier{
            .srcStageMask=vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask=vk::AccessFlagBits2::eMemoryRead,
            .dstStageMask=vk::PipelineStageFlagBits2::eTransfer,
            .dstAccessMask=vk::AccessFlagBits2::eTransferWrite,
            .oldLayout=vk::ImageLayout::eUndefined,.newLayout=vk::ImageLayout::eTransferDstOptimal,
            .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
            .image=fitted->image,.subresourceRange={vk::ImageAspectFlagBits::eColor,0,1,0,1}};
        cmd.pipelineBarrier2(vk::DependencyInfo{.imageMemoryBarrierCount=1,.pImageMemoryBarriers=&fit_barrier});
        const vk::ImageBlit region{
            .srcSubresource={vk::ImageAspectFlagBits::eColor,0,0,1},
            .srcOffsets=std::array{vk::Offset3D{0,0,0},vk::Offset3D{s32(have.width),s32(have.height),1}},
            .dstSubresource={vk::ImageAspectFlagBits::eColor,0,0,1},
            .dstOffsets=std::array{vk::Offset3D{0,0,0},vk::Offset3D{s32(size.width),s32(size.height),1}}};
        // The eye image is in eTransferSrcOptimal (its barrier at the end of the eye loop).
        cmd.blitImage(stereo.image[eye],vk::ImageLayout::eTransferSrcOptimal,fitted->image,
                      vk::ImageLayout::eTransferDstOptimal,region,vk::Filter::eLinear);
        fit_barrier.srcStageMask=vk::PipelineStageFlagBits2::eTransfer;
        fit_barrier.srcAccessMask=vk::AccessFlagBits2::eTransferWrite;
        fit_barrier.dstStageMask=vk::PipelineStageFlagBits2::eTransfer;
        fit_barrier.dstAccessMask=vk::AccessFlagBits2::eTransferRead;
        fit_barrier.oldLayout=vk::ImageLayout::eTransferDstOptimal;
        fit_barrier.newLayout=vk::ImageLayout::eTransferSrcOptimal;
        cmd.pipelineBarrier2(vk::DependencyInfo{.imageMemoryBarrierCount=1,.pImageMemoryBarriers=&fit_barrier});
        RENDER_DIAGNOSTIC_ONCE("native eyes scaled to fit the headset: {}x{} -> {}x{} (eye limit "
                               "{}x{})", have.width, have.height, size.width, size.height,
                               eye_limit.width, eye_limit.height);
        // Both hand-offs (RecordStereoCopy here, CopyStereoFrame on the present thread) and the
        // desktop mirror read the eye from these, so all of them get the fitted image and size.
        stereo.image[eye]=fitted->image;stereo.extent[eye]=size;stereo.crop[eye].rect={{0,0},size};
        frame.vr_eye_image[eye]=fitted->image;frame.vr_eye_extent[eye]=size;
        frame.vr_eye_rect[eye]={{0,0},size};
    }
    if (eyes_ok) {
    frame.vr_stereo=true;frame.vr_eye_offset_m=.5f*NativeStereo::Ipd(frame.vr_tag.record);
    frame.vr_eye_bgra=format==vk::Format::eB8G8R8A8Srgb;
    stereo.eye_offset_m=frame.vr_eye_offset_m;stereo.native=true;
    }
    if (eyes_ok && !frame.vr_tag.hold) {
        const bool capture_turn = capture && ui_free && VrNativeTurn::Enabled();
        // The ordinary corrected pair still has to be ready if the warp is
        // busy. Reuse the raw views for that correction even at rest.
        const bool correct_eyes =
            !stereo.native_layers && turn_views && settings.canted_eyes &&
            (VR::Cant::Canted(cant[0]) || VR::Cant::Canted(cant[1]));
        if (turn_views && (capture_turn || correct_eyes)) {
            for (u32 e = 0; e < 2; ++e) {
                const auto& target = frame.native_eyes[e];
                if (stereo.image[e] != target->image ||
                    !(target->image_ci.flags & vk::ImageCreateFlagBits::eMutableFormat))
                    break; // fitted or immutable pair, keep the copy path
                auto& view = frame.native_turn_views[e];
                if (!view) {
                    // Read raw bytes, including the swapchain's BGRA byte order.
                    auto [result, created] = instance.GetDevice().createImageViewUnique({
                        .image = target->image,
                        .viewType = vk::ImageViewType::e2D,
                        .format = vk::Format::eR8G8B8A8Unorm,
                        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
                    });
                    if (result != vk::Result::eSuccess)
                        break;
                    view = std::move(created);
                }
                stereo.view[e] = *view;
            }
        }
        if (capture_turn) {
            const auto& views = stereo.view;
            if (!views[0] || !views[1]) {
                GpuPassProfiler::MarkAt(draw_scheduler, 0xF11F'0000'0102ull,
                                        GpuPassProfiler::Group::VrHost, "Native turn colour capture");
            }
            stereo.native_turn = VrNativeTurn::CaptureColour(
                draw_scheduler, cmd, stereo.image, views, stereo.extent, {crops[0].rect, crops[1].rect},
                world_size, frame.vr_tag.record.id, capture);
            if (stereo.native_turn && stereo.native_turn->borrowed[0])
                frame.native_turn_lease = stereo.native_turn;
        }
        GpuPassProfiler::MarkAt(draw_scheduler,
                                stereo.native_layers ? 0xF11F'0000'0014ull : 0xF11F'0000'0012ull,
                                GpuPassProfiler::Group::VrHost,
                                stereo.native_layers ? "VR direct scene layers to XR (attempt)"
                                                     : "VR eye copy into the XR swapchains");
        frame.vr_published = openxr_presenter->RecordStereoCopy(
            cmd, stereo, frame.vr_tag, *draw_scheduler.GetMasterSemaphore());
        if (stereo.native_layers) {
            if (frame.vr_published) {
                frame.vr_xr_only = true;
            } else {
                // Present's CopyStereoFrame needs durable, single-layer images.
                // The scene is still transfer-readable until the restore below.
                stage_eye(0);
                stage_eye(1);
            }
        }
    }
    if (frame.vr_published) {
        RENDER_DIAGNOSTIC_ONCE("native eye copy recorded (not pixel validation): L={}x{} R={}x{} process={} ui_free={}",
            stereo.extent[0].width, stereo.extent[0].height, stereo.extent[1].width,
            stereo.extent[1].height, process, ui_free);
        // The atlas and both world eyes are published as one frame, with the existing UI poses.
        GpuPassProfiler::MarkAt(draw_scheduler, 0xF11F'0000'0013ull,
                                GpuPassProfiler::Group::VrHost,
                                "VR UI atlas copy into its XR swapchain");
        openxr_presenter->RecordUiCopy(cmd, frame.vr_ui, frame.vr_tag);
    }
    if (ui_free && !process) {
        const vk::ImageMemoryBarrier2 barrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eMemoryRead,
            .oldLayout = vk::ImageLayout::eTransferSrcOptimal, .newLayout = scene.layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = world, .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 2}};
        cmd.pipelineBarrier2(vk::DependencyInfo{.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
    } else if (!ui_free) {
        source.Transit(vk::ImageLayout::eShaderReadOnlyOptimal,vk::AccessFlagBits2::eShaderRead,{},cmd);
    }
    static u64 count=0;
    if (++count%300==0) LOG_BENCHMARK_INFO(Render_Vulkan,"VR native stereo: {} pairs, {}x{} per-eye source, IPD {:.1f} mm, multiview colour, direct copy {}",
        count,size.width,size.height,NativeStereo::Ipd(frame.vr_tag.record)*1000.f,frame.vr_published);
    return eyes_ok && ui_free;
}
