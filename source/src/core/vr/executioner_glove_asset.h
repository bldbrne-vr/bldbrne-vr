// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include "core/vr/animated_item_asset.h"
#include "core/vr/executioner_glove.h"
namespace VR::ExecutionerGlove {
inline std::shared_ptr<Assets::Model> Decode(std::span<const u8> data) {
    return AnimatedItem::Decode<Model, TextureSize, TextureLevels, MaxVertices, MaxIndices, true>(data);
}
} // namespace VR::ExecutionerGlove
