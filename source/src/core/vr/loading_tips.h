// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <random>

#include "core/vr/controls_view.h"

namespace VR::LoadingTips {

enum class Page : std::uint8_t { Switching, Vials, Visceral, TwoHand, Tricks, BossLock, Original };
struct Tip {
    const char16_t* title{};
    const char16_t* body{};
};

// Published by the settings owner at startup and on changes. The guest UI thread never reads
// the presenter's mutable settings, and each open page keeps its original choice of words.
struct Controls {
    std::uint8_t shoulder : 1, thrust : 1, pull : 1, motion : 1, shared_grip : 1,
                 trigger_attach : 1, vial_pouch : 1, vial_shoulder : 1;
};
inline std::atomic<Controls> controls{};
inline std::atomic<ControlsView::Family> family{ControlsView::Family::Simple};
static_assert(std::atomic<Controls>::is_always_lock_free);
void PublishControls();

namespace Detail {
inline constexpr char16_t Grip[] =
    u"On a long haft, squeeze your weapon grip to free your other hand. Set that hand on the haft "
    u"and squeeze its grip. Release both grips to let go.";
inline constexpr char16_t GripTrigger[] =
    u"To steady a transformed weapon with a long haft, place your free hand on the haft and squeeze "
    u"that hand's trigger.";
inline constexpr char16_t Trick[] =
    u"Some trick weapons keep a secret even in their second form. Try different moves and "
    u"combinations. \"Trial and terror,\" as the old hunters say.";
inline constexpr char16_t ShoulderTouch[] =
    u"Tap B at your right shoulder or Y at your left to switch that hand's weapon. Hold the same "
    u"button there to go unarmed. Tap again at the shoulder to draw your weapon back.";
inline constexpr char16_t ShoulderSense[] =
    u"Tap Circle at your right shoulder or Triangle at your left to switch that hand's weapon. "
    u"Hold the same button there to go unarmed. Tap again at the shoulder to draw your weapon back.";
inline constexpr char16_t ShoulderIndex[] =
    u"Bring either hand to its shoulder and tap B to switch weapons. Hold B there to go unarmed. "
    u"Tap again at the shoulder to draw your weapon back.";
inline constexpr char16_t ShoulderFrame[] =
    u"Tap B at your right shoulder or D-pad up at your left to switch that hand's weapon. "
    u"Hold the same button there to go unarmed. Tap again at the shoulder to draw your weapon back.";
inline constexpr char16_t Arsenal[] =
    u"Before leaving a lamp, equip a second weapon in a spare slot. A long reach serves you "
    u"in the street. In a narrow doorway, you may be glad of a shorter blade.";
inline constexpr char16_t VialBoth[] =
    u"Reach to the pouch on your left hip or across to your right shoulder. Squeeze your left grip to draw a Blood Vial.";
inline constexpr char16_t VialPouch[] =
    u"Reach to the pouch on your left hip and squeeze your left grip to draw a Blood Vial.";
inline constexpr char16_t VialShoulder[] =
    u"Reach across to your right shoulder and squeeze your left grip to draw a Blood Vial.";
inline constexpr char16_t VialBothMirror[] =
    u"Reach to the pouch on your right hip or across to your left shoulder. Squeeze your right grip to draw a Blood Vial.";
inline constexpr char16_t VialPouchMirror[] =
    u"Reach to the pouch on your right hip and squeeze your right grip to draw a Blood Vial.";
inline constexpr char16_t VialShoulderMirror[] =
    u"Reach across to your left shoulder and squeeze your right grip to draw a Blood Vial.";
inline constexpr char16_t Inject[] =
    u"Jab the vial into your other arm or your body to heal. Release your grip to put an unused vial away.";
inline constexpr char16_t VialLore[] =
    u"A Blood Vial restores health. Find room to use one before your foe closes in.";
inline constexpr char16_t Thrust[] =
    u"Fire as a foe commits to a swing. When it staggers, step close and point your weapon at "
    u"its chest. Drive the point straight forward, as though thrusting a spear.";
inline constexpr char16_t Pull[] =
    u"When your hand catches, draw it sharply back to finish the attack.";
inline constexpr char16_t Parry[] =
    u"A firearm can do more than wound. Time a shot to interrupt an enemy's swing, then "
    u"close the distance while it staggers. The opening lasts only a moment.";
inline constexpr char16_t LockOn[] =
    u"On the standard layout, tap the turn stick (R3) to lock on to a formidable boss. "
    u"Circle just beyond its reach and watch for an opening.";

// Scaleform receives one null-terminated UTF-16 string. Compose paragraph pairs at compile time
// so the guest can retain a pointer through fades and refreshes without a lifetime contract.
inline constexpr char16_t Paragraph[] = u"\n\n";
inline constexpr char16_t Space[] = u" ";
template <auto& A, auto& B, auto& Separator = Paragraph>
inline constexpr auto Joined = [] {
    std::array<char16_t, std::size(A) + std::size(B) + std::size(Separator) - 2> text{};
    auto out = std::copy_n(std::begin(A), std::size(A) - 1, text.begin());
    out = std::copy_n(std::begin(Separator), std::size(Separator) - 1, out);
    std::copy_n(std::begin(B), std::size(B), out);
    return text;
}();

} // namespace Detail

constexpr Tip Text(Page page, Controls c, ControlsView::Family buttons, bool mirror) {
    using namespace Detail;
    using F = ControlsView::Family;
    switch (page) {
    case Page::Switching: {
        const char16_t* body = Arsenal;
        if (c.shoulder) {
            switch (buttons) {
            case F::Sense: body = ShoulderSense; break;
            case F::Index: body = ShoulderIndex; break;
            case F::Frame: body = ShoulderFrame; break;
            case F::Touch: body = ShoulderTouch; break;
            default: break;
            }
        }
        return {u"Switching Weapons", body};
    }
    case Page::Vials: {
        const char16_t* body = VialLore;
        if (c.vial_pouch && c.vial_shoulder)
            body = mirror ? Joined<VialBothMirror, Inject>.data() : Joined<VialBoth, Inject>.data();
        else if (c.vial_pouch)
            body = mirror ? Joined<VialPouchMirror, Inject>.data() : Joined<VialPouch, Inject>.data();
        else if (c.vial_shoulder)
            body = mirror ? Joined<VialShoulderMirror, Inject>.data() : Joined<VialShoulder, Inject>.data();
        return {u"Blood Vials", body};
    }
    case Page::Visceral:
        return {u"The Visceral Attack", !c.thrust ? Parry : c.pull ? Joined<Thrust, Pull, Space>.data() : Thrust};
    case Page::TwoHand: {
        const char16_t* body = u"A long haft gives a hunter room for a second hand. "
                               u"Some transformed weapons were made for just such a grip.";
        if (c.motion && c.shared_grip) body = c.trigger_attach ? GripTrigger : Grip;
        return {u"Two-Handing", body};
    }
    case Page::Tricks:
        return {u"Trick Weapons", Trick};
    case Page::BossLock:
        return {u"Locking On", LockOn};
    case Page::Original:
        return {};
    }
    return {};
}

class Rotation {
public:
    explicit Rotation(std::uint32_t seed) : random_{seed} {}

    Page Next() {
        if (opening_pages_left_) {
            --opening_pages_left_;
        } else if (std::uniform_int_distribution<int>{0, 2}(random_) != 0) {
            return Page::Original;
        }
        if (next_ == deck_.size()) {
            std::shuffle(deck_.begin(), deck_.end(), random_);
            if (deck_.front() == last_) {
                std::swap(deck_.front(), deck_[1]);
            }
            next_ = 0;
        }
        last_ = deck_[next_++];
        return last_;
    }

private:
    std::minstd_rand random_;
    std::array<Page, 6> deck_{Page::Switching, Page::Vials, Page::Visceral,
                              Page::TwoHand, Page::Tricks, Page::BossLock};
    std::uint8_t next_{static_cast<std::uint8_t>(deck_.size())};
    std::uint8_t opening_pages_left_{3};
    Page last_{Page::Original};
};

} // namespace VR::LoadingTips
