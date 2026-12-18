// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR
// (https://github.com/bldbrne-vr/bldbrne-vr). Licensed, at your option, under the GNU Affero
// General Public License v3.0 or later (LICENSES/AGPL-3.0-or-later.txt) or under the General
// Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep
// every copyright notice, credit Bldbrne-VR, and meet the conditions of the licence you choose.

#pragma once

#include <chrono>
#include <future>
#include <optional>
#include <utility>

#include "common/polyfill_thread.h"

namespace VR::NativeTurn {

// One owner polls this job. Cancellation is sticky: even if the preference
// changes back, finish discarding the old result before starting another build.
// The worker owns its result and never calls back into the presenter.
template <typename Result>
class Preparation {
public:
    ~Preparation() {
        Drain();
    }

    bool Busy() const {
        return future.valid();
    }

    template <typename Build>
    bool Start(Build build) {
        if (Busy())
            return false;
        try {
            stop = std::stop_source{};
            future = std::async(std::launch::async, std::move(build), stop.get_token());
            return true;
        } catch (...) {
            stop = std::stop_source{std::nostopstate};
            return false;
        }
    }

    void Cancel() {
        stop.request_stop();
    }

    // No result means still building or cancelled. An empty Result signals
    // failure, so the caller can fall back without retrying every refresh.
    std::optional<Result> Poll(bool requested) {
        if (!Busy())
            return std::nullopt;
        if (!requested)
            Cancel();
        if (future.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
            return std::nullopt;
        const bool cancelled = stop.stop_requested();
        stop = std::stop_source{std::nostopstate};
        try {
            auto result = future.get();
            if (!cancelled)
                return result;
        } catch (...) {
            if (!cancelled)
                return Result{};
        }
        return std::nullopt;
    }

    // Teardown only. The owning device must outlive any in-flight driver call.
    void Drain() {
        Cancel();
        if (Busy()) {
            future.wait();
            future = {};
        }
    }

private:
    std::stop_source stop{std::nostopstate};
    std::future<Result> future;
};

} // namespace VR::NativeTurn
