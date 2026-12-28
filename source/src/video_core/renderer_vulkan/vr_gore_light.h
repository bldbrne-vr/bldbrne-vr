// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

// The light a severed piece stands in (vr_gore_scene.h). The game gives every character one light
// set, by where it stands: the ambient light from each side, the surroundings' brightness, and the
// number its lamps, moon and sky light go by. A piece keeps the set its body had at the cut.
//
// Only the number changes: it is a row of a table the game fills anew every frame, in another
// order. What became of last frame's number is told by any character that had it and stands still
// (one that walks may have walked into another light): the hunter as a rule, whose hands are the
// frame's first draws. Then no other draw is looked at (Settled). Until
// 2026-12-27 last frame's number was used as it was: a villager's pale arm had another place's
// lamps in 434 frames of 887. Pure (unit tests).
namespace Vulkan::GoreLight {

// A character's model constants, as its G-buffer draw reads them (26 rows of 4, 416 bytes): rows
// 0-2 its place in the world [R | t], then of its light set 6.x the number, 8 the surroundings,
// 9-11 the ambient light (a colour a row: x, y, z along the normal, w constant), 12.x.
constexpr std::size_t ConstantBytes = 416;
constexpr std::size_t ConstantFloats = 13 * 4;

struct Set {
    std::array<float, 16> rows{}; // rows 9, 10, 11 and 8 (vr_gore.vert's Piece::light)
    float number{0.0f};
    float row12{0.0f};
};
struct Source {
    std::array<float, 3> at{};
    Set set{};
};

// From a character's constants; false: not a place and a light set (another layout).
inline bool Read(const float* c, Source& out) {
    for (std::size_t i = 0; i < ConstantFloats; ++i) {
        if (i != 24 && !std::isfinite(c[i])) { // (6.x is an integer's bits)
            return false;
        }
    }
    for (std::size_t row = 0; row < 3; ++row) {
        const float n = c[row * 4] * c[row * 4] + c[row * 4 + 1] * c[row * 4 + 1] +
                        c[row * 4 + 2] * c[row * 4 + 2];
        if (!(n > 0.04f && n < 25.0f)) {
            return false;
        }
    }
    std::uint32_t number{};
    std::memcpy(&number, c + 24, sizeof(number));
    if (number > 255) {
        return false;
    }
    out.at = {c[3], c[7], c[11]};
    std::copy_n(c + 36, 12, out.set.rows.begin());
    std::copy_n(c + 32, 4, out.set.rows.begin() + 12);
    out.set.number = static_cast<float>(number);
    out.set.row12 = c[48];
    return true;
}

class Sources {
public:
    using Place = std::array<float, 3>;
    static constexpr std::size_t Max = 48;
    static constexpr std::size_t Pieces = 32;
    static constexpr float BodyM = 0.5f; // a body at its cut, from where its character stands
    static constexpr float StepM = 0.6f; // the same character a frame later, walking
    // ... standing: the hunter breathes (0.1 to 0.5 mm a frame); a walk is 17 mm at 90 a second.
    static constexpr float StillM = 0.005f;

