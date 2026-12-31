// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <cstdint>
#include <mutex>

namespace Vulkan {
enum class VrUpscaleMode : std::uint8_t { NoSample, WholeEye, Foveated };
enum class VrResetCause : std::uint8_t { Other, Provider, Gap, Scale, Effect, Cut };

struct VrTemporalSample {
    VrUpscaleMode mode{};
    bool reset{};
    VrResetCause cause{};
    std::uint8_t focus_percent{}; // actual crop width relative to the input, 0 for whole-eye
    std::uint8_t render_percent{100}; // fraction of the configured render size, before upscaling
};

inline const char* VrFocusSetting(int level) noexcept {
    switch (level) {
    case 0: return "Off";
    case 1: return "Quality";
    case 2: return "Medium";
    case 3: return "Performance";
    default: return "Unknown";
    }
}

// Owned by the flip producer. Start only after a reconstructed pair has actually
// been recorded for XR. Loading a provider can take dozens of frames.
struct VrSourceStats {
    static constexpr unsigned ReportAt = 8;
    std::uint64_t upscaled{}, fallback{}, run{}, longest{}, unused{}, incomplete{};
    std::uint64_t held_menu{}, held_other{}, menu_fallback{}, unconfirmed{};
    const char* reason = "none";
    const char* last_incomplete = "none";

    VrUpscaleMode last_mode{};
    std::uint64_t focus_switches{}, gameplay_pairs{}, history_resets{};

    std::uint64_t preset_switches{}, scale_changes{};
    std::uint64_t provider{}, gap{}, scale{}, effect{}, cut{}, other{};
    unsigned focus_percent{}, render_percent{}, min_percent{100};
    int requested_focus{};
    unsigned flips{};
    bool snapshot_pending{true};

    // A short burst can reach the warning threshold and stop before the next
    // periodic snapshot. Request one extra copy at each counter's first crossing.
    void CountChange(std::uint64_t& count) noexcept {
        if (++count == ReportAt) snapshot_pending = true;
    }

    // First usable pair, every 30 eligible flips, and threshold crossings.
    // Extra copies don't shift the periodic cadence.
    bool SnapshotDue(bool fallback_report) noexcept {
        if (!gameplay_pairs && !upscaled) return false;
        if (++flips == 30) {
            flips = 0;
            snapshot_pending = true;
        }
        return snapshot_pending || fallback_report;
    }

    const char* LastModeName() const noexcept {
        switch (last_mode) {
        case VrUpscaleMode::WholeEye: return "whole-eye";
        case VrUpscaleMode::Foveated: return "foveated";
        default: return "no-sample";
        }
    }

    // Count successful provider pairs separately from presentation. A UI fallback
    // can discard a frame after the provider has already updated its history.
    void NoteProvider(VrTemporalSample sample, bool gameplay) noexcept {
        if (sample.mode == VrUpscaleMode::NoSample) return;
        if (sample.mode != last_mode) {
            if (last_mode != VrUpscaleMode::NoSample) CountChange(focus_switches);
            last_mode = sample.mode;
        } else if (sample.mode == VrUpscaleMode::Foveated && focus_percent != sample.focus_percent) {
            CountChange(preset_switches);
        }
        focus_percent = sample.focus_percent;
        if (!gameplay) return;
        if (gameplay_pairs && render_percent != sample.render_percent) CountChange(scale_changes);
        render_percent = sample.render_percent;
        if (render_percent < min_percent) min_percent = render_percent;

        // Count one primary cause per successful gameplay pair after the baseline.
        if (++gameplay_pairs == 1 || !sample.reset) return;
        CountChange(history_resets);
        switch (sample.cause) {
        case VrResetCause::Provider: ++provider; break;
        case VrResetCause::Gap: ++gap; break;
        case VrResetCause::Scale: ++scale; break;
        case VrResetCause::Effect: ++effect; break;
        case VrResetCause::Cut: ++cut; break;
        default: ++other; break;
        }
    }

    // Count independently of the settings poll. A mode that alternates
    // every frame can look identical at every single poll.
    bool RepeatedChanges() const noexcept {
        return fallback >= ReportAt || focus_switches >= ReportAt || preset_switches >= ReportAt ||
               history_resets >= ReportAt || scale_changes >= ReportAt;
    }

    // Ui is the rasterizer's current flip, before VrEndFrame clears it. All refusal
    // strings are literals. Never keep a reference to the frame or its images.
    template <class Ui>
    bool Observe(bool held, bool recorded, bool menu, bool layer, const Ui& ui) noexcept {
        const bool reconstructed = layer && ui.s1_captured;
        if (held || !recorded || menu) {
            run = 0;
            if (upscaled) {
                if (held) {
                    if (menu) ++held_menu;
                    else ++held_other;
                } else if (!recorded) {
                    ++unconfirmed;
                } else if (!reconstructed) {
                    ++menu_fallback;
                }
            }
            return false;
        }
        if (reconstructed) {
            ++upscaled;
            run = 0;
            return false;
        }
        if (!upscaled) return false;
        if (++run > longest) longest = run;
        unused += ui.s1_resolved;
        if (ui.incomplete) {
            ++incomplete;
            last_incomplete = ui.refused ? ui.refused : "unknown";
            reason = last_incomplete;
        } else if (ui.refused) {
            reason = ui.refused;
        } else if (!ui.marker) {
            reason = "no-marker";
        } else if (!ui.armed) {
            reason = "not-armed";
        } else if (!ui.s1_resolved) {
            reason = "no-reconstruction";
        } else {
            reason = ui.s1_captured ? "layer-not-used" : "scene-mismatch";
        }
        return ++fallback == ReportAt;
    }
};

// Periodic, best-effort snapshot. The render thread never waits and
// never formats or writes these summaries. No renderer resources cross threads.
class VrSourceReports {
public:
    void Publish(VrSourceStats& stats) noexcept {
        std::unique_lock lock{mutex, std::try_to_lock};
        // Only the producer touches stats. Retry on the next flip if a reader
        // is copying the previous report, even when this was a one-off warning.
        stats.snapshot_pending = !lock;
        if (lock) latest = stats;
    }

    // One threshold report on the play-time worker and one on normal close.
    // Always release the lock before formatting or doing file I/O.
    bool Take(bool closing, VrSourceStats& out) {
        std::lock_guard lock{mutex};
        if (closed) return false;
        closed = closing;
        if (!latest.gameplay_pairs && !latest.upscaled) return false;
        if (!closing && (reported || !latest.RepeatedChanges())) return false;
        reported = true;
        out = latest;
        return true;
    }

private:
    std::mutex mutex;
    VrSourceStats latest;
    bool reported{}, closed{};
};

void FlushVrSourceReport(bool closing) noexcept;
} // namespace Vulkan
