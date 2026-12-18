// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

// The headset swapchains' sizes against the runtime's two size limits. Header-only
// (tests/test_xr_size.cpp); used by OpenXRPresenter (EnsureSwapchains, EnsureDibrPair, the DIBR
// eye check) and Presenter::RecordVrStereo.
//
// - The largest swapchain IMAGE (XrSystemGraphicsProperties::maxSwapchainImageWidth/Height;
//   Meta Link 4096x4096) bounds every swapchain we create.
// - The largest image RECT of a view (XrViewConfigurationView::maxImageRectWidth/Height; Meta
//   Link at the 1x slider 2848x3136, twice its recommended 1424x1568) bounds what ONE eye submits
//   as its imageRect.
//
// The centre image (mono frames, AER, the menu panel, CopyStereoFrame) is the whole render, and
// each eye submits a crop of it: only the crops are image rects. Until 2026-10-07 the whole render
// was fitted into one eye's largest rect, so on Meta Link a 3200-wide render was scaled to
// 2848x1893, and DIBR, which required that swapchain at the render's size, refused every frame:
// mono to both eyes (no stereo depth: hands and weapons looked huge), no DIBR pair, so no late warp
// (wobble) and no render pitch bias. DIBR eyes never use the centre image's swapchains: each eye
// goes to its own swapchain of a DIBR pair, sized from its crop (and vr.ini eye_size), and is
// checked against both limits here (CheckDibrEyes).

#include <algorithm>
#include <array>
#include <string_view>

#include "common/types.h"

