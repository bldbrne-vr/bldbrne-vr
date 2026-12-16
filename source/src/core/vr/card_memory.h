// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include "common/types.h"

namespace VR {

// Dedicated graphics memory in bytes, queried once. Windows uses the largest hardware
// adapter reported by DXGI. The Linux launcher supplies the selected Vulkan adapter's
// local heap via VR_CARD_GB (GiB). Unknown adapters keep the base tier.
u64 CardMemoryBytes();

} // namespace VR
