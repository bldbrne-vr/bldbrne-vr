// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once
#include "core.h"
#include <atomic>
#include <functional>

namespace Launcher::Benchmark {
// One policy for search, confirmation and report interpretation. Ratios refer to
// uncapped game throughput, not the headset's presentation rate.
inline constexpr double RequiredReservePercent = 13.8;
inline constexpr double RequiredReserve = 1.0 + RequiredReservePercent / 100.0;
inline constexpr double ExploreReserve = 1.30;
inline constexpr double PredictedReserve = 1.20;
inline constexpr unsigned QuickScanMaxRuns = 8;
inline constexpr int QuickScanWorkSeconds = 175;
inline constexpr int QuickScanBudgetSeconds = 180;
// Adaptive steps in either direction and confirmation may extend the 3-minute budget.
// The runner reserves confirmation time within this hard limit.
inline constexpr int QuickScanHardSeconds = 6 * 60 + 25;
// The scan's look-around (the mock runtime's MOCKXR_HEAD: left and right, dipping down and up)
// and the runtime's GPU timing windows (VR_GPU_TIMING_WINDOW_S) share one period, so every
// window holds one whole sweep and moving the head is not mistaken for drift.
inline constexpr int ScanSweepSeconds = 5;
inline constexpr const wchar_t *ScanHead = L"swing:25,nod:6,nodrate:2,period:5";
// Gameplay every run needs, the same on a slow PC as on a fast one: two warm-up windows, five
// measured windows, and slack for the last line. A run extends past Request::seconds to give a
// late start this much, never past ScanRunMaxSeconds.
inline constexpr unsigned ScanGameplaySeconds = 7 * ScanSweepSeconds + 8;
inline constexpr unsigned ScanRunMaxSeconds = 150;
inline constexpr int LongScanBudgetSeconds = 1800;
inline constexpr int LongScanWorkSeconds = 1785;
inline constexpr int ScanFoveatedUpscale = 2; // Medium
// Automatic searches start at Quality. Only a measured GPU shortfall can trigger Balanced.
inline constexpr int ScanPolicy = 4;
inline constexpr int ScanPreset = 2;
inline constexpr int BalancedPreset = 1;
// And, with room to spare, Light foveation (vr.ini foveation=3: a wider sharp centre) in place of
// a stronger level of the player's. Never over their Off. Its GPU cost, assumed until measured:
inline constexpr int LightFoveation = 3;
inline constexpr double LightFoveationCost = 1.10;
// Above the headset's own size only with a lot of room (2026-12-27, the user: "+10% ... if there's
// tons of headroom"): when ExploreReserve is still expected to be left there.
inline constexpr int ScanMaxOutput = 110;
inline bool CanStartLongPairs(double elapsed, double estimated_run, unsigned pairs = 1) {
    return elapsed >= 0 && estimated_run > 0 && pairs > 0 &&
           elapsed + 2 * estimated_run * pairs * 1.1 < LongScanWorkSeconds;
}
enum class LongScanPriority { Normal, TrySimplified, CheckFloor };
inline LongScanPriority LongScanOrder(double elapsed, double estimated_run) {
    // The full 100% to 50% descent can take six pairs. Leave the last two
    // for confirming the floor, including retries after an invalid sample.
    if (!CanStartLongPairs(elapsed, estimated_run, 3)) return LongScanPriority::CheckFloor;
    if (!CanStartLongPairs(elapsed, estimated_run, 7)) return LongScanPriority::TrySimplified;
    return LongScanPriority::Normal;
}
struct Headset {
    std::string name;
    std::array<unsigned, 2> width{}, height{};
    unsigned max_width{}, max_height{};
    float refresh_hz{}; // Zero when the runtime cannot report its active rate.
#ifdef _WIN32
    SystemInfo adapter{}; // OpenXR's selection, independent of the desktop estimate.
    bool discrete_available{};
#endif
};
// A new scan can follow a rate change. Applying an existing scan still checks its measured rate.
const char *RescanError(const Headset &previous, const Headset &current);
bool MatchesScanResolution(const Json &hardware, const Headset &current);
// Allow runtime rounding, or the fallback only when both probes lacked a rate.
constexpr bool MatchesScanRate(float measured, float current) {
    if (measured == 0 || current == 0)
        return measured == current;
    return measured >= MinGameRefreshHz && measured <= MaxGameRefreshHz &&
           current >= MinGameRefreshHz && current <= MaxGameRefreshHz &&
           current > measured - .5f && current < measured + .5f;
}
struct Candidate {
    std::string id, label;
    StereoPreset stereo = StereoPreset::Native;
    GraphicsFields graphics = DefaultGraphics;
    std::string model = "builtin";
    int quality = 0; // Conservative ordering, not a measured image-quality score.
    int upscale_focus = 0; // Old scan reports did not enable foveated upscaling.
    bool light_foveation = false; // Light foveation; else the player's own level.
    bool reduced_effects = false; // Only the optional retry after a low FPS result.
};
struct Sample {
    bool valid = false;
    std::string reason;
    double fps{}, gpu_ms{}, worst_window_gpu_p99{}, background_cores{};
    unsigned windows{};
    double frame_p99{}, frame_p999{}; // Published game-frame intervals, rounded
                                      // to 0.1 ms by runtime.
    unsigned frame_intervals{};
    double peak_device_heap_mib{}, device_heap_budget_mib{}, memory_pressure{};
    unsigned input_width{}, input_height{}, output_width{}, output_height{};
    bool foveation_available{}; // the graphics card has foveated rendering
    std::string warning;
    std::vector<double> frame_times; // Ordered, selected gameplay intervals; raw log is durable source.
};
struct Result {
    Candidate candidate;
    std::vector<Sample> repeats;
    double fps{}, gpu_ms{};
    bool reliable{}, meets_target{}, near_target{}, provisional{};
    int target_hz = 90;
    std::string reason;
    int suggested_hz{}; // Estimate only. Never used as an Apply target.
    bool long_hitch{}; // Grade only. Does not change which configuration wins.
};
struct ValidPeaks {
    double frame_p99{}, memory_mib{};
};
ValidPeaks Peaks(const Result &result);
const char *Stability(const Result &result);
struct PacingStats {
    double slow_frame_fraction{}, slow_time_fraction{}, longest_slow_ms{};
    // Slow stretches over 100 ms. One of up to half a second is a stutter that happens once
    // (another program, a shader's first use) and is forgiven: `stutter`.
    unsigned long_bursts{};
    bool acceptable{}, stutter{};
};
PacingStats EvaluatePacing(const Sample &sample, double target_hz);
std::string ScanInput();
bool ScanActivityObserved(const std::string& log);
int TargetRate(int requested, float headset_hz);
int InitialScale(const SystemInfo &system, const Headset &headset, int target_hz);
Headset ScanHeadset(const fs::path &runtime, const std::atomic_bool* cancel = nullptr);
// Keep crash records beside the measurements before discarding the private profile.
void PreserveScanCrashes(const fs::path& run);
// Retain newest owned, completed reports. Unknown/active directories are never removed.
void PruneScanHistory(const fs::path& root, unsigned keep = 3);
// Validate the declared startup protocol and inspect runtime capability without executing it.
bool UsePresentationStartup(const Json &manifest, const fs::path &runtime);
// The searches' preference order (Candidate::quality), not a measured image-quality score.
int Rank(StereoPreset stereo, int output, int provider, int preset, bool light_foveation = false);
// The upscalers a scan may suggest on this PC, the first the one it starts with: DLSS on NVIDIA,
// then FSR 3.1.5, then FSR 4.
std::vector<int> ScanUpscalers(const SystemInfo &system, bool dlss, bool fsr4, bool fsr31);
std::vector<Candidate> Candidates(const SystemInfo &system, bool dlss, bool fsr4, bool fsr31 = false);
// light_foveation: the player's level is a stronger one (LighterFoveationPossible).
std::optional<Candidate> NextCandidate(const SystemInfo &system, bool dlss, bool fsr4,
                                       const std::vector<Result> &results, int target_hz, bool fsr31 = false, const Headset *headset = nullptr,
                                       bool light_foveation = false, LongScanPriority priority = LongScanPriority::Normal);
// Keep room for the Balanced trial, a cheaper fallback and confirmation.
// Above the native floor also reserve a run to try Simplified Rendering.
inline unsigned BalancedRunsNeeded(const Candidate& c) {
    return c.stereo == StereoPreset::Native && c.graphics[1] > -50 ? 4u : 3u;
}
inline bool CanTryBalanced(double elapsed, double estimated_run, const std::vector<Result>& results) {
    return !results.empty() && elapsed >= 0 && estimated_run > 0 &&
           elapsed + BalancedRunsNeeded(results.back().candidate) * estimated_run * 1.1 < QuickScanHardSeconds;
}
// Quick screening never grants recommendation eligibility; confirmation uses Summarize.
std::optional<Candidate> NextQuickCandidate(const SystemInfo &system, bool dlss, bool fsr4,
                                          const std::vector<Result> &results, int target_hz,
                                          bool allow_balanced = true, bool fsr31 = false, const Headset *headset = nullptr,
                                          bool light_foveation = false);
struct MeasurementRange {
    size_t begin{}, end{};
    unsigned windows{};
};
// The scan's timed windows (each one head sweep): discard two in-game GPU windows, then use five
// to twelve. Older 300-frame windows: discard four, then use four to twelve.
std::optional<MeasurementRange> SelectMeasurementRange(const std::string &log);
Sample Analyze(const std::string &log, const Headset &headset, const Candidate &candidate,
               double background_cores);
Result Summarize(const Candidate &candidate, const std::vector<Sample> &repeats, int target_hz);
std::optional<size_t> Recommend(const std::vector<Result> &results, bool provisional = false);
Json ToJson(const Result &result);
// Caller verifies report/runtime/headset freshness and that gameplay is stopped.
// Persist only the measured graphics choice; return the new profile after both writes succeed.
Profile ApplySettings(const Paths &paths, const Profile &profile, const Candidate &candidate,
                      int target_hz, const std::string &expected_ini);
// The vr.ini lines ApplySettings writes for a candidate (its upscaler, preset and output scale,
// Foveated upscale, Light foveation, the frame-rate cap; no other picture setting,
// PictureSettings), and the
// profile it saves (the candidate's stereo, its target as a fixed frame-rate cap).
std::vector<VR::Ini::Edit> SettingEdits(const Candidate &candidate, int target_hz);
Profile AppliedProfile(Profile profile, const Candidate &candidate, int target_hz);
// Whether the saved settings already do what ApplySettings would set (a line vr.ini lacks counts
// as the game's default): Apply would change nothing, so the scan window shows the suggestion as
// in use (2026-11-25, the user: after Apply the window only asked to apply again).
bool SettingsInUse(const Profile &profile, const std::string &ini, const Candidate &candidate,
                   int target_hz);
// The settings Apply sets, named as the launcher names them ("Foveated upscale", "Medium"), each
// with its value in `before` and `before_ini` when that differs (empty: the same).
struct AppliedSetting {
    std::string name, value, before;
};
std::vector<AppliedSetting> AppliedSettings(const Profile &before, const std::string &before_ini,
                                            const Candidate &candidate, int target_hz);
std::string UncapPatch(const std::string &xml);
std::string FileHash(const fs::path &path);
// Only explicit, hash-verified savedata files are copied. No user's live home
// is read. They go into `save_folder` (SaveDataFolder: the folder the selected game reads,
// whichever title id the fixture was made under).
void CopyFixture(const fs::path &package, const fs::path &destination,
                 const std::string &save_folder = "CUSA00207");
struct Request {
    Profile profile;
    Paths paths;
    fs::path package;
    Headset headset;
    SystemInfo system;
    int target_hz = 0; // Auto: active headset rate, otherwise 90.
    unsigned seconds = 150;
    bool adaptive = true;
    bool quick = true; // Bounded screening plus confirmation; thorough research is opt-in.
    unsigned display_hz = 0; // Auto: target rate. Research overrides do not cap game rendering.
    std::vector<std::string> candidate_ids; // Optional explicit subset for automated validation.
    bool reduced_effects = false;
};
// The player's own picture settings, the vr.ini lines that hold them (a line the file lacks is the
// game's default, for this card where it goes by the card): every key of the Picture tab's rows (anti-
// aliasing, distant detail, color, foveation, shadows, the new graphics, the film look), of the
// launcher's Graphics rows but the scan's own (Foveated upscale, Dynamic Resolution), and the ones
// without a row (the lamps' glow, the moon glow's steps, DIBR's eye TAA). A scan measures with them (2026-11-25, the user: "for smaller settings like shadows, ao, etc -
// we should use what the launcher already has. Only for resolution and choice of upscaler we should
// let the scan set it"): it picks the stereo, the upscaler, the output scale and Foveated
// upscale, for the picture the player plays, and may lower their foveation to Light (2026-12-27).
using PictureLines = std::vector<std::pair<std::string, std::string>>;
PictureLines PictureSettings(const std::string &ini);
// The player's picture with just the overrides being tested in this run.
PictureLines CandidatePicture(PictureLines picture, const Candidate &candidate);
// Whether the player's foveation (vr.ini) is stronger than Light: Auto, On or Performance.
bool LighterFoveationPossible(const std::string &ini);
// Used by the report UI and the Linux launcher's last check before writing settings.
bool SameScanPicture(PictureLines measured, PictureLines current, bool suggested_light,
                     bool reduced_effects = false);
// A private VR launch. Keep the renderer defaults, only removing the limits that would
// conceal a candidate's cost. Never use the scan's timing settings when applying a result.
Profile ScanProfile(Profile profile);
bool ScanFrameHooks(const std::string &ini);
std::string ScanIni(const std::string &launch_ini, const PictureLines &picture, bool frame_hooks,
                    const std::string &graphics, int focus, int display_hz);
struct Report {
    int target_hz = 90;
    float detected_hz{}; // Live headset rate, independent of a manual FPS target.
    PictureLines picture; // original settings before candidate overrides
    NativeViews native_views = NativeViews::Auto;
    bool frame_hooks = true, intel_sfx_workaround = true;
    fs::path folder;
    std::vector<Result> results;
    std::optional<size_t> recommended;
    std::optional<size_t> provisional;
    bool cancelled{}, time_limited{};
    double elapsed_seconds{};
    std::string error;
    uint64_t lighting_vram{}; // zero when VR_BASE_LIGHTING forces the base card tier
};
bool OfferReducedEffects(const Report &report);
// Null when the measured inputs still match. Apply-owned settings are deliberately excluded.
const char *ScanMismatch(const Report &report, const Profile &profile, const std::string &ini);
using Progress = std::function<void(const std::string &)>;
Report Run(const Request &request, std::atomic_bool &cancel, const Progress &progress);
} // namespace Launcher::Benchmark
