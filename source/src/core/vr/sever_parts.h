// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "core/vr/sever_policy.h"

// What each enemy keeps, known before the blow (the user, 2026-12-27: fewer parts, but the same
// every time). A cut is decided at the kill, from the enemy and the body struck alone: the claw
// bites only where a part will come off, and an enemy's left side does as its right.
//  - A giant (a whole arm or leg of it is TooBig: the Cleric Beast, Vicar Amelia, a boar) loses
//    its head, its hands, its feet and its tail. Its forearm struck: the hand; its shin: the
//    foot; its upper arm, its thigh, its body: nothing.
//  - A part that one side of an enemy cannot lose (no bones for it, its mesh not joined there), the
//    other keeps too.
//  - A creature's own limb (a spider's leg, a wing), a tail, a tentacle, one neck of many: one cut
//    each. Struck anywhere on it, the whole of it comes off (the user, 2026-12-27: "way too many
//    parts, is that sensible?", "review all enemies and limit sensibly", "dude simplify"): at its
//    root, or as near to it as it is thin enough; never a crumb shorter than MinPieceM, nor
//    MaxAsideM and more out from the blow. A worm still parts where it is struck.
//  - Tangles (a heap of bodies) are left whole.
// The two tables below are made by tools/sever_parts from the game's own models (its rules are this
// header's and sever_policy.h's): made again when one of those changes. An enemy not listed loses
// whatever is struck.
namespace VR::Sever {

namespace Parts {
enum : std::uint16_t {
    Head = 1 << 0,
    Half = 1 << 1,
    Arm = 1 << 2,
    Forearm = 1 << 3,
    Hand = 1 << 4,
    Leg = 1 << 5,
    Shin = 1 << 6,
    Foot = 1 << 7,
    Tail = 1 << 8,
    Limb = 1 << 9, // a creature's own (a spider's leg, a wing)
    Every = (1 << 10) - 1,
    Giant = Half | Arm | Forearm | Leg | Shin, // what a giant keeps
};
} // namespace Parts

struct KeptParts {
    std::int32_t chr;
    std::uint16_t parts;
};
// The only bones a creature's tails, own limbs and necks are cut through, by name, '|' between
// them.
struct CutPlaces {
    std::int32_t chr;
    std::string_view bones;
};
inline constexpr float MinPieceM = 0.25f;
inline constexpr float MaxAsideM = 1.2f; // no part comes off further out from the blow than this

// clang-format off
// (tools/sever_parts: begin)
inline constexpr std::array<KeptParts, 55> KeptPartsTable{{
    {1001, 0x100}, {1070, 0x100}, {1110, 0x001}, {1150, 0x3FF}, {1170, 0x300}, {1171, 0x301},
    {1180, 0x3FF}, {1190, 0x3FF}, {1250, 0x3FF}, {1260, 0x3FF}, {1270, 0x06E}, {1271, 0x06E},
    {1300, 0x101}, {1400, 0x100}, {2000, 0x010}, {2120, 0x044}, {2400, 0x06E}, {2510, 0x0EE},
    {2530, 0x3FF}, {2531, 0x3FF}, {2560, 0x080}, {2570, 0x06E}, {2910, 0x090}, {3100, 0x3FF},
    {3110, 0x011}, {3130, 0x06E}, {4010, 0x06E}, {4021, 0x3FF}, {4060, 0x06E}, {4150, 0x3FF},
    {4500, 0x06E}, {5000, 0x06E}, {5010, 0x06E}, {5020, 0x06E}, {5030, 0x3FF}, {5032, 0x3FF},
    {5033, 0x101}, {5040, 0x06E}, {5070, 0x3FF}, {5080, 0x06E}, {5090, 0x06E}, {5100, 0x100},
    {5110, 0x06E}, {5120, 0x36E}, {5130, 0x003}, {5140, 0x37E}, {5160, 0x3FF}, {5420, 0x3FF},
    {5500, 0x36E}, {5501, 0x3FF}, {5502, 0x3FF}, {5521, 0x3FF}, {5522, 0x3FF}, {7010, 0x0FF},
    {7110, 0x06E},
}};
inline constexpr std::array<CutPlaces, 39> CutPlacesTable{{
    {1000, "Neck2|Tail"},
    {1001, "Neck2"},
    {1100, "Neck1|Tail"},
    {1110, "L_leg1_1|R_leg1_1|L_leg2_1|R_leg2_1|L_leg3_1|R_leg3_1|L_leg4_1|R_leg4_1|L_leg5_1|"
           "R_leg5_1|L_leg6_1|R_leg6_1|Tail1"},
    {1111, "L_leg1_1|R_leg1_1|L_leg2_1|R_leg2_1|L_leg3_1|R_leg3_1|L_leg4_1|R_leg4_1|L_leg5_1|"
           "R_leg5_1|L_leg6_1|R_leg6_1|Tail1"},
    {1140, "Neck2|Tail"},
    {1160, "Neck3|L HorseLink|R HorseLink|Tail"},
    {1170, "Neck2"},
    {1210, "Neck|L_Arm01|R_Arm01|L_Leg04|L_Leg00|R_Leg04|R_Leg00|R_Leg08|R_Leg12|L_Leg08|L_Leg12|"
           "Tail01"},
    {1230, "NeckA7|L_ArmUpper|R_ArmUpper|Tail1"},
    {1240, "Neck2|Tail|L HorseLink|R HorseLink"},
    {1241, "Neck2|Tail|L HorseLink|R HorseLink"},
    {1270, "Head|Tail"},
    {1271, "Head|Tail"},
    {1300, "L_leg1_1|R_leg1_1|L_leg2_1|R_leg2_1|L_leg3_1|R_leg3_1|L_leg4_1|R_leg4_1|L_leg5_1|"
           "R_leg5_1|L_leg6_1|R_leg6_1"},
    {1400, "Neck|L_Arm_1|R_Arm_1|L_Leg_A_1|R_Leg_A_1|R_Leg_C_1|L_Leg_E_1|R_Leg_G_1|L_Leg_C_1|"
           "R_Leg_E_1"},
    {2110, "Neck|L_Wing_A|L_Wing_B|L_Wing_C|R_Wing_A|R_Wing_B|R_Wing_C|Tail"},
    {2180, "Neck2|Tail"},
    {2520, "Neck|Tail"},
    {2521, "Neck|Tail"},
    {2540, "Neck2|Tail_A|Tail_B_00"},
    {2550, "Neck2|Tail_A|Tail_B_00"},
    {3110, "Tail"},
    {4070, "Neck|Tail"},
    {4080, "Neck2|Tail|L HorseLink|R HorseLink"},
    {4100, "Neck2|Tail|L HorseLink|R HorseLink"},
    {5010, "Neck4|Tail_101"},
    {5020, "Neck2|Tail"},
    {5040, "Neck2|Tail|Tail_B"},
    {5090, "Neck1|Tail"},
    {5100, "Neck_4"},
    {5120, "Neck_4|L_Arm_B_Hand|R_Arm_B_Hand|L_Arm_A_Hand|R_Arm_A_Hand|L_Arm_C_Hand|R_Arm_C_Hand|"
           "R_Arm_D_Hand"},
    {5140, "Neck_4"},
    {5400, "Neck1|TailB02|TailC|TailD"},
    {5500, "Neck2|L HorseLink|R HorseLink"},
    {5510, "L_Arm4_11|L_Arm2_11|L_Arm1_11|Neck3|R_Arm1_11|R_Arm2_11|L_Arm3_11|R_Arm3_11|L_Wing_1|"
           "R_Wing_1|R_Arm4_11"},
    {7000, "Neck|Tail"},
    {7110, "Horse_A Head|Horse_A L HorseLink|Horse_A R HorseLink|Horse_B Head|"
           "Horse_B L HorseLink|Horse_B R HorseLink"},
    {7500, "Neck1|Tail"},
}};
// (tools/sever_parts: end)
// clang-format on

constexpr std::uint16_t PartOf(const Site& s) {
    switch (s.limb) {
    case Limb::None:
        return 0;
    case Limb::Head:
        return Parts::Head;
    case Limb::Torso:
        return Parts::Half;
    case Limb::Tail:
        return Parts::Tail;
    case Limb::LeftArm:
    case Limb::RightArm:
    case Limb::LeftLeg:
    case Limb::RightLeg:
        break;
    }
    switch (s.bone) {
    case Bone::UpperArm:
        return Parts::Arm;
    case Bone::Forearm:
        return s.end ? Parts::Hand : Parts::Forearm;
    case Bone::Thigh:
        return Parts::Leg;
    case Bone::Calf:
        return s.end ? Parts::Foot : Parts::Shin;
    default:
        break;
    }
    return Detail::Has({s.key.data(), Detail::KeyLength(s.key)}, "horselink") ? Parts::Foot
                                                                              : Parts::Limb;
}

constexpr std::uint16_t KeptOf(std::int32_t chr) {
    for (const KeptParts& k : KeptPartsTable) {
        if (k.chr == chr) {
            return k.parts;
        }
    }
    return 0;
}

// What this blow takes off this enemy: the site struck, the hand or the foot in its place (a
// giant's), the whole forearm (a hand that does not come off alone), or none. `kept`: KeptOf.
constexpr Site Allowed(std::uint16_t kept, const Site& site) {
    const std::uint16_t part = PartOf(site);
    if (part == 0 || (kept & part) == 0) {
        return site;
    }
    if (site.bone == Bone::Forearm || site.bone == Bone::Calf) {
        const Site other = site.end ? WholeBone(site) : AtEnd(site);
        if ((kept & PartOf(other)) == 0) {
            return other;
        }
    }
    return {};
}

// The bones of this enemy its tails, own limbs and necks are never cut through, 0 / 1 a bone;
// empty: it has no such list.
inline std::vector<std::uint8_t> KeptBones(std::int32_t chr, std::span<const BoneRef> bones) {
    std::vector<std::uint8_t> out;
    for (const CutPlaces& places : CutPlacesTable) {
        if (places.chr != chr) {
            continue;
        }
        out.assign(bones.size(), 1);
        for (std::size_t i = 0; i < bones.size(); ++i) {
            for (std::string_view left = places.bones; !left.empty();) {
                const std::size_t end = std::min(left.find('|'), left.size());
                if (left.substr(0, end) == bones[i].name) {
                    out[i] = 0;
                    break;
                }
                left.remove_prefix(std::min(end + 1, left.size()));
            }
        }
        break;
    }
    return out;
}

// Whether the list above says where this chain is cut: a tail, a neck, a limb by a creature's own
// names (not an upper arm, a forearm, a thigh, a shin).
inline bool OwnNamed(const Site& site, std::span<const BoneRef> bones, const Chain& chain) {
    return site.limb == Limb::Head || site.limb == Limb::Tail || ByContact(site, bones) ||
           (site.limb != Limb::Torso && chain.Valid() &&
            !Detail::IsBone(bones[static_cast<std::size_t>(chain.cut)].name, site.bone));
}

// Up from a bone it is never cut through to the next one of the same limb that it is, or none.
inline Chain StepUp(Chain chain, const Site& site, std::span<const BoneRef> bones,
                    std::span<const std::uint8_t> keeps) {
    const int side = Detail::SideOf(site.limb);
    for (std::size_t steps = 0;
         chain.Valid() && static_cast<std::size_t>(chain.cut) < keeps.size() &&
         keeps[static_cast<std::size_t>(chain.cut)] != 0;
         ++steps) {
        const std::int32_t up = bones[static_cast<std::size_t>(chain.cut)].parent;
        if (steps > bones.size() || up < 0 || static_cast<std::size_t>(up) >= bones.size()) {
            return {};
        }
        const std::string_view name = bones[static_cast<std::size_t>(up)].name;
        if (!Detail::Own(name) || (side != 0 && Detail::Side(name) != side)) {
            return {}; // (off its limb, onto the body)
        }
        chain = {up, chain.cut};
    }
    return chain;
}
// ... and down, toward its end.
inline Chain StepDown(Chain chain, std::span<const BoneRef> bones,
                      std::span<const std::uint8_t> keeps) {
    for (std::size_t steps = 0;
         chain.Valid() && static_cast<std::size_t>(chain.cut) < keeps.size() &&
         keeps[static_cast<std::size_t>(chain.cut)] != 0;
         ++steps) {
        chain = steps <= bones.size() ? Detail::ChildOf(bones, chain.child, 0, true) : Chain{};
    }
    return chain;
}

// Whether `at` is out beyond the segment struck, more than MaxAsideM from the blow: what was struck
// would stay on and something else fall off (a blow on Rom's back end, the tip of its tail).
inline bool FarOut(const Chain& struck, const Chain& at, std::span<const BoneRef> bones,
                   std::span<const Vec3> joints, Vec3 contact) {
    if (!at.Valid() || at.cut == struck.cut || static_cast<std::size_t>(at.cut) >= joints.size()) {
        return false;
    }
    const Vec3 d = Detail::Sub(joints[static_cast<std::size_t>(at.cut)], contact);
    if (!(Detail::Dot(d, d) > MaxAsideM * MaxAsideM)) { // (nor where the blow is unknown)
        return false;
    }
    std::int32_t b = at.cut;
    for (std::size_t steps = 0; b >= 0 && b != struck.cut && steps <= bones.size(); ++steps) {
        b = static_cast<std::size_t>(b) < bones.size() ? bones[static_cast<std::size_t>(b)].parent
                                                       : -1;
    }
    return b == struck.cut;
}

// The bone this blow cuts through: the struck body's (FindChain), a tail's or a worm's segment
// nearest the blow (NearestChain), on a creature with a list the nearest place on it. Invalid:
// none.
inline Chain CutChain(const Site& site, std::span<const BoneRef> bones,
                      std::span<const Vec3> joints, Vec3 contact,
                      std::span<const std::uint8_t> keeps) {
    Chain chain = FindChain(site, bones);
    if (!chain.Valid()) {
        return chain;
    }
    if (ByContact(site, bones)) {
        // (From the struck segment down; from the first above it that may be cut, where it may
        // not.)
        const Chain up = StepUp(chain, site, bones, keeps);
        const Chain at = NearestChain(site, bones, up.Valid() ? up : chain, joints, contact, keeps);
        if (keeps.empty()) {
            return at;
        }
        const Chain hit = NearestChain(site, bones, chain, joints, contact); // (its own segment)
        return FarOut(hit, at, bones, joints, contact) ? Chain{} : at;
    }
    if (keeps.empty() || !OwnNamed(site, bones, chain)) {
        return chain;
    }
    if (site.limb == Limb::Head) { // toward the head first: what comes off has it on
        const Chain down = StepDown(chain, bones, keeps);
        return down.Valid() ? down : StepUp(chain, site, bones, keeps);
    }
    // A limb: what was struck and all beyond it; else, near enough, the next place out.
    if (const Chain up = StepUp(chain, site, bones, keeps); up.Valid()) {
        return up;
    }
    const Chain down = StepDown(chain, bones, keeps);
    return FarOut(chain, down, bones, joints, contact) ? Chain{} : down;
}

} // namespace VR::Sever