    void EndFrame() {
        for (Piece& p : pieces_) { // (those out of view too, while their number can be told)
            if (p.numbered + 1 == frame_) {
                (void)Renumber(p, true);
            }
        }
        whole_ = !Settled();
        ready_count_ = count_;
        count_ = 0;
        unsure_ = waiting_ = false;
        stood_.fill(-1);
        walked_.fill(-1);
        ++frame_;
    }
    // A character drawn; false: noted before (its parts' draws all say the same).
    bool Note(const Source& s) {
        auto& drawn = sources_[frame_ & 1u];
        for (std::size_t i = 0; i < count_; ++i) {
            if (drawn[i].at == s.at) {
                return false;
            }
        }
        if (count_ == drawn.size()) {
            return false;
        }
        drawn[count_++] = s;
        if (const Source* was = Nearest(sources_[~frame_ & 1u], ready_count_, s.at, StepM)) {
            const bool still = Distance2(was->at, s.at) < StillM * StillM;
            auto& number = (still ? stood_ : walked_)[Row(was->set)];
            number = number < 0 ? static_cast<std::int16_t>(s.set.number) : number;
        }
        return true;
    }
    [[nodiscard]] std::size_t Count() const {
        return ready_count_;
    }
    // Every piece asked for has its number from one who stood still: he tells the next frame's too,
    // no other draw has to be read.
    [[nodiscard]] bool Settled() const {
        return !unsure_ && !waiting_;
    }
    // Whether it is worth asking (For) yet: every piece of last frame can have its number from one
    // who stands, or no more characters are to come.
    [[nodiscard]] bool Told() const {
        return All() || std::ranges::all_of(pieces_, [this](const Piece& p) {
                   return p.used + 1 != frame_ || stood_[Row(p.set)] >= 0;
               });
    }
    // This frame's set of this piece (its cut's token), standing at `at`, off the character that
    // stands at `body` (not finite: not known). Null: not known yet, ask again after the next
    // character.
    const Set* For(std::uint32_t token, bool stump, const Place& at,
                   const Place& body = {NAN, NAN, NAN}) {
        Piece* piece = nullptr;
        for (Piece& p : pieces_) {
            if (p.used != 0 && p.token == token && p.stump == stump) {
                piece = &p;
                break;
            }
            if (piece == nullptr || p.used < piece->used) {
                piece = &p; // the longest unused
            }
        }
        const auto& drawn = sources_[frame_ & 1u];
        const bool all = All();
        waiting_ = true;
        if (piece->used == 0 || piece->token != token || piece->stump != stump) {
            const Source* own = Nearest(drawn, count_, body, BodyM);
            if (own == nullptr && all && whole_) {
                own = Nearest(drawn, count_, std::isfinite(body[0]) ? body : at, INFINITY);
            }
            if (own == nullptr) {
                return nullptr;
            }
            *piece = {token, stump, frame_, frame_, own->set};
            unsure_ = true; // (new: the whole of this frame is read)
        } else if (piece->numbered != frame_) {
            const bool last = piece->numbered + 1 == frame_;
            if (!(last && Renumber(*piece, false))) {
                if (!all) {
                    return nullptr;
                }
                unsure_ = true;
                if (!(last && Renumber(*piece, true))) {
                    // (None is near a place that is not a number: it keeps its last.)
                    if (const Source* near_by = Nearest(drawn, count_, at, INFINITY)) {
                        piece->set.number = near_by->set.number;
                    }
                    piece->numbered = frame_;
                }
            }
        }
        waiting_ = false;
        piece->used = frame_;
        return &piece->set;
    }

private:
    struct Piece {
        std::uint32_t token{0};
        bool stump{false};
        std::uint64_t used{0};     // the last frame it was asked for (0: never)
        std::uint64_t numbered{0}; // the frame its set's number is of (0: none)
        Set set{};
    };
    // As many drawn as were last frame: who has not told by now will not.
    bool All() const {
        return ready_count_ != 0 && count_ >= ready_count_;
    }
    // Last frame's number to this frame's; false: nobody tells it.
    bool Renumber(Piece& p, bool walked_too) const {
        const std::size_t row = Row(p.set);
        const std::int16_t number = stood_[row] >= 0 || !walked_too ? stood_[row] : walked_[row];
        if (number < 0) {
            return false;
        }
        p.set.number = number;
        p.numbered = frame_;
        return true;
    }
    static std::size_t Row(const Set& s) {
        return static_cast<std::size_t>(std::clamp(s.number, 0.0f, 255.0f));
    }
    static float Distance2(const Place& a, const Place& b) {
        const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
        return x * x + y * y + z * z;
    }
    static const Source* Nearest(const std::array<Source, Max>& of, std::size_t count,
                                 const Place& to, float within) {
        const Source* found = nullptr;
        float best = within * within;
        for (std::size_t i = 0; i < count; ++i) {
            if (const float d2 = Distance2(of[i].at, to); d2 < best) {
                best = d2;
                found = &of[i];
            }
        }
        return found;
    }
    static constexpr std::array<std::int16_t, 256> Nobody = [] {
        std::array<std::int16_t, 256> none{};
        none.fill(-1);
        return none;
    }();

    // This frame's characters and last frame's, by turns (frame_ & 1).
    std::array<std::array<Source, Max>, 2> sources_{};
    std::size_t count_{0}, ready_count_{0};
    std::array<std::int16_t, 256> stood_{Nobody}, walked_{Nobody}; // last number: this frame's
    std::array<Piece, Pieces> pieces_{};
    bool waiting_{false};    // the last piece asked for has to be asked for again this frame
    bool unsure_{false};     // one has a number, but not from one who stood still
    bool whole_{false};      // last frame was read to its end
    std::uint64_t frame_{2}; // (0 and 1: before any)
};

} // namespace Vulkan::GoreLight
