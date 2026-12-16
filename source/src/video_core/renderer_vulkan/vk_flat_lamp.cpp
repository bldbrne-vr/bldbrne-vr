// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <future>
#include <optional>
#include <string>
#include <vector>
#include <imgui.h>

#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/vr/bloodborne_assets.h"
#include "core/vr/lamp_channel.h"
#include "core/vr/lamp_page.h"
#include "core/vr/lamp_presentation.h"
#include "core/vr/page_pad.h"
#include "core/vr/vr_page_render.h"
#include "imgui/imgui_texture.h"
#include "input/controller.h"
#include "video_core/renderer_vulkan/vk_flat_lamp.h"

namespace Vulkan::FlatLamp {
namespace {
namespace L = VR::Lamps;
namespace P = VR::Page;

// The page's art and font (as vr_page_runtime.cpp's TextureNames).
constexpr std::array<const char*, 4> TextureNames{"MENU_Common_00003", "MENU_Common_00001",
                                                  "KG_L_LR", "KG_L_UD"};
constexpr float FadeInS = 0.2f;

struct Rendered {
    u64 revision{0};
    bool ok{false};
    std::vector<u8> rgba; // PageWidth x PageHeight, straight alpha (ImGui's blend)
};

struct State {
    std::optional<L::Model> model;
    L::Presentation presentation;
    P::Glyphs glyphs;
    std::optional<std::future<Rendered>> job;
    u64 job_revision{0};
    std::chrono::steady_clock::time_point job_retry{};
    ImGui::RefCountedTexture texture;
    u64 texture_revision{0};
    // The next picture, until the texture worker has uploaded it: the shown one stays up meanwhile
    // (replaced at once, each up / down drew nothing for a frame or two, and the game's own box
    // blinked through: the user, 2026-12-16).
    ImGui::RefCountedTexture pending;
    u64 pending_revision{0};
    bool texture_announced{false};
    u32 prev{0}, blocked{0};
    bool armed{false};
    int dir{-1};
    float hold{0.0f}, next{0.0f};
    float opacity{0.0f};
    bool primed{false};
    u32 gaps{0}; // frames with the page open, once shown, that drew no picture (the blink)
};
State& S() {
    static State s;
    return s;
}

// The art and font, once the assets thread has them (each call asks for what is missing).
std::optional<P::Assets> LoadAssets() {
    std::array<std::shared_ptr<const VR::Assets::MenuTexture>, 4> t{};
    for (size_t i = 0; i < TextureNames.size(); ++i) {
        t[i] = VR::Assets::GetMenuTexture(TextureNames[i]);
    }
    const VR::GameText::GameFont* font = VR::Assets::GetPageFont();
    for (const auto& x : t) {
        if (x == nullptr) {
            return std::nullopt;
        }
    }
    if (font == nullptr) {
        return std::nullopt;
    }
    // (The textures stay alive: the loader keeps every texture it loaded.)
    const auto tex = [](const std::shared_ptr<const VR::Assets::MenuTexture>& x) {
        return P::Texture{static_cast<int>(x->width), static_cast<int>(x->height), x->rgba.data()};
    };
    P::Assets a;
    a.common3 = tex(t[0]);
    a.common1 = tex(t[1]);
    a.dpad_lr = tex(t[2]);
    a.dpad_ud = tex(t[3]);
    a.font = font;
    return a;
}

// A worker: the page and its glow drawn (the game's art), the glow's light added, then straight
// alpha for ImGui (the page's images are premultiplied, sRGB-encoded like the game's UI).
Rendered Draw(P::Assets assets, P::View view, u64 revision) {
    Rendered r;
    r.revision = revision;
    P::Image page, glow;
    if (!P::Render(assets, view, page, glow) || page.rgba.size() != glow.rgba.size()) {
        return r;
    }
    r.rgba.resize(page.rgba.size());
    for (size_t i = 0; i + 3 < page.rgba.size(); i += 4) {
        int c[3];
        int lit = 0;
        for (int k = 0; k < 3; ++k) {
            c[k] = std::min(255, page.rgba[i + k] + glow.rgba[i + k]);
            lit = std::max<int>(lit, glow.rgba[i + k]);
        }
        const int a = std::max<int>(page.rgba[i + 3], std::max<int>(glow.rgba[i + 3], lit));
        for (int k = 0; k < 3; ++k) {
            r.rgba[i + k] = static_cast<u8>(a > 0 ? std::min(255, c[k] * 255 / a) : 0);
        }
        r.rgba[i + 3] = static_cast<u8>(a);
    }
    r.ok = true;
    return r;
}

P::Glyphs PadGlyphs(Input::GameController* c) {
    const bool xbox = c != nullptr && Input::UsesXboxNames(c->GamepadType());
    const VR::PagePad::Names n =
        VR::PagePad::NamesFor(xbox ? VR::PagePad::Kind::Xbox : VR::PagePad::Kind::PlayStation);
    P::Glyphs g;
    g.confirm = n.confirm;
    g.back = n.back;
    g.prev = n.prev;
    g.next = n.next;
    g.value_prev = n.value_prev;
    g.value_next = n.value_next;
    return g;
}

void Close(State& s, const char* why) {
    if (!s.model) {
        return;
    }
    LOG_INFO(Render_Vulkan, "VR lamp: flat page closed ({}; {} frames without its picture once shown)",
             why, s.gaps);
    s.gaps = 0;
    s.model.reset();
    s.presentation.Reset();
    s.opacity = 0.0f;
    s.texture_announced = false;
    s.texture = {}; // (the next lamp never shows this one's page while its own is drawn)
    s.texture_revision = 0;
    s.pending = {};
    s.pending_revision = 0;
    L::g_flat_page_pad.store(false, std::memory_order_release);
}

} // namespace

void Frame(const ImVec2& origin, const ImVec2& size, float dt) {
    State& s = S();
    auto* const controller = (*Common::Singleton<Input::GameControllers>::Instance())[0];
    if (!s.primed) {
        // The art and font asked for at the first frame: ready long before the first lamp.
        s.primed = true;
        LoadAssets();
    }
    u32 now_buttons = 0;
    int lx = 128, ly = 128;
    if (controller != nullptr) {
        const auto ph = controller->Physical();
        now_buttons = ph.buttons | controller->InjectedButtons(); // (the tests' pad too)
        lx = ph.axes[0];
        ly = ph.axes[1];
    }

    if (!s.model) {
        auto offer = L::Mailbox().TakeOffer();
        if (!offer) {
            if (L::CoopLampNear()) {
                // The co-op host at a lit lamp: the game gives no prompt with a partner here, so
                // ours (core/vr/bloodborne_lamps.cpp CoopLamp: Cross opens the lamp page).
                const bool xbox =
                    controller != nullptr && Input::UsesXboxNames(controller->GamepadType());
                const std::string text = std::string(xbox ? "A" : "Cross") + "   Lamp";
                const float px = std::max(18.0f, size.y * 0.032f);
                const float w = ImGui::CalcTextSize(text.c_str()).x * px / ImGui::GetFontSize();
                const float cx = origin.x + 0.5f * size.x, y = origin.y + 0.80f * size.y;
                auto* draw = ImGui::GetForegroundDrawList();
                draw->AddRectFilled({cx - 0.5f * w - px * 1.5f, y - px * 0.5f},
                                    {cx + 0.5f * w + px * 1.5f, y + px * 1.5f},
                                    IM_COL32(0, 0, 0, 170));
                draw->AddText(nullptr, px, {cx - 0.5f * w, y}, IM_COL32(220, 212, 180, 255),
                              text.c_str());
            }
            return;
        }
        s.model.emplace(std::move(*offer));
        s.presentation.Reset();
        s.glyphs = PadGlyphs(controller);
        s.blocked = now_buttons; // the press that opened the box never answers the page
        s.prev = now_buttons;
        s.armed = false;
        s.dir = -1;
        s.opacity = 0.0f;
        s.texture_announced = false;
        L::g_flat_page_pad.store(true, std::memory_order_release);
        LOG_INFO(Render_Vulkan, "VR lamp: flat page opened (offer {}, {} travel pages{})",
                 s.model->offer.serial, s.model->offer.pages.size(),
                 s.model->offer.partner ? ", a partner here" : "");
    }
    L::Model& m = *s.model;
    if (!L::Mailbox().Active(m.offer.serial)) {
        Close(s, "lamp context ended");
        return;
    }

    // Input: only on a view already shown (Back may escape a stalled one), as the VR page.
    s.blocked &= now_buttons;
    const u32 live = now_buttons & ~s.blocked;
    const VR::PagePad::Nav nav = VR::PagePad::ReadNav(live, s.prev, lx, ly);
    s.prev = live;
    const float ax = std::abs(nav.x), ay = std::abs(nav.y);
    int dir = -1;
    if (ay > 0.6f && ay > 1.5f * ax) {
        dir = nav.y > 0.0f ? 0 : 1;
    } else if (ax > 0.6f && ax > 1.5f * ay) {
        dir = nav.x > 0.0f ? 3 : 2;
    }
    int step = -1;
    if (ax < 0.35f && ay < 0.35f) {
        s.armed = true;
        s.dir = -1;
    } else if (s.armed && dir >= 0) {
        if (dir != s.dir) {
            s.dir = dir;
            s.hold = 0.0f;
            s.next = 0.4f;
            step = dir;
        } else {
            s.hold += dt;
            if (s.hold >= s.next) {
                s.next = s.hold + 0.12f;
                step = dir;
            }
        }
    }
    std::optional<L::Request> action;
    if (nav.back || s.presentation.Ready(m)) {
        if (nav.back) {
            action = m.Back();
        } else if (nav.confirm) {
            action = s.presentation.Confirm(m);
        } else if (step == 0) {
            m.Move(-1);
        } else if (step == 1) {
            m.Move(1);
        } else if (nav.tab_prev || step == 2) {
            m.Tab(-1);
        } else if (nav.tab_next || step == 3) {
            m.Tab(1);
        }
    }
    if (action) {
        const L::Request request = *action;
        const bool sent = L::Mailbox().Submit(request);
        LOG_INFO(Render_Vulkan, "VR lamp: flat page action {} destination {}: {}",
                 static_cast<int>(request.action), request.destination,
                 sent ? "queued" : "expired");
        if (!sent) {
            L::Mailbox().Cancel(m.offer.serial);
        }
        Close(s, sent ? "lamp action queued" : "lamp request expired");
        return;
    }

    // The page's image for this selection: drawn on a worker, uploaded, then shown.
    const u64 revision = s.presentation.Update(m);
    if (s.job && s.job->wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        Rendered r = s.job->get();
        s.job.reset();
        if (r.ok && r.revision == revision) {
            s.pending = ImGui::RefCountedTexture::FromRgba(std::move(r.rgba), P::PageWidth,
                                                           P::PageHeight);
            s.pending_revision = r.revision;
        } else if (!r.ok) {
            s.job_revision = 0; // (art or font not loaded yet: again shortly)
            s.job_retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
        }
    }
    if (!s.job && s.job_revision != revision &&
        std::chrono::steady_clock::now() >= s.job_retry) {
        if (auto assets = LoadAssets()) {
            s.job_revision = revision;
            s.job = std::async(std::launch::async, Draw, *assets,
                               L::MakePage(m, s.glyphs, {}), revision);
        } else {
            s.job_retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
        }
    }
    if (s.pending && s.pending_revision == revision) {
        s.texture = std::move(s.pending); // uploaded: shown from this frame on
        s.texture_revision = s.pending_revision;
        s.pending = {};
        s.pending_revision = 0;
    }
    if (!s.texture) {
        s.gaps += s.texture_announced ? 1 : 0; // (once shown, never: the game's box would blink)
        return; // (nothing drawn yet: the game's box waits under a page not shown)
    }
    s.opacity = std::min(1.0f, s.opacity + dt / FadeInS);
    const auto image = s.texture.GetTexture();
    auto* draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(origin, ImVec2{origin.x + size.x, origin.y + size.y},
                        IM_COL32(0, 0, 0, static_cast<int>(150.0f * s.opacity)));
    const float scale = std::min(size.x * 0.96f / static_cast<float>(P::PageWidth),
                                 size.y * 0.96f / static_cast<float>(P::PageHeight));
    const float w = scale * static_cast<float>(P::PageWidth);
    const float h = scale * static_cast<float>(P::PageHeight);
    const ImVec2 p0{origin.x + 0.5f * (size.x - w), origin.y + 0.5f * (size.y - h)};
    draw->AddImage(image.im_id, p0, ImVec2{p0.x + w, p0.y + h}, ImVec2{0.0f, 0.0f},
                   ImVec2{1.0f, 1.0f}, IM_COL32(255, 255, 255, static_cast<int>(255.0f * s.opacity)));
    // Shown: the site may now take the answer to this selection (as an accepted XR frame does).
    s.presentation.Presented(s.texture_revision);
    if (s.presentation.Ready(m)) {
        L::Mailbox().Present(m.offer.serial);
        if (!s.texture_announced) {
            s.texture_announced = true;
            LOG_INFO(Render_Vulkan, "VR lamp: flat page shown ({}x{} at {:.0f}x{:.0f} px)",
                     P::PageWidth, P::PageHeight, w, h);
        }
    }
}

} // namespace Vulkan::FlatLamp
