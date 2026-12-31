// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <miniz.h>
#include <cmrc/cmrc.hpp>

#include "common/logging/log.h"
#include "common/thread.h"
#include "core/vr/bloodborne_assets.h"
#include "core/vr/bloodborne_watch.h"

CMRC_DECLARE(res);

namespace VR::Bloodborne::WatchModel {

namespace {

namespace W = VR::WristWatch;
constexpr s32 ModelBase = VR::Assets::RuntimeModelBase + 0x3D000000;

struct Data {
    std::vector<W::Watch> watches;
    W::SleeveTable sleeves;
};

std::vector<u8> Inflate(const char* path) {
    const auto fs = cmrc::res::get_filesystem();
    if (!fs.is_file(path)) {
        return {};
    }
    const auto file = fs.open(path);
    u32 size{};
    if (file.size() < 8) {
        return {};
    }
    std::memcpy(&size, file.begin(), 4);
    if (size > 64u << 20) {
        return {};
    }
    std::vector<u8> out(size);
    mz_ulong length = size;
    if (mz_uncompress(out.data(), &length, reinterpret_cast<const u8*>(file.begin()) + 4,
                      static_cast<mz_ulong>(file.size() - 4)) != MZ_OK ||
        length != size) {
        return {};
    }
    return out;
}

using Outfit = std::tuple<int, int, bool>;
struct State {
    std::mutex mutex;
    std::shared_ptr<const Data> data;
    std::shared_ptr<const Ready> ready;
    Outfit built{-2, -2, false};
    Outfit wanted{-2, -2, false};
    std::chrono::steady_clock::time_point since{};
    bool working{false};
    s32 next{0};
};
State& S() {
    static State* state = new State; // never destroyed: its thread may outlive the statics
    return *state;
}
std::atomic_bool g_failed{false};

std::shared_ptr<const Ready> Build(const std::shared_ptr<const Data>& data,
                                   const Outfit& o, s32 id) {
    const auto& d = *data;
    const auto& [glove, coat, male] = o;
    const auto by_glove = [&](int g) {
        return std::ranges::find_if(d.watches, [&](const W::Watch& w) { return w.glove == g; });
    };
    auto w = by_glove(glove > 0 ? glove : -1);
    const bool known = w != d.watches.end();
    if (!known) {
        w = by_glove(72000); // a mod's glove: the Hunter Gloves' watch, as it is
        if (w == d.watches.end()) {
            return nullptr;
        }
    }
    // Every model was made over the male sleeve of its own set.
    const auto made = d.sleeves.Worn(w->glove, w->glove > 0 ? w->glove - 1000 : 0, true);
    const auto worn = known ? d.sleeves.Worn(glove, coat, male) : made;
    if (!made || !worn) {
        return nullptr;
    }
    const auto cuff = W::CuffClearance(w->glove, coat, male);
    const auto inlay = W::InlayForCoat(coat);
    const W::Fitted fit = W::Fit(*w, *made, *worn, cuff);
    const W::Tubes tubes = W::TubesOf(*w);
    auto model = std::make_shared<VR::Assets::Model>();
    model->id = id;
    model->vertices.resize(w->vertices.size());
    for (std::size_t i = 0; i < w->vertices.size(); ++i) {
        const W::Vertex& v = w->vertices[i];
        const W::V3& p = fit.position[i];
        auto& out = model->vertices[i];
        const std::array<float, 3> at{1e-3f * p.x, 1e-3f * p.y, 1e-3f * p.z};
        for (int k = 0; k < 3; ++k) {
            out.position[k] = at[static_cast<std::size_t>(k)];
            out.normal[k] = static_cast<float>(v.n[static_cast<std::size_t>(k)]) / 127.0f;
            model->min[k] = i == 0 ? out.position[k] : std::min(model->min[k], out.position[k]);
            model->max[k] = i == 0 ? out.position[k] : std::max(model->max[k], out.position[k]);
        }
        if (v.lid && cuff.lid_turn != 0) {
            const auto n = fit.lid.Rotate(*w, {out.normal[0], out.normal[1], out.normal[2]});
            out.normal[0] = n.x;
            out.normal[1] = n.y;
            out.normal[2] = n.z;
        }
        const auto surface = W::Surface(w->glove, v, inlay);
        out.uv[0] = surface[0];
        out.uv[1] = v.kind == 15 || v.kind == 16 ? tubes.across[i] : surface[1];
    }
    // Fitting preserves topology. Share the parsed triangles across refits.
    model->packed_indices = std::shared_ptr<const std::vector<u16>>(data, &w->indices);
    auto ready = std::make_shared<Ready>();
    ready->model = id;
    ready->glove = glove;
    if (w->lid_indices) {
        ready->lid_indices = w->lid_indices;
        ready->cover = W::Cover::Fitted(w->glove, cuff.lid_turn);
    }
    ready->linen = W::LinenTint(w->glove);
    ready->gauge_part = W::GaugePart(w->glove);
    ready->tube = tubes.tube;
    ready->x = w->x;
    ready->t = w->t;
    ready->n = w->n;
    ready->face = w->at + fit.case_shift;
    ready->radius_m = 1e-3f * std::hypot(ready->face.y, ready->face.z);
    ready->number = {w->number[0] + fit.case_shift, w->number[1] + fit.case_shift};
    ready->scale = w->scale;
    ready->number_scale = w->number_scale;
    LOG_INFO(Core,
             "VR watch: glove {} coat {} {}: {} triangles, the case {:+.1f} mm and the strap up to "
             "{:.1f} mm from its own set's sleeve{}",
             glove, coat, male ? "male" : "female", w->indices.size() / 3, fit.lift_mm,
             fit.worst_mm, known ? "" : " (not a glove we know: the Hunter Gloves' watch)");
    VR::Assets::PutModel(id, std::move(model));
    return ready;
}

void Work(Outfit o, s32 id, std::chrono::steady_clock::time_point requested) {
    Common::SetCurrentThreadName("VR:Watch");
    auto& s = S();
    // Under s.mutex. Reselecting the same outfit starts a fresh dressing window.
    // The initial fit has no delay, so only the outfit needs to match then.
    const auto current = [&] { return o == s.wanted && (!s.ready || s.since == requested); };
    std::shared_ptr<const Data> data;
    {
        std::scoped_lock lock{s.mutex};
        if (!current()) {
            s.working = false;
            return;
        }
        data = s.data;
    }
    if (!data) {
        // Each parser owns its result. Release the inflated scratch before decoding the next.
        auto watches = W::ParseWatches(Inflate("src/resources/vr/watch_models.bin"));
        auto sleeves = W::ParseSleeves(Inflate("src/resources/vr/watch_sleeves.bin"));
        if (watches && sleeves) {
            data = std::make_shared<const Data>(Data{std::move(*watches), std::move(*sleeves)});
        }
    }
    auto candidate = data ? Build(data, o, id) : nullptr;
    {
        std::scoped_lock lock{s.mutex};
        s.data = std::move(data);
        s.working = false;
        // Only the current request can replace the watch or trigger the fallback.
        if (current()) {
            if (!candidate) {
                LOG_WARNING(Core, "VR watch: no watch for glove {} coat {}: the old gauge",
                            std::get<0>(o), std::get<1>(o));
                g_failed = true;
                return;
            }
            s.built = o;
            s.ready.swap(candidate);
        }
    }
    // Build registered the model. Release either the superseded fit or the previous watch
    // outside the watch lock, so the camera never waits on the asset registry here.
    if (candidate) {
        VR::Assets::DropModel(candidate->model);
    }
}

} // namespace

std::shared_ptr<const Ready> For(int glove, int coat, bool male) {
    auto& s = S();
    std::scoped_lock lock{s.mutex};
    const Outfit o{glove, coat, male};
    if (o == s.built && o == s.wanted) {
        return s.ready;
    }
    // The game takes a moment to load new clothes and wears the old ones until then. No watch
    // meanwhile: the last one stayed on the new gloves for a second (the Knight's on the Choir's).
    constexpr auto Dressing = std::chrono::milliseconds(1500);
    const auto now = std::chrono::steady_clock::now();
    if (o != s.wanted) {
        s.wanted = o;
        s.since = now;
    }
    if (o != s.built && !s.working && !g_failed.load(std::memory_order_relaxed) &&
        (!s.ready || now - s.since >= Dressing)) {
        s.working = true;
        std::thread(Work, o, ModelBase + s.next++, s.since).detach();
    }
    return nullptr;
}

bool Failed() {
    return g_failed.load(std::memory_order_relaxed);
}

} // namespace VR::Bloodborne::WatchModel
