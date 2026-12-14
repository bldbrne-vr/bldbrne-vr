// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include "core/libraries/np/np_matching2/room_authority.h"
#include "core/vr/bloodborne_coop.h"
#include "core/vr/bloodborne_seamless.h"
#include "core/vr/hook_util.h"

namespace VR::Bloodborne {

// A password alone keeps online mode on. Check membership even before the first
// pose (or with arm sharing off), and retain the existing grace through loads.
inline bool PartnerHere() {
    return Libraries::Np::NpMatching2::AnyRoomHasPartner() || CoopInSession() || SeamlessKept();
}

// A guest can outlive the roster during teardown. A solo reload, on the other
// hand, can temporarily have no hunter at all.
inline bool SoloHunter(const u8* player) {
    return !PartnerHere() &&
           (!player || (Hook::Plausible(player) && Hook::Read<s32>(player + 0x78) == 0));
}

} // namespace VR::Bloodborne