namespace Vulkan::VrXrSize {

struct Size {
    u32 width{};
    u32 height{};
    bool operator==(const Size&) const = default;
};

// The centre image's swapchains for a `frame`-sized render: the frame itself, or (larger than the
// runtime's largest swapchain image `max_swapchain`) scaled down to fit it, aspect kept, at least
// 1 px. Never limited by the per-eye largest image rect: that is checked per crop
// (CropFitsRect), not against the whole frame.
struct FrameFit {
    Size size{};
    bool scaled{false};
};

inline FrameFit CentreSwapchain(Size frame, Size max_swapchain) {
    FrameFit fit{frame, false};
    if (frame.width == 0 || frame.height == 0) {
        return fit;
    }
    const u32 max_w = std::max<u32>(max_swapchain.width, 1);
    const u32 max_h = std::max<u32>(max_swapchain.height, 1);
    if (frame.width <= max_w && frame.height <= max_h) {
        return fit;
    }
    const double scale = std::min(static_cast<double>(max_w) / frame.width,
                                  static_cast<double>(max_h) / frame.height);
    fit.size = {std::clamp<u32>(static_cast<u32>(frame.width * scale), 1, max_w),
                std::clamp<u32>(static_cast<u32>(frame.height * scale), 1, max_h)};
    fit.scaled = true;
    return fit;
}

// One crop (an eye's imageRect) within the runtime's largest image rect.
inline bool CropFitsRect(Size crop, Size max_rect) {
    return crop.width <= max_rect.width && crop.height <= max_rect.height;
}

// The most one eye image may be for the runtime: within its largest swapchain and both views'
// largest image rects. A limit the runtime left at 0 (not reported) is the other one; the largest
// swapchain itself is never 0 (OpenXRPresenter keeps 4096 when the runtime gives none).
inline Size EyeLimit(Size max_swapchain, Size max_rect_left, Size max_rect_right) {
    const auto pick = [](u32 swapchain, u32 left, u32 right) {
        u32 limit = swapchain;
        for (const u32 rect : {left, right}) {
            if (rect != 0) {
                limit = std::min(limit, rect);
            }
        }
        return limit;
    };
    return {pick(max_swapchain.width, max_rect_left.width, max_rect_right.width),
            pick(max_swapchain.height, max_rect_left.height, max_rect_right.height)};
}

// Native stereo's eyes are made at the render's size; one larger than `limit` (EyeLimit) is
// scaled down to the largest even size of its own aspect inside it (the same FOV, fewer pixels),
// instead of going mono. An eye that fits, an empty eye or an empty limit: unchanged.
inline Size FitEye(Size eye, Size limit) {
    if (eye.width == 0 || eye.height == 0 || limit.width < 2 || limit.height < 2 ||
        (eye.width <= limit.width && eye.height <= limit.height)) {
        return eye;
    }
    // The tighter side takes the limit, the other follows the aspect (integers, rounded down).
    const bool height_tight = static_cast<u64>(limit.height) * eye.width <=
                              static_cast<u64>(limit.width) * eye.height;
    const Size scaled =
        height_tight
            ? Size{static_cast<u32>(static_cast<u64>(eye.width) * limit.height / eye.height),
                   limit.height}
            : Size{limit.width,
                   static_cast<u32>(static_cast<u64>(eye.height) * limit.width / eye.width)};
    return {std::clamp<u32>(scaled.width & ~1u, 2u, limit.width & ~1u),
            std::clamp<u32>(scaled.height & ~1u, 2u, limit.height & ~1u)};
}

// Why DIBR eyes cannot go to the headset at their size (CheckDibrEyes).
enum class EyeRefusal : u8 {
    None,
    Empty,     // an eye of 0 pixels (no crop)
    ImageRect, // an eye larger than the runtime's largest image rect (its whole image is its rect)
    Swapchain, // an eye larger than the runtime's largest swapchain image
};

inline std::string_view RefusalText(EyeRefusal refusal) {
    switch (refusal) {
    case EyeRefusal::Empty:
        return "an eye crop is empty";
    case EyeRefusal::ImageRect:
        return "an eye is larger than the runtime's largest eye image rect";
    case EyeRefusal::Swapchain:
        return "an eye is larger than the runtime's largest swapchain image";
    default:
        return "";
    }
}

// DIBR eyes `eyes` (each its crop of the render, or vr.ini eye_size's enlargement of it): each goes
// to its own swapchain of a DIBR pair and is submitted whole as its view's imageRect, so each must
// fit the largest image rect `max_rect` and the largest swapchain `max_swapchain`. The render's own
// size plays no part (the capture stays inside the emulator).
inline EyeRefusal CheckDibrEyes(const std::array<Size, 2>& eyes, Size max_swapchain,
                                Size max_rect) {
    for (const Size& eye : eyes) {
        if (eye.width == 0 || eye.height == 0) {
            return EyeRefusal::Empty;
        }
    }
    for (const Size& eye : eyes) {
        if (eye.width > max_swapchain.width || eye.height > max_swapchain.height) {
            return EyeRefusal::Swapchain;
        }
    }
    for (const Size& eye : eyes) {
        if (!CropFitsRect(eye, max_rect)) {
            return EyeRefusal::ImageRect;
        }
    }
    return EyeRefusal::None;
}

// A DIBR pair's swapchain size for eyes up to `need`: rounded up to 64 px (small crop changes keep
// the swapchains), never past the largest swapchain (`need` itself must fit: CheckDibrEyes).
inline Size DibrAlloc(Size need, Size max_swapchain) {
    const auto up = [](u32 v, u32 limit) {
        return std::max(v, std::min((v + 63u) & ~63u, limit));
    };
    return {up(need.width, max_swapchain.width), up(need.height, max_swapchain.height)};
}

// Preserve the single-pass layout when possible. Larger native pairs use
// one array layer per eye, with no loss of resolution. Never round past a limit.
struct TurnLayout {
    Size extent{};
    bool layered{};
};
inline TurnLayout NativeTurnLayout(Size left, Size right, Size limit) {
    const u32 width = std::max(left.width, right.width);
    const u32 height = std::max(left.height, right.height);
    if (!left.width || !right.width || !left.height || !right.height ||
        width > limit.width || height > limit.height)
        return {};
    if (left.width > limit.width - right.width)
        return {{width, height}, true};
    return {{left.width + right.width, height}, false};
}

// XR allocation failures can be temporary. Throttle retries per rounded array
// extent and bound the total attempts even when the requested size keeps changing.
// Only consulted when a new layered swapchain is needed, never on a reuse.
class ArrayRetry {
public:
    bool Allowed(Size size, u64 frame) const {
        const auto& entry = entries[Find(size)];
        return frame >= entry.retry_at;
    }

    u32 Rejected(Size size, u64 frame) {
        auto& entry = entries[Find(size)];
        const u32 delay = entry.size == size ? std::min(2u * entry.delay, 480u) : 30u;
        entry = {size, frame + delay, delay};
        return delay;
    }

    void Accepted(Size size) {
        auto& entry = entries[Find(size)];
        if (entry.size == size)
            entry = {};
    }

private:
    struct Entry {
        Size size{};
        u64 retry_at{};
        u32 delay{};
    };
    // On a miss, the earliest available slot controls admission. Never evict
    // a pending retry just because the next requested extent differs.
    size_t Find(Size size) const {
        size_t first = 0;
        for (size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].size == size)
                return i;
            if (entries[i].retry_at < entries[first].retry_at)
                first = i;
        }
        return first;
    }

    std::array<Entry, 4> entries{};
};

} // namespace Vulkan::VrXrSize
