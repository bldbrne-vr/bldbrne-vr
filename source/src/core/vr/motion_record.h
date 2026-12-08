// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

// The player's motion, recorded for a session (the user, 2026-12-03: "make a build that will log
// my swings and arm movements, so that we test actually both the rifle spear, and church pick, and
// also the differentiation between lights and heavies and how stamina and attack slots get used.
// And also log my swings so we can have a webgl demo playback of them too!").
//
// Off unless VR_MOTION_REC names a file: then every XR frame of gameplay writes one CSV row (the
// presenter's frame thread, UpdateGameplay): the head and both controllers in the runtime's LOCAL
// space, the triggers and grips, where that space sits in the game's world (the body's anchor:
// the eye's world position, the tracking point it was taken at, the yaw and the world's scale),
// the two hands' weapons, the right swing window (its serial is the "#N" of the game's "VR melee:
// #N ..." lines: light / heavy / charged, stamina before and after, the attack slot) and the
// Church Pick's anchor. Every RowsPerMark rows it logs a line with the row and the steady clock, so
// the log's events can be placed between rows. At most MaxRows rows (about 74 minutes at 90 Hz).
// Normal play and release builds without the variable pay one load of a static bool a frame.

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace VR::MotionRecord {

inline constexpr std::uint32_t MaxRows = 400'000;
inline constexpr std::uint32_t RowsPerMark = 450; // 5 s at 90 Hz

struct Pose {
    bool ok{false};
    float p[3]{};
    float q[4]{0.0f, 0.0f, 0.0f, 1.0f}; // x, y, z, w
};

struct Row {
    std::int64_t steady_ns{0};
    std::int64_t xr_time{0};
    Pose head, left, right;
    float trigger_l{0.0f}, trigger_r{0.0f}, grip_l{0.0f}, grip_r{0.0f};
    float move_x{0.0f}, move_y{0.0f}; // the move stick
    // The anchor (VR::Body::Anchor): world = eye_world + rotate(base_yaw)(p - head_k) * scale.
    bool anchor_ok{false};
    float eye_world[3]{};
    float head_k[3]{};
    float base_yaw{0.0f};
    float world_scale{1.0f};
    std::int32_t weapon_r{-1}, weapon_l{-1}; // the hands' weapon families (bb_weapons.h)
    // The right swing window (Combat::MeleeWindow).
    std::uint32_t swing{0};
    std::int32_t swing_kind{-1}; // VR::Melee::MoveKind, -1 none yet
    bool swing_open{false};
    float tip_speed{0.0f};
    bool pick_anchored{false};
};

class Recorder {
public:
    static Recorder& Get() {
        static Recorder r;
        return r;
    }
    [[nodiscard]] bool On() const {
        return file_ != nullptr && rows_ < MaxRows;
    }
    // Returns the row's number when this row is a mark (every RowsPerMark), else -1.
    std::int64_t Write(const Row& r) {
        if (!On()) {
            return -1;
        }
        const auto pose = [&](const Pose& p) {
            std::fprintf(file_, ",%d,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f", p.ok ? 1 : 0, p.p[0],
                         p.p[1], p.p[2], p.q[0], p.q[1], p.q[2], p.q[3]);
        };
        std::fprintf(file_, "%lld,%lld", static_cast<long long>(r.steady_ns),
                     static_cast<long long>(r.xr_time));
        pose(r.head);
        pose(r.left);
        pose(r.right);
        std::fprintf(file_,
                     ",%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.5f,%.4f,%d,"
                     "%d,%u,%d,%d,%.2f,%d\n",
                     r.trigger_l, r.trigger_r, r.grip_l, r.grip_r, r.move_x, r.move_y,
                     r.anchor_ok ? 1 : 0, r.eye_world[0], r.eye_world[1], r.eye_world[2],
                     r.head_k[0], r.head_k[1], r.head_k[2], r.base_yaw, r.world_scale, r.weapon_r,
                     r.weapon_l, r.swing, r.swing_kind, r.swing_open ? 1 : 0, r.tip_speed,
                     r.pick_anchored ? 1 : 0);
        const std::uint32_t row = rows_++;
        // On disk every mark (5 s): the game ends by TerminateProcess, which flushes nothing (the
        // first headset session kept only its first 1 MB buffer, 34 s of 2 minutes).
        if (row % RowsPerMark == 0 || rows_ == MaxRows) {
            std::fflush(file_);
        }
        return row % RowsPerMark == 0 ? static_cast<std::int64_t>(row) : -1;
    }
    [[nodiscard]] const char* Path() const {
        return path_;
    }

private:
    Recorder() {
        path_ = std::getenv("VR_MOTION_REC");
        if (path_ == nullptr || *path_ == '\0') {
            path_ = nullptr;
            return;
        }
        file_ = std::fopen(path_, "w");
        if (file_ == nullptr) {
            return;
        }
        std::setvbuf(file_, nullptr, _IOFBF, 1 << 18);
        std::fputs("steady_ns,xr_time", file_);
        for (const char* who : {"head", "left", "right"}) {
            std::fprintf(file_, ",%s_ok,%s_px,%s_py,%s_pz,%s_qx,%s_qy,%s_qz,%s_qw", who, who, who,
                         who, who, who, who, who);
        }
        std::fputs(",trigger_l,trigger_r,grip_l,grip_r,move_x,move_y,anchor_ok,eye_wx,eye_wy,"
                   "eye_wz,head_kx,head_ky,head_kz,base_yaw,world_scale,weapon_r,weapon_l,swing,"
                   "swing_kind,swing_open,tip_speed,pick_anchored\n",
                   file_);
    }
    ~Recorder() {
        if (file_ != nullptr) {
            std::fclose(file_);
        }
    }
    const char* path_{nullptr};
    std::FILE* file_{nullptr};
    std::uint32_t rows_{0};
};

} // namespace VR::MotionRecord
