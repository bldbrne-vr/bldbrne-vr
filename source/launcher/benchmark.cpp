// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#include "benchmark.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <numeric>
#include <pugixml.hpp>
#include <regex>
#include <sstream>

namespace Launcher::Benchmark {
// The searches' preference order, not a measured image-quality score. Output size first; one
// upscaler preset step (about a quarter fewer pixels rendered) weighs as much as 10 points of
// output, so Quality at 90% outranks Performance at 100% and native 100% outranks Balanced;
// DLSS, then FSR 3.1.5, then FSR 4; native stereo over DIBR.
// Light foveation counts for less than any step of output.
int Rank(StereoPreset stereo, int output, int provider, int preset, bool light_foveation) {
    return output * 10 + (stereo == StereoPreset::Native ? 100 : -100) +
           (provider ? (preset - 2) * 100 + 20 + (provider == 1 ? 10 : provider == 3 ? 0 : -40)
                     : 0) +
           (light_foveation ? 5 : 0);
}
std::vector<int> ScanUpscalers(const SystemInfo &system, bool dlss, bool fsr4, bool fsr31) {
    std::vector<int> out;
    if (dlss && system.nvidia)
        out.push_back(1);
    if (fsr31)
        out.push_back(3);
    if (fsr4)
        out.push_back(2);
    return out;
}
// One measured configuration. The ID includes the preset so repeats never mix.
static Candidate ScanCandidate(StereoPreset stereo, int output, int provider, bool light = false,
                               int preset = ScanPreset) {
    const bool native = stereo == StereoPreset::Native;
    const std::string size = std::to_string(output);
    const std::string name = provider == 1 ? "DLSS" : provider == 3 ? "FSR 3.1.5" : "FSR 4";
    Candidate c;
    c.stereo = stereo;
    c.graphics[1] = output - 100;
    c.graphics[2] = provider;
    c.graphics[3] = c.graphics[4] = preset;
    c.model = provider == 1 ? PresetDlssModel(preset) : "builtin";
    c.id = (provider ? (native ? "upscale-" : "dibr-") + std::to_string(provider) + "-" +
                           std::to_string(preset) + "-"
                     : std::string(native ? "base-native-" : "base-dibr-")) +
           size + (light ? "-light" : "");
    c.label = (provider ? (native ? "" : StereoLabel(stereo) + std::string(", ")) + name + " " + PresetName(preset)
                        : std::string(StereoLabel(stereo))) +
              ", " + size + "% output" + (light ? ", Light foveation" : "");
    c.light_foveation = light;
    c.quality = Rank(stereo, output, provider, preset, light); // preference, not measured quality
    return c;
}
// The slowest valid run speaks for a configuration.
static const Sample *SlowestRun(const Result &r) {
    const Sample *slowest = nullptr;
    for (const auto &s : r.repeats)
        if (s.valid && (!slowest || s.fps < slowest->fps))
            slowest = &s;
    return slowest;
}
// How many times the pixels a passing choice has room for, PredictedReserve kept. A frame rate the
// graphics card does not set (it idles part of each frame) says nothing about its room: more
// pixels are free there until its own time runs out. (An RTX 5080 at its limit is busy for 95%.)
static bool GpuSetsRate(double fps, double gpu_ms) { return gpu_ms >= 1000.0 / std::max(1.0, fps) * .75; }
static int ActivePreset(const Candidate& c) {
    const auto& g = c.graphics;
    return g[2] ? g[g[2] == 1 ? 3 : 4] : ScanPreset;
}

// A smaller input can save a near miss without shrinking the output. Try once per
// stereo mode, only if GPU time itself exceeded the budget and VRAM is comfortable.
static std::optional<Candidate> BalancedTrial(const Result& r, int target,
                                              const std::vector<Result>& results) {
    const auto& c = r.candidate;
    // Stay within 5% of the target while a cheaper Quality step is available.
    // At minimum output, allow the full 8% tolerance before changing stereo.
    const double minimum = target * (c.graphics[1] == -50 ? .92 : .95);
    if (!(r.reliable || r.provisional) || r.meets_target || !c.graphics[2] ||
        c.graphics[1] > 0 || c.light_foveation || ActivePreset(c) != ScanPreset ||
        r.fps < minimum || r.gpu_ms > 1000.0 / minimum || !GpuSetsRate(r.fps, r.gpu_ms) ||
        r.gpu_ms <= 1000.0 / (target * RequiredReserve))
        return std::nullopt;
    for (const auto& sample : r.repeats)
        if (sample.valid && sample.memory_pressure >= .85) return std::nullopt;
    for (const auto& other : results) {
        const auto& prior = other.candidate;
        if (prior.stereo != c.stereo) continue;
        if (ActivePreset(prior) == BalancedPreset) return std::nullopt;
        // A previous larger output was just as fast. Fewer input pixels
        // are unlikely to help, even when GPU utilisation looks high.
        if (prior.graphics[2] == c.graphics[2] && prior.graphics[1] > c.graphics[1] &&
            other.fps >= r.fps * .95)
            return std::nullopt;
    }
    return ScanCandidate(c.stereo, 100 + c.graphics[1], c.graphics[2], false, BalancedPreset);
}

static double PixelRoom(double fps, double gpu_ms, int target) {
    const double gpu = 1000.0 / (target * PredictedReserve * std::max(.1, gpu_ms));
    return GpuSetsRate(fps, gpu_ms) ? std::min(fps / (target * PredictedReserve), gpu) : gpu;
}
// A passing choice with enough room left to try it with Light foveation as well.
static bool RoomForLight(const Result &r, int target) {
    const auto *s = SlowestRun(r);
    return s && s->foveation_available && !r.candidate.light_foveation && r.meets_target &&
           (s->fps >= target * PredictedReserve || !GpuSetsRate(s->fps, s->gpu_ms)) &&
           s->gpu_ms * LightFoveationCost <= 1000.0 / (target * PredictedReserve);
}
PacingStats EvaluatePacing(const Sample &sample, double target_hz) {
    PacingStats out;
    if (!std::isfinite(target_hz) || target_hz <= 0)
        return out;
    const double budget = 1000.0 / target_hz;
    if (sample.frame_times.empty()) {
        // Compatibility for synthetic/legacy samples without ordered intervals.
        out.acceptable = sample.frame_p99 > 0 && sample.frame_p99 <= budget;
        return out;
    }
    constexpr double long_burst_ms = 100, stutter_ms = 500;
    double total = 0, slow_time = 0, run = 0, stutter_time = 0;
    size_t slow = 0, run_frames = 0, stutter_frames = 0;
    const auto end_run = [&] {
        if (run > long_burst_ms) {
            ++out.long_bursts;
            stutter_time = run;
            stutter_frames = run_frames;
        }
        run = 0;
        run_frames = 0;
    };
    for (double ms : sample.frame_times) {
        if (!std::isfinite(ms) || ms <= 0)
            return out;
        total += ms;
        if (ms > budget) {
            ++slow;
            ++run_frames;
            slow_time += ms;
            run += ms;
            out.longest_slow_ms = std::max(out.longest_slow_ms, run);
        } else {
            end_run();
        }
    }
    end_run();
    out.slow_frame_fraction = double(slow) / sample.frame_times.size();
    out.slow_time_fraction = slow_time / total;
    // One stutter says nothing about a setting. Judge the run without it.
    out.stutter = out.long_bursts == 1 && stutter_time <= stutter_ms;
    if (out.stutter) {
        slow -= stutter_frames;
        slow_time -= stutter_time;
    }
    // Tolerate brief isolated dips, not recurring misses or a perceptible long burst.
    out.acceptable = double(slow) / sample.frame_times.size() <= .05 && slow_time / total <= .05 &&
                     (!out.long_bursts || out.stutter);
    return out;
}

const char *RescanError(const Headset &previous, const Headset &current) {
    if (current.name != previous.name || current.width != previous.width ||
        current.height != previous.height || current.max_width != previous.max_width ||
        current.max_height != previous.max_height)
        return "Headset or resolution changed. Detect the headset again.";
#ifdef _WIN32
    if (previous.adapter.gpu_uuid != current.adapter.gpu_uuid)
        return "OpenXR graphics card changed. Detect the headset again.";
#endif
    // Preserve the 90 FPS fallback for runtimes that never report a rate. Don't silently
    // use it when a previously readable rate disappears during a refresh change.
    if (current.refresh_hz == 0 && previous.refresh_hz == 0)
        return nullptr;
    if (!(current.refresh_hz >= MinGameRefreshHz && current.refresh_hz <= MaxGameRefreshHz))
        return "Could not confirm the headset refresh rate. Check the connection and retry.";
    return nullptr;
}

int TargetRate(int requested, float headset_hz) {
    return requested                               ? requested
           : headset_hz >= MinGameRefreshHz && headset_hz <= MaxGameRefreshHz ? int(headset_hz + .5f)
                                                   : 90;
}
// Each five-second cycle returns the stick to rest and includes one physical attack.
// Repeat the same work across warm-up and measured windows; every run restores the save.
std::string ScanInput() {
    std::string script;
    for(int i=0;i<24;++i)
        script += "move 0.75 0 0.6\nmove 0.75 0 -0.6\nrswing_fore 2.75 6 0 0\n";
    return script;
}
bool ScanActivityObserved(const std::string& log) {
    const auto range=SelectMeasurementRange(log);
    if(!range) return false;
    const auto measured=log.substr(range->begin,range->end-range->begin);
    const std::regex attack(R"(VR melee: #\d+ [^\r\n]* open \([^\r\n]* ok=1\b)");
    return measured.find("class locomotion")!=std::string::npos &&
        std::distance(std::sregex_iterator(measured.begin(),measured.end(),attack),
                      std::sregex_iterator())>=3;
}
// A conservative search seed, not a prediction of FPS or GPU architecture.
int InitialScale(const SystemInfo &system, const Headset &headset, int target) {
    const double pixels=double(std::max(headset.width[0],headset.width[1])) *
                        std::max(headset.height[0],headset.height[1]);
    if(pixels<=0) return 100;
    const double gib=double(system.vram)/(1ull<<30);
    const double budget=(gib<=8 ? 2.0e6 : gib<=12 ? 3.0e6 : 4.0e6) *
                        std::min(1.0,90.0/std::max(30,target));
    return std::clamp(int(std::floor(std::sqrt(budget/pixels)*10))*10,50,100);
}
std::vector<Candidate> Candidates(const SystemInfo &system, bool dlss, bool fsr4, bool fsr31) {
    std::vector<Candidate> out;
    auto add = [&](std::string id, std::string label, StereoPreset stereo, int scale, int provider,
                   int preset, int quality, std::string model = "builtin") {
        auto g = DefaultGraphics;
        g[1] = scale;
        g[2] = provider;
        g[3] = g[4] = preset;
        out.push_back({id, label, stereo, g, model, quality});
    };
    add("native-100", "Native stereo, full resolution", StereoPreset::Native, 0, 0, 2, 100);
    if (dlss && system.nvidia) {
        add("dlss-quality", "Native + DLSS Quality", StereoPreset::Native, 0, 1, 2, 90, "K");
        add("dlss-performance", "Native + DLSS Performance", StereoPreset::Native, 0, 1, 0, 70,
            "K");
    }
    if (fsr4) {
        add("fsr-quality", "Native + FSR 4 Quality", StereoPreset::Native, 0, 2, 2, 90);
        add("fsr-performance", "Native + FSR 4 Performance", StereoPreset::Native, 0, 2, 0, 70);
    }
    if (fsr31) {
        add("fsr31-quality", "Native + FSR 3.1.5 Quality", StereoPreset::Native, 0, 3, 2, 90);
        add("fsr31-performance", "Native + FSR 3.1.5 Performance", StereoPreset::Native, 0, 3, 0, 70);
    }
    add("native-80", "Native stereo, 80% resolution", StereoPreset::Native, -20, 0, 2, 60);
    add("native-60", "Native stereo, 60% resolution", StereoPreset::Native, -40, 0, 2, 40);
    add("dibr-100", "Simplified Rendering, full resolution", StereoPreset::Dibr, 0, 0, 2, 55);
    add("dibr-80", "Simplified Rendering, 80% resolution", StereoPreset::Dibr, -20, 0, 2, 35);
    if (StartupStereo(system) == StereoPreset::Dibr)
        std::rotate(out.begin(), out.end() - 2, out.end());
    // A card without native stereo's multiview (a gray right eye) is never measured, recommended
    // or applied in native stereo: its frame rate there says nothing about a picture that works.
    if (system.multiview_limited)
        std::erase_if(out, [](const Candidate &c) { return c.stereo == StereoPreset::Native; });
    return out;
}
// The same for an output above the headset's own size (ScanMaxOutput), where its images may be
// that big. The upscaler's work and the memory grow with the output's pixels.
static bool RoomAboveHeadset(const Result &r, int target, const Headset *headset) {
    const auto *s = SlowestRun(r);
    const double cost = ScanMaxOutput * ScanMaxOutput / 1e4, budget = 1000.0 / (target * ExploreReserve);
    return s && r.candidate.graphics[1] == 0 && r.candidate.graphics[2] && r.meets_target &&
           s->fps >= target * ExploreReserve * (GpuSetsRate(s->fps, s->gpu_ms) ? cost : 1.0) &&
           s->gpu_ms * cost <= budget &&
           s->memory_pressure * cost < .85 &&
           (!headset || (std::max(headset->width[0], headset->width[1]) * ScanMaxOutput <=
                             headset->max_width * 100u &&
                         std::max(headset->height[0], headset->height[1]) * ScanMaxOutput <=
                             headset->max_height * 100u));
}
// The long scan finds each upscaler's largest output that keeps the reserve, two runs a size, then
// tries the best one with Light foveation and above the headset's size.
static std::optional<Candidate> NextLongCandidate(const SystemInfo& system, bool dlss,
    bool fsr4, const std::vector<Result>& results, int target, bool fsr31, const Headset& headset,
    bool light, LongScanPriority priority) {
    if(target<30 || target>240) return std::nullopt;
    const int seed=InitialScale(system,headset,target);
    const auto find=[&](const std::string& id)->const Result* {
        const auto it=std::find_if(results.begin(),results.end(),[&](const auto& r){return r.candidate.id==id;});
        return it==results.end()?nullptr:&*it;
    };
    const bool has_pass = std::any_of(results.begin(), results.end(), [](const auto& r) {
        return r.reliable && r.meets_target;
    });
    const auto climb=[&](StereoPreset stereo, int provider, int from)->std::optional<Candidate> {
        // Walks the sizes measured so far to the next one. Until 2026-12-27 it stopped at the
        // second: a PC that needed a third got no answer.
        int output=from, passed=0, failed=1000;
        for(int step=0;step<8;++step) {
            const auto c=ScanCandidate(stereo,output,provider);
            const auto* it=find(c.id);
            if(!it) return c;
            if(!it->reliable) break; // Bounded retries belong to the runner; move on afterward.
            int next=output;
            double gain=std::min(it->fps/(target*PredictedReserve),1000.0/(target*PredictedReserve*std::max(.1,it->gpu_ms)));
            if(it->meets_target) {
                gain=PixelRoom(it->fps,it->gpu_ms,target);
                if(output==100 || gain < ExploreReserve/PredictedReserve) break;
                next=std::min(100,int(std::floor(output*std::sqrt(gain)/10))*10);
                if(next<=output) next=std::min(100,int(std::floor(output*std::sqrt(gain)/5))*5);
                passed=output;
                if(next<=output || next>=failed) break; // No supported increase preserves the predicted reserve.
            }
            else {
                // Keep time for the Simplified fallback on slow PCs. A confirmed
                // Balanced result at this size ends this provider's descent.
                if (provider && !passed) {
                    const auto* balanced = find(ScanCandidate(stereo, output, provider, false, BalancedPreset).id);
                    if (balanced && balanced->reliable && balanced->meets_target) break;
                    if (!has_pass && priority == LongScanPriority::Normal) {
                        if (auto trial = BalancedTrial(*it, target, results)) return trial;
                    }
                }
                failed=output;
                if(output<=50 || passed) break; // at the floor or a smaller size already holds
                // Another upscaler can start at a refined 55%. Its only lower step is 50%.
                const int predicted=int(std::floor(output*std::sqrt(std::max(.01,gain))/10))*10;
                next=std::clamp(predicted,std::max(50,output-20),std::max(50,output-10));
            }
            output=next;
        }
        return std::nullopt;
    };
    const auto upscalers=ScanUpscalers(system,dlss,fsr4,fsr31);
    const auto start=StartupStereo(system);
    const auto other=start==StereoPreset::Native?StereoPreset::Dibr:StereoPreset::Native;
    const bool reached=std::any_of(results.begin(),results.end(),[&](const auto& r){
        return r.candidate.stereo==start && r.reliable && r.meets_target;});
    // Once Native misses at its floor, try a known working upscaler in Simplified
    // while we can still test several sizes. The normal search reuses every result.
    if (priority != LongScanPriority::Normal && start == StereoPreset::Native && !has_pass) {
        for (const int provider : upscalers) {
            const auto* floor = find(ScanCandidate(start, 50, provider).id);
            if (!floor || !floor->reliable) continue;
            const auto fallback = ScanCandidate(StereoPreset::Dibr, 50, provider);
            if (priority == LongScanPriority::CheckFloor) {
                if (!find(fallback.id)) return fallback;
            } else {
                if (find(fallback.id)) break;
                if (auto next = climb(StereoPreset::Dibr, provider, seed)) return next;
            }
        }
    }
    for(const auto stereo:{start,other}) {
        if(system.multiview_limited && stereo==StereoPreset::Native) continue; // DIBR only
        // The other stereo mode when this one cannot reach the target. An older AMD card starts
        // in DIBR and has its native stereo measured either way.
        if(stereo!=start && reached && !system.auto_dibr) break;
        int from=seed;
        for(const int provider:upscalers) {
            if(const auto next=climb(stereo,provider,from)) return next;
            // Compare at the best passing size. If even the floor failed, start the next
            // provider there: it may be faster, and can still climb on measured headroom.
            int held=0;
            bool missed_floor=false;
            for(const auto& r:results) if(r.candidate.stereo==stereo && r.candidate.graphics[2]==provider && r.reliable) {
                if(r.meets_target) held=std::max(held,100+r.candidate.graphics[1]);
                else if(r.candidate.graphics[1]==-50) missed_floor=true;
            }
            if(held) from=std::min(held,100);
            else if(missed_floor) from=50;
        }
    }
    // No upscaler runs on this PC: its sizes without one.
    if(std::none_of(results.begin(),results.end(),[](const auto& r){return r.candidate.graphics[2] && r.reliable;}))
        for(const auto stereo:{start,other}) {
            if(system.multiview_limited && stereo==StereoPreset::Native) continue;
            if(const auto next=climb(stereo,0,seed)) return next;
        }
    if(const auto chosen=Recommend(results)) {
        const auto& best=results[*chosen];
        const auto& c=best.candidate;
        if(light && RoomForLight(best,target)) {
            const auto next=ScanCandidate(c.stereo,100+c.graphics[1],c.graphics[2],true,ActivePreset(c));
            if(!find(next.id)) return next;
        }
        if(ActivePreset(c) == ScanPreset && RoomAboveHeadset(best,target,&headset)) {
            const auto next=ScanCandidate(c.stereo,ScanMaxOutput,c.graphics[2],c.light_foveation);
            if(!find(next.id)) return next;
        }
    }
    return std::nullopt;
}

// Find a comfortable base first, then spend its remaining budget on reconstruction.
// The launcher currently couples input/output through provider presets, so every
// trial is a real supported configuration, not an invented independent input size.
std::optional<Candidate> NextCandidate(const SystemInfo &system, bool dlss, bool fsr4,
                                       const std::vector<Result> &results, int target, bool fsr31, const Headset *headset,
                                       bool light_foveation, LongScanPriority priority) {
    if(headset)
        return NextLongCandidate(system,dlss,fsr4,results,target,fsr31,*headset,light_foveation,priority);
    auto find = [&](const std::string &id) -> const Result * {
        const auto it = std::find_if(results.begin(), results.end(),
                                     [&](const auto &r) { return r.candidate.id == id; });
        return it == results.end() ? nullptr : &*it;
    };
    auto make = [](std::string id, std::string label, StereoPreset stereo, int percent,
                   int provider, int preset, int quality) {
        auto g = DefaultGraphics;
        g[1] = percent - 100;
        g[2] = provider;
        g[3] = g[4] = preset;
        return Candidate{
            id, label, stereo, g, provider == 1 ? PresetDlssModel(preset) : "builtin", quality};
    };
    int native_base = 0;
    auto first = StartupStereo(system);
    // A severe, repeatable native shortfall warrants testing DIBR before
    // spending more runs reducing native resolution. This changes test order,
    // not the recommendation gates or the player's active rendering mode.
    for (auto it = results.rbegin(); it != results.rend(); ++it) {
        if (it->candidate.stereo != StereoPreset::Native ||
            !it->candidate.id.starts_with("base-native-") || !it->reliable ||
            it->fps >= target * (2.0 / 3.0))
            continue;
        first = StereoPreset::Dibr;
        const int percent = 100 + it->candidate.graphics[1];
        const auto id = "base-dibr-" + std::to_string(percent);
        if (!find(id))
            return make(id, "Simplified Rendering, " + std::to_string(percent) + "%", StereoPreset::Dibr,
                        percent, 0, 2, percent * 10 - 100);
        break;
    }
    for (auto stereo :
         {first, first == StereoPreset::Native ? StereoPreset::Dibr : StereoPreset::Native}) {
        if (system.multiview_limited && stereo == StereoPreset::Native)
            continue; // no native base: the reconstruction candidates below are native too
        const std::string mode = stereo == StereoPreset::Native ? "native" : "dibr";
        for (int percent = headset ? InitialScale(system,*headset,target) : 100; percent >= 50; percent -= 10) {
            const auto c = make("base-" + mode + "-" + std::to_string(percent),
                                (stereo == StereoPreset::Native ? "Native base, " : "Simplified Rendering, ") +
                                    std::to_string(percent) + "%",
                                stereo, percent, 0, 2, Rank(stereo, percent, 0, 2));
            const auto *result = find(c.id);
            if (!result)
                return c;
            bool comfortable =
                result->reliable && result->meets_target && result->fps >= target * 1.2;
            for (const auto &sample : result->repeats)
                if (sample.valid)
                    comfortable &= sample.worst_window_gpu_p99 <= 1000.0 / (target * 1.2) &&
                                   sample.frame_p99 <= 1000.0 / (target * 1.1);
            if (comfortable) {
                if (stereo == StereoPreset::Native)
                    native_base = percent;
                break;
            }
        }
    }
    // DIBR remains a measured fallback. Temporal DIBR candidates need their own
    // completion evidence before being admitted to automatic recommendations.
    if (!native_base)
        return std::nullopt;
    for (int provider : {1, 3, 2}) {
        if (provider == 1 && !(dlss && system.nvidia))
            continue;
        if (provider == 2 && !fsr4)
            continue;
        if (provider == 3 && !fsr31)
            continue;
        for (int preset : {ScanPreset, BalancedPreset}) {
            const double ratio = preset == ScanPreset ? 2.0 / 3.0 : .58;
            const int top = std::min(100, int(std::floor(native_base / ratio / 10)) * 10);
            for (int percent = top; percent >= std::max(50, native_base); percent -= 10) {
                const std::string name = provider == 1 ? "DLSS" : provider == 3 ? "FSR 3.1.5" : "FSR 4";
                const std::string mode = PresetName(preset);
                const auto c = make("upscale-" + std::to_string(provider) + "-" +
                                        std::to_string(preset) + "-" + std::to_string(percent),
                                    name + " " + mode + ", " + std::to_string(percent) + "% output",
                                    StereoPreset::Native, percent, provider, preset,
                                    Rank(StereoPreset::Native, percent, provider, preset));
                const auto *result = find(c.id);
                if (!result)
                    return c;
                if (result->reliable && result->meets_target)
                    break;
            }
        }
    }
    return std::nullopt;
}
std::optional<Candidate> NextQuickCandidate(const SystemInfo &system, bool dlss, bool fsr4,
                                           const std::vector<Result> &results, int target, bool allow_balanced, bool fsr31, const Headset *headset,
                                           bool light_foveation) {
    if (target < 30 || target > 240) return std::nullopt;
    size_t attempts = 0;
    for (const auto& r : results) attempts += r.repeats.size();
    if (attempts >= QuickScanMaxRuns) return std::nullopt;
    const auto upscalers=ScanUpscalers(system,dlss,fsr4,fsr31);
    const int preferred=upscalers.empty() ? 0 : upscalers.front();
    // DIBR from the start when native stereo's multiview is missing or the card starts in DIBR
    // (an AMD RX 400, RX 500 or RX 5000): native stereo is then never tried.
    const auto start=StartupStereo(system);
    if(results.empty()) return ScanCandidate(start,headset ? InitialScale(system,*headset,target) : 100,preferred);
    // A noisy confirmation can justify a cheaper trial, never a recommendation
    // or a quality increase. Keep its slower measurement available for recovery.
    const auto usable=SlowestRun;
    auto passes=[&](const Sample& x) {
        return x.fps>=target*.92 && x.gpu_ms<=1000.0/(target*.92) &&
               x.memory_pressure<=.9 && EvaluatePacing(x,target*.92).acceptable;
    };
    auto untested=[&](const Candidate& c) {
        return std::none_of(results.begin(),results.end(),[&](const auto& r){return r.candidate.id==c.id;});
    };
    auto headroom=[&](const Sample& x) {
        return x.fps>=target*RequiredReserve && x.gpu_ms<=1000.0/(target*RequiredReserve) &&
               EvaluatePacing(x,target).acceptable && x.memory_pressure<.85;
    };
    // Aim slightly above the acceptance boundary when predicting the next setting.
    auto short_by=[&](const Sample& x) {
        return std::max(target*PredictedReserve/std::max(1.0,x.fps),x.gpu_ms*target*PredictedReserve/1000.0);
    };
    // An upscaled choice beats one without, and one with headroom beats one that only passes the
    // 8% tolerance, whatever its rank (as Recommend).
    const Result* best=nullptr;
    bool best_headroom=false;
    for(const auto& r:results) if(const auto* x=usable(r);x && (r.reliable || r.provisional) &&
                               (r.meets_target || r.near_target) && passes(*x)) {
        const bool room=r.meets_target, up=r.candidate.graphics[2]!=0;
        const bool best_up=best && best->candidate.graphics[2]!=0;
        if(!best || up>best_up || (up==best_up && (room>best_headroom ||
           (room==best_headroom && r.candidate.quality>best->candidate.quality)))) {
            best=&r;
            best_headroom=room;
        }
    }
    auto confirm=[&]()->std::optional<Candidate> {
        if(best && !best->reliable && best->repeats.size()<3) return best->candidate;
        return std::nullopt;
    };
    // Up from a passing choice: coarse output steps, with a 5-point refinement when
    // a larger step would spend the reserve, then Light foveation, then the size above the
    // headset's. Measure every proposal.
    auto step_up=[&](const Result& r)->std::optional<Candidate> {
        const auto* s=usable(r);
        if(!s || !r.meets_target || !headroom(*s)) return std::nullopt;
        const auto& rc=r.candidate;
        const int out=100+rc.graphics[1], prov=rc.graphics[2];
        if(const double gain=PixelRoom(r.fps,r.gpu_ms,target);out<100 && gain>=ExploreReserve/PredictedReserve) {
            // Rendered pixels follow the square of scale. Round down: never force a
            // 10-point step when the estimate says it would spend the required reserve.
            int raised=std::min(100,int(std::floor(out*std::sqrt(gain)/10))*10);
            if(raised<=out) raised=std::min(100,int(std::floor(out*std::sqrt(gain)/5))*5);
            if(raised>out) {
                auto next=ScanCandidate(rc.stereo,raised,prov,rc.light_foveation);
                if(untested(next)) return next;
            }
        }
        if(light_foveation && RoomForLight(r,target)) {
            auto next=ScanCandidate(rc.stereo,out,prov,true);
            if(untested(next)) return next;
        }
        if(RoomAboveHeadset(r,target,headset)) {
            auto next=ScanCandidate(rc.stereo,ScanMaxOutput,prov,rc.light_foveation);
            if(untested(next)) return next;
        }
        return std::nullopt;
    };
    // A confirmed choice finishes the scan. Only the final choice is confirmed (its second run):
    // the climb below uses one run per step.
    if(const auto chosen=Recommend(results);chosen && results[*chosen].meets_target) return std::nullopt;
    // Balanced is a side trial. Confirm a winner directly. On a miss or an
    // invalid run resume the original Quality descent from the measured parent.
    auto step = results.rbegin();
    if (ActivePreset(step->candidate) == BalancedPreset) {
        if (step->meets_target) return confirm();
        const auto& probe = step->candidate;
        const auto parent = ScanCandidate(probe.stereo, 100 + probe.graphics[1], probe.graphics[2]);
        step = std::find_if(step, results.rend(), [&](const Result& r) {
            return r.candidate.id == parent.id;
        });
        if (step == results.rend()) return confirm();
    }
    const auto& last = *step;
    const auto* x=usable(last);
    // Climb while the last step passes with headroom, one run per step; the screening budget
    // does not stop a climb (the runner gives it the time up to its hard limit).
    if(x && headroom(*x) && attempts<QuickScanMaxRuns-1)
        if(const auto up=step_up(last)) return up;
    // A jump that overshot (a higher step failed above a passing one): one probe in the middle,
    // then the best passing choice is confirmed.
    if(best_headroom && x && !headroom(*x) && attempts<QuickScanMaxRuns-2) {
        const auto& b=best->candidate;
        const int low=100+b.graphics[1], high=100+last.candidate.graphics[1];
        if(b.stereo==last.candidate.stereo && b.graphics[2]==last.candidate.graphics[2] && high-low>=20) {
            auto middle=ScanCandidate(b.stereo,int(std::lround((low+high)/20.0))*10,b.graphics[2],b.light_foveation);
            if(untested(middle)) return middle;
        }
    }
    // Reserve the final run for confirmation. Expiring the optional screening budget must
    // not strand a slow first result: keep descending until we find headroom or hit the
    // run/time limits. The runner reserves confirmation time within the hard limit.
    if(attempts>=QuickScanMaxRuns-1) return confirm();
    const auto& c=last.candidate;
    const int output=100+c.graphics[1], provider=c.graphics[2];
    if(!x) {
        if(last.repeats.size()<2) return last.candidate;
        if(best) return confirm();
        // This one does not run here: another upscaler, and without any only when none does.
        for(const int another:upscalers)
            if(std::none_of(results.begin(),results.end(),[&](const auto& r){return r.candidate.graphics[2]==another;}))
                return ScanCandidate(c.stereo,output,another);
        auto plain=ScanCandidate(c.stereo,output,0);
        if(untested(plain)) return plain;
        return std::nullopt;
    }
    // A failed climb returns to the comfortable fallback instead of spending its reserve.
    if(best_headroom && !headroom(*x)) return confirm();
    // Close to the target: one step down, 10 points of output.
    auto one_step=[&]()->std::optional<Candidate> {
        if(output>50) return ScanCandidate(c.stereo,output-10,provider);
        return std::nullopt;
    };
    if(last.meets_target) return confirm();
    // Low GPU time is a hint. Lack of a measured throughput gain after a substantial
    // pixel reduction is stronger evidence that further resolution cuts will not help.
    bool ineffective=false;
    for(const auto& previous:results) {
        const auto* p=usable(previous);
        const auto& pc=previous.candidate;
        // (Quality at a smaller output after a Balanced trial: about the same pixels go in. Only
        // graphics time that fell as well says that the card was not the limit.)
        if(p && pc.stereo==c.stereo && pc.graphics[2]==provider &&
           std::pow(double(output)/(100+pc.graphics[1]),2)<=.8 &&
           (ActivePreset(pc)==ActivePreset(c) || x->gpu_ms<=p->gpu_ms*.95) &&
           x->fps>=p->fps*.95 && x->fps<=p->fps*1.05 && x->memory_pressure<.85) ineffective=true;
    }
    const double frame_ms=1000.0/std::max(1.0,x->fps);
    const bool cpu_limited=x->gpu_ms<frame_ms*.65 || ineffective;
    if (allow_balanced && !cpu_limited && !best_headroom &&
        attempts + BalancedRunsNeeded(c) <= QuickScanMaxRuns) {
        if (auto trial = BalancedTrial(last, target, results)) return trial;
    }
    if(passes(*x) && !cpu_limited) {
            // Keep reducing cost until the reserve is measured, retaining the limited fallback.
            if(const auto next=one_step();next && untested(*next)) return next;
            // At the floor, continue to a measured stereo fallback below.
    }
    // A limited fallback must not stop the search for the required reserve.
    const double shortfall=short_by(*x);
    const int predicted=int(std::floor(output/std::sqrt(shortfall)/10))*10;
    if(!cpu_limited && shortfall<=1.3) {
        // Close (within 30%): one step down.
        if(const auto next=one_step();next && untested(*next)) return next;
    } else if(!cpu_limited && predicted>=50 && output>50) {
        // Far: straight to the output size the shortfall predicts (the rendered pixels follow
        // its square).
        auto next=ScanCandidate(c.stereo,std::min(predicted,output-10),provider);
        if(untested(next)) return next;
    }
    // Fewer pixels cannot help a CPU-bound frame, nor close a gap even half the output would
    // not: DIBR renders one view, with the same upscaler.
    if(c.stereo==StereoPreset::Native && (cpu_limited || predicted<50)) {
        // Its GPU time is about 0.65 of native stereo's, a third of it whatever the output, so it
        // may well hold a larger one than native stereo came down to.
        const double room=1000.0/(target*PredictedReserve*x->gpu_ms*.65);
        const int dibr_output=std::clamp(int(std::floor(output*std::sqrt(std::max(.1,1.5*room-.5))/10))*10,50,100);
        auto next=ScanCandidate(StereoPreset::Dibr,dibr_output,provider);
        if(untested(next)) return next;
    }
    if(output>50 && !(ineffective && c.stereo==StereoPreset::Dibr)) {
        auto next=ScanCandidate(c.stereo,output-10,provider);
        if(untested(next)) return next;
    }
    if(c.stereo==StereoPreset::Native) {
        for(const int alternative:upscalers) {
            if(alternative==provider) continue;
            auto next=ScanCandidate(c.stereo,output,alternative);
            if(untested(next)) return next;
        }
        auto next=ScanCandidate(StereoPreset::Dibr,output,provider);
        if(untested(next)) return next;
    } else if(start==StereoPreset::Native) {
        // A CPU-limit hint is not proof. If DIBR fails, still measure the cheapest
        // supported native option before settling for a limited-headroom fallback.
        auto next=ScanCandidate(StereoPreset::Native,50,preferred);
        if(untested(next)) return next;
    }
    return confirm();
}
std::optional<MeasurementRange> SelectMeasurementRange(const std::string &log) {
    const auto projection = log.find("VR projection: ");
    if (projection == std::string::npos)
        return std::nullopt;
    // Timed windows (the runtime says so once): ten seconds of warm-up whatever the frame rate,
    // and at least five windows so the 5-second throughput lines fall three times inside them.
    const bool timed = log.find("VR gpu frame: windows of ") != std::string::npos;
    const size_t discard = timed ? 2 : 4, minimum = timed ? 5 : 4;
    std::vector<size_t> offsets;
    constexpr std::string_view prefix = "VR gpu frame: ";
    for (size_t pos = projection; (pos = log.find(prefix, pos)) != std::string::npos; ++pos) {
        size_t end = pos + prefix.size();
        while (end < log.size() && std::isdigit(static_cast<unsigned char>(log[end])))
            ++end;
        if (end > pos + prefix.size() && log.compare(end, 13, " game frames:") == 0)
            offsets.push_back(pos);
    }
    // Warm-up is measured after gameplay projection begins, never in fast menus.
    if (offsets.size() < discard + minimum)
        return std::nullopt;
    const auto count = std::min<size_t>(12, offsets.size() - discard);
    return MeasurementRange{offsets[offsets.size() - count], offsets.back(), unsigned(count)};
}
Sample Analyze(const std::string &log, const Headset &headset, const Candidate &c,
               double background_cores) {
    Sample s;
    s.background_cores = background_cores;
    auto reject = [&](const char *reason) {
        s.reason = reason;
        return s;
    };
    for (auto marker : {"VK_ERROR_DEVICE_LOST", "Unhandled Exception", "SYNC-HAZARD", "VUID-",
                        "out of memory", "Benchmark fatal"})
        if (log.find(marker) != std::string::npos)
            return reject("Runtime or GPU error during measurement.");
    std::smatch match;
    const std::regex resolution(
        R"(VR resolution: headset L (\d+)x(\d+) R (\d+)x(\d+), scale ([+-]\d+)%, scene/post/output (\d+)x(\d+))");
    if (!std::regex_search(log, match, resolution))
        return reject("Missing headset resolution evidence.");
    // The controlled runtime uses the larger eye extent for both eyes.
    const auto width = std::max(headset.width[0], headset.width[1]);
    const auto height = std::max(headset.height[0], headset.height[1]);
    if (std::stoul(match[1]) != width || std::stoul(match[3]) != width ||
        std::stoul(match[2]) != height || std::stoul(match[4]) != height ||
        std::stoi(match[5]) != c.graphics[1])
        return reject("Measured headset size or scaling differs from the request.");
    const unsigned output_w =
        std::min(unsigned(std::lround(width * (1 + c.graphics[1] / 100.0) / 8) * 8),
                 headset.max_width / 8 * 8);
    const unsigned output_h =
        std::min(unsigned(std::lround(height * (1 + c.graphics[1] / 100.0) / 8) * 8),
                 headset.max_height / 8 * 8);
    const int preset = ActivePreset(c);
    const float ratio = c.graphics[2] ? (preset == 0   ? .5f
                                         : preset == 1 ? .58f
                                                              : 2.f / 3.f)
                                      : 1.f;
    const unsigned input_w =
        std::min(output_w, std::max(64u, unsigned(std::lround(output_w * double(ratio) / 8)) * 8));
    const unsigned input_h =
        std::min(output_h, std::max(64u, unsigned(std::lround(output_h * double(ratio) / 8)) * 8));
    s.input_width = input_w;
    s.input_height = input_h;
    s.output_width = output_w;
    s.output_height = output_h;
    if (std::stoul(match[6]) != input_w || std::stoul(match[7]) != input_h)
        return reject("Game input resolution differs from the requested configuration.");
    if (log.find("image " + std::to_string(input_w) + "x" + std::to_string(input_h) + ",") ==
        std::string::npos)
        return reject("No in-game projection at the expected resolution; "
                      "menu/loading samples rejected.");
    // Light foveation is suggested only where the graphics card has it.
    s.foveation_available = log.find("VR foveation: available") != std::string::npos;
    if (c.light_foveation && !s.foveation_available)
        return reject("This graphics card has no foveated rendering.");
    const bool native_stereo = c.stereo == StereoPreset::Native;
    if (c.graphics[2]) {
        const std::regex temporal(
            std::string(R"(VR resolution: S1 \(FAST bit 51\) whole frame (\d+)x(\d+) )") +
            (native_stereo ? "per eye" : "DIBR centre") +
            R"(, reconstructed by (DLSS|FSR 4|FSR 3\.1\.5) preset (\d+).*? to (\d+)x(\d+) after the composite)");
        if (!std::regex_search(log, match, temporal) || std::stoul(match[1]) != input_w ||
            std::stoul(match[2]) != input_h ||
            match[3] != (c.graphics[2] == 1 ? "DLSS" : c.graphics[2] == 3 ? "FSR 3.1.5" : "FSR 4") ||
            std::stoi(match[4]) != preset || std::stoul(match[5]) != output_w ||
            std::stoul(match[6]) != output_h)
            return reject("Requested upscaler was not confirmed active at the "
                          "expected dimensions.");
    }
    if (c.graphics[2] && native_stereo) {
        const std::regex resolved(
            R"(VR temporal native: frame \d+ both eyes recorded (\d+)x(\d+),.*?raster (\d+)x(\d+) -> (\d+)x(\d+),)");
        bool found = false;
        for (auto it = std::sregex_iterator(log.begin(), log.end(), resolved);
             it != std::sregex_iterator(); ++it) {
            const auto &m = *it;
            found |= std::stoul(m[1]) == output_w && std::stoul(m[2]) == output_h &&
                     std::stoul(m[3]) == input_w && std::stoul(m[4]) == input_h &&
                     std::stoul(m[5]) == output_w && std::stoul(m[6]) == output_h;
        }
        if (!found)
            return reject("No completed stereo reconstruction from the selected upscaler.");
    }
    const std::regex gpu(
        R"(VR gpu frame: \d+ game frames: GPU busy per frame avg ([\d.]+) / p50 ([\d.]+) / p99 ([\d.]+))");
    const std::regex fps(R"(VR perf: game frames ([\d.]+)/s, XR frames ([\d.]+)/s)");
    struct Window {
        size_t pos;
        double gpu, p99;
    };
    std::vector<Window> windows;
    for (auto it = std::sregex_iterator(log.begin(), log.end(), gpu); it != std::sregex_iterator();
         ++it)
        windows.push_back({size_t(it->position()), std::stod((*it)[1]), std::stod((*it)[3])});
    const auto range = SelectMeasurementRange(log);
    if (!range)
        return reject(
            "Not enough warmed-up in-game GPU windows; no recommendation from a short run.");
    std::vector<double> times, rates;
    const auto start =
        size_t(std::lower_bound(windows.begin(), windows.end(), range->begin,
                                [](const Window &w, size_t pos) { return w.pos < pos; }) -
               windows.begin());
    if (start >= windows.size())
        return reject("Missing complete GPU timing windows.");
    for (size_t i = start; i < windows.size(); ++i) {
        times.push_back(windows[i].gpu);
        s.worst_window_gpu_p99 = std::max(s.worst_window_gpu_p99, windows[i].p99);
    }
    for (auto it = std::sregex_iterator(log.begin(), log.end(), fps); it != std::sregex_iterator();
         ++it)
        if (size_t(it->position()) >= windows[start].pos &&
            size_t(it->position()) <= windows.back().pos)
            rates.push_back(std::stod((*it)[1]));
    if (rates.size() < 3)
        return reject("Not enough in-game throughput samples.");
    // Do not let easier sections hide the cost of movement/attacks. Use the slower
    // throughput window and the more expensive GPU window, then confirm in another run.
    s.fps = *std::min_element(rates.begin(),rates.end());
    s.gpu_ms = *std::max_element(times.begin(),times.end());
    s.windows = unsigned(windows.size() - start);
    if (s.fps <= 0 || s.gpu_ms <= 0 || s.fps >= 350)
        return reject("Invalid or benchmark-capped throughput.");
    if ((*std::max_element(times.begin(), times.end()) -
         *std::min_element(times.begin(), times.end())) /
            s.gpu_ms >
        .15)
        return reject("GPU timing did not stabilize; shader compilation or "
                      "background work may still be active.");
    const auto tail = log.substr(windows[start].pos, windows.back().pos - windows[start].pos);
    if (c.stereo == StereoPreset::Native) {
        const std::regex native(R"(VR native stereo: \d+ pairs, (\d+)x(\d+) per-eye source)");
        if (!std::regex_search(tail, match, native) || std::stoul(match[1]) != input_w ||
            std::stoul(match[2]) != input_h)
            return reject("Native stereo was not confirmed active during measurement.");
    } else {
        if (tail.find("VR native stereo:") != std::string::npos)
            return reject("Native stereo was active during a requested Simplified Rendering run.");
        const std::regex dibr(
            R"(VR dibr gpu: \d+ flips, (\d+) DIBR frames, (\d+) warped to both eyes(?:[^\r\n]*; upscaled (\d+))?)");
        unsigned long long frames = 0, warped = 0, upscaled = 0;
        for (auto it = std::sregex_iterator(tail.begin(), tail.end(), dibr);
             it != std::sregex_iterator(); ++it) {
            frames += std::stoull((*it)[1]);
            warped += std::stoull((*it)[2]);
            if ((*it)[3].matched)
                upscaled += std::stoull((*it)[3]);
        }
        if (frames < 300 || warped < frames * .99 || warped > frames)
            return reject("Simplified Rendering did not consistently reach both eyes during measurement.");
        // (Counted on another thread: a window's edge can move a few frames to the next line.)
        if (c.graphics[2] && upscaled < frames * .95)
            return reject("Upscaler reconstruction dropped out during measurement.");
    }
    if (c.graphics[2] && native_stereo) {
        const std::regex dropout(R"(VR temporal native:[^\r\n]*skipped;[^\r\n]*draws=([1-9]\d*))");
        if (std::regex_search(tail, dropout))
            return reject("Upscaler reconstruction dropped out during measurement.");
        if (tail.find("both eyes recorded " + std::to_string(output_w) + "x" +
                      std::to_string(output_h)) == std::string::npos)
            return reject("No upscaler completion evidence in the selected "
                          "measurement window.");
    }

    std::vector<double> intervals;
    std::istringstream lines(tail);
    std::string line;
    while (std::getline(lines, line)) {
        const auto marker = line.find("VR frame times: ");
        if (marker == std::string::npos)
            continue;
        const auto delimiter = line.find(" intervals (ms):", marker);
        if (delimiter == std::string::npos)
            continue;
        const auto expected = std::stoul(line.substr(marker + 16, delimiter - marker - 16));
        std::istringstream values(line.substr(delimiter + 16));
        double value;
        unsigned count = 0;
        while (values >> value) {
            if (!std::isfinite(value) || value <= 0)
                return reject("Invalid frame interval.");
            intervals.push_back(value);
            ++count;
        }
        if (count != expected)
            return reject("Incomplete frame-interval telemetry.");
    }
    // 300 frames, or (a slow PC) ten seconds of at least 100 frames: the same span of play.
    const double covered_ms = std::accumulate(intervals.begin(), intervals.end(), 0.0);
    if (intervals.size() < 300 && (intervals.size() < 100 || covered_ms < 10000))
        return reject("Not enough published game-frame intervals to judge pacing.");
    s.frame_times = intervals;
    std::sort(intervals.begin(), intervals.end());
    s.frame_intervals = unsigned(intervals.size());
    s.frame_p99 = intervals[size_t(std::ceil(.99 * intervals.size())) - 1];
    s.frame_p999 = intervals[size_t(std::ceil(.999 * intervals.size())) - 1];
    const std::regex gaps(R"(frames \((\d+) gaps of 250 ms\+\))");
    for (auto it = std::sregex_iterator(tail.begin(), tail.end(), gaps);
         it != std::sregex_iterator(); ++it)
        if (std::stoul((*it)[1]))
            return reject("Long gameplay stalls occurred during the selected "
                          "measurement window.");
    const std::regex heaps(R"(VRAM ((?:\d+/\d+ ?)+) MB)");
    const std::regex pair(R"((\d+)/(\d+))");
    for (auto it = std::sregex_iterator(tail.begin(), tail.end(), heaps);
         it != std::sregex_iterator(); ++it) {
        const auto list = (*it)[1].str();
        double usage = 0, budget = 0;
        for (auto heap = std::sregex_iterator(list.begin(), list.end(), pair);
             heap != std::sregex_iterator(); ++heap)
            if (std::stod((*heap)[2]) > budget) {
                usage = std::stod((*heap)[1]);
                budget = std::stod((*heap)[2]);
            }
        if (budget > 0) {
            s.peak_device_heap_mib = std::max(s.peak_device_heap_mib, usage);
            s.device_heap_budget_mib =
                s.device_heap_budget_mib ? std::min(s.device_heap_budget_mib, budget) : budget;
            s.memory_pressure = std::max(s.memory_pressure, usage / budget);
        }
    }
    if (s.device_heap_budget_mib <= 0)
        return reject("Missing device-memory budget evidence.");
    // Background activity is context, not proof that measured performance is invalid.
    // Confirmation still requires repeatable throughput and acceptable measured pacing.
    if (!std::isfinite(background_cores) || background_cores < 0)
        s.warning = "Background CPU activity could not be measured.";
    else if (background_cores > 1.5)
        s.warning = "Other apps used significant CPU time during this run. Results may vary.";
    s.valid = true;
    return s;
}

ValidPeaks Peaks(const Result &result) {
    ValidPeaks peaks;
    for (const auto &s : result.repeats) {
        if (!s.valid)
            continue;
        peaks.frame_p99 = std::max(peaks.frame_p99, s.frame_p99);
        peaks.memory_mib = std::max(peaks.memory_mib, s.peak_device_heap_mib);
    }
    return peaks;
}

const char *Stability(const Result &result) {
    if (!result.reliable)
        return "Unconfirmed";
    if (!result.meets_target)
        return result.near_target ? "Limited" : "Unstable";
    const auto p99 = Peaks(result).frame_p99;
    // The grade is descriptive only. It never changes which settings win.
    const double comfortable = result.target_hz * 1.20;
    const bool steady = !result.long_hitch && p99 > 0 && p99 * result.target_hz <= 1000.0;
    return steady && result.fps >= comfortable && result.gpu_ms <= 1000.0 / comfortable
               ? "Excellent" : "Good";
}

namespace {
// Share the recommendation's exact safety margins with the optional lower-rate estimate.
struct Limits {
    bool fps{}, gpu{}, pacing{}, memory{}, long_hitch{};

    bool Passed() const { return !fps && !gpu && !pacing && !memory; }

    std::string Explanation(bool below_target) const {
        std::string text;
        if (fps) text += below_target ? "Game FPS fell below target. " : "Game FPS has less than 13.8% headroom. ";
        if (gpu) text += "GPU rendering takes too long. ";
        if (pacing) text += "Frames arrive unevenly. ";
        if (memory) text += "Too little video memory is free. ";
        if (!text.empty()) text.pop_back();
        return text;
    }
};

Limits CheckLimits(const Result &r, int hz) {
    const double required = hz * RequiredReserve;
    Limits limits;
    unsigned stutters = 0;
    limits.fps = !(r.fps >= required);
    limits.gpu = !(r.gpu_ms <= 1000.0 / required);
    for (const auto &s : r.repeats) {
        if (!s.valid)
            continue;
        limits.memory = limits.memory || !(s.memory_pressure < .85);
        if (limits.pacing)
            continue; // Still check every run for VRAM pressure.
        const auto pacing = EvaluatePacing(s, hz);
        // A stutter in more than one run is no accident any more.
        stutters += pacing.stutter;
        limits.pacing = !pacing.acceptable || stutters > 1;
        // An isolated hitch can disappear from p99. Reuse the burst already timed for pacing.
        limits.long_hitch |= pacing.longest_slow_ms >= 50.0;
    }
    return limits;
}
} // namespace

Result Summarize(const Candidate &c, const std::vector<Sample> &samples, int target) {
    Result r;
    r.candidate = c;
    r.target_hz = target;
    r.repeats = samples;
    if (target < 30 || target > 240) {
        r.reason = "Invalid target refresh rate.";
        return r;
    }
    std::vector<double> rates, times;
    for (auto &s : samples)
        if (s.valid) {
            rates.push_back(s.fps);
            times.push_back(s.gpu_ms);
        }
    if (rates.empty()) {
        r.reason = "Two valid repeats are required.";
        for (const auto &sample : samples)
            if (!sample.valid && !sample.reason.empty())
                r.reason = "Not enough valid repeats: " + sample.reason;
        return r;
    }
    r.fps = *std::min_element(rates.begin(), rates.end());
    r.gpu_ms = *std::max_element(times.begin(), times.end());
    const double slowest = *std::min_element(rates.begin(), rates.end());
    if ((*std::max_element(rates.begin(), rates.end()) - slowest) / r.fps > .10) {
        // Disagreeing repeats only matter when they put the target in doubt: when even the
        // slower one clears it with the required reserve, judge by the slower one (2026-10-22: one
        // repeat at 128 FPS beside another at 156, both far above 72 Hz, ended a scan with no
        // recommendation because of background CPU).
        if (slowest < target * RequiredReserve) {
            r.reason = "FPS varied by more than 10% between runs. Scan again with the PC idle.";
            return r;
        }
        r.fps = slowest;
        r.gpu_ms = *std::max_element(times.begin(), times.end());
    }
    r.reliable = rates.size() >= 2;
    r.provisional = rates.size() == 1;
    // Every repeat must preserve the reserve; averaging cannot hide a slower run.
    const auto limits = CheckLimits(r, target);
    r.meets_target = limits.Passed();
    r.long_hitch = limits.long_hitch;
    constexpr double tolerance = .08;
    const double acceptable_rate = target * (1.0 - tolerance);
    unsigned stutters = 0;
    r.near_target = !r.meets_target && r.fps >= acceptable_rate &&
                    r.gpu_ms <= 1000.0 / acceptable_rate &&
                    std::all_of(samples.begin(), samples.end(), [&](const auto &s) {
                        if (!s.valid)
                            return true;
                        const auto pacing = EvaluatePacing(s, acceptable_rate);
                        stutters += pacing.stutter;
                        return s.memory_pressure <= .9 && pacing.acceptable && stutters <= 1;
                    });
    if (!r.meets_target)
        r.reason = limits.Explanation(r.fps < target);
    if (r.provisional)
        r.reason = r.reason.empty() ? "Only one usable run." : "Only one usable run. " + r.reason;
    // Evaluate only when a lower rate could help. Do this once per result, never per UI frame.
    if (r.reliable && !r.meets_target && !limits.memory) {
        for (int hz : {120, 90, 80, 72}) {
            if (hz < target && r.fps >= hz * RequiredReserve &&
                r.gpu_ms <= 1000.0 / (hz * RequiredReserve) && CheckLimits(r, hz).Passed()) {
                r.suggested_hz = hz;
                break;
            }
        }
    }
    return r;
}
std::optional<size_t> Recommend(const std::vector<Result> &results, bool provisional) {
    std::optional<size_t> best;
    for (size_t i = 0; i < results.size(); ++i) {
        const auto &r = results[i];
        if (!(provisional ? r.provisional : r.reliable) || (!r.meets_target && !r.near_target))
            continue;
        if (!best) {
            best = i;
            continue;
        }
        const auto &b = results[*best];
        // An upscaled choice first (ScanPreset), then one with the reserve, then the ranking.
        const bool up = r.candidate.graphics[2] != 0, best_up = b.candidate.graphics[2] != 0;
        if (up != best_up ? up
            : r.meets_target != b.meets_target ? r.meets_target
            : r.candidate.quality != b.candidate.quality
                ? r.candidate.quality > b.candidate.quality
                : r.fps > b.fps * 1.05)
            best = i;
    }
    return best; // No fabricated winner when every option misses the target.
}
Json ToJson(const Result &r) {
    Json samples = Json::array();
    for (auto &s : r.repeats) {
        const auto pacing = EvaluatePacing(s, r.target_hz * .92);
        samples.push_back({{"valid", s.valid},
                           {"reason", s.reason},
                           {"warning", s.warning},
                           {"fps", s.fps},
                           {"gpu_ms", s.gpu_ms},
                           {"worst_window_gpu_p99", s.worst_window_gpu_p99},
                           {"background_cores", s.background_cores},
                           {"windows", s.windows},
                           {"frame_p99", s.frame_p99},
                           {"frame_p999", s.frame_p999},
                           {"frame_intervals", s.frame_intervals},
                           {"slow_frame_fraction_at_tolerance", pacing.slow_frame_fraction},
                           {"slow_time_fraction_at_tolerance", pacing.slow_time_fraction},
                           {"longest_slow_burst_ms_at_tolerance", pacing.longest_slow_ms},
                           {"forgiven_stutter_at_tolerance", pacing.stutter},
                           {"ordered_pacing_available", !s.frame_times.empty()},
                           {"peak_logged_device_heap_mib", s.peak_device_heap_mib},
                           {"device_heap_budget_mib", s.device_heap_budget_mib},
                           {"memory_pressure", s.memory_pressure},
                           {"input_width", s.input_width},
                           {"input_height", s.input_height},
                           {"output_width", s.output_width},
                           {"output_height", s.output_height}});
    }
    return {{"id", r.candidate.id},
            {"label", r.candidate.label},
            {"stereo", r.candidate.stereo == StereoPreset::Native ? "native" : "dibr"},
            {"graphics", GraphicsText(r.candidate.graphics)},
            {"upscale_focus", r.candidate.upscale_focus},
            {"light_foveation", r.candidate.light_foveation},
            {"reduced_effects", r.candidate.reduced_effects},
            {"dlss_model", r.candidate.model},
            {"quality_rank", r.candidate.quality},
            {"fps", r.fps},
            {"gpu_ms", r.gpu_ms},
            {"reliable", r.reliable},
            {"provisional", r.provisional},
            {"meets_target", r.meets_target},
            {"near_target", r.near_target},
            {"estimated_stability", Stability(r)},
            {"long_hitch", r.long_hitch},
            {"suggested_hz", r.suggested_hz},
            {"target_tolerance_percent", 8},
            {"required_reserve_percent", RequiredReservePercent},
            {"scan_policy", ScanPolicy},
            {"target_hz", r.target_hz},
            {"reason", r.reason},
            {"repeats", samples}};
}
// Match the three "Game's" choices in vr_page.h. Shadow detail is paired with
// the switch, and AO and bounce lighting share one control.
static constexpr std::pair<const char *, const char *> ReducedEffects[]{
    {"light_shadows", "0"}, {"light_shadow_detail", "medium"}, {"fog_banks", "0"},
    {"ambient_occlusion", "0"}, {"bounce_light", "0"}};

bool OfferReducedEffects(const Report &report) {
    if (report.cancelled || !report.error.empty() || report.recommended || report.provisional ||
        !ValidGameRefreshHz(report.target_hz))
        return false;
    bool measured = false, upscaled = false;
    for (const auto &r : report.results) {
        if (r.candidate.reduced_effects) return false;
        if (!(r.reliable || r.provisional) || !std::isfinite(r.fps) || r.fps <= 0) continue;
        if (r.fps >= report.target_hz * .92) return false;
        measured = true;
        upscaled = upscaled || r.candidate.graphics[2] != 0;
    }
    if (!measured) return false;
    for (const auto &[key, value] : ReducedEffects) {
        if (std::string_view(value) != "0") continue;
        const auto line = std::find_if(report.picture.begin(), report.picture.end(),
                                       [&](const auto &p) { return p.first == key; });
        if (line != report.picture.end()) {
            if (line->second == "1" || line->second == "true") return true;
        } else if (upscaled && CardDefault(key, report.lighting_vram) == "1") {
            // Without upscaling the game enables these only by explicit request.
            return true;
        }
    }
    return false;
}

std::vector<VR::Ini::Edit> SettingEdits(const Candidate &candidate, int target_hz) {
    // The model is the preset's (candidate.model only names it): never pin one in vr.ini. The
    // anti-aliasing and DIBR's eye TAA are the player's (PictureSettings: the scan measured theirs).
    std::vector<VR::Ini::Edit> edits{{"graphics_config", GraphicsText(candidate.graphics)},
                                     {"dlss_model", "builtin"},
                                     {"refresh_hz", std::to_string(target_hz)}};
    if (FoveatedUpscaleAvailable(candidate.graphics, candidate.stereo))
        edits.push_back({"upscale_focus", std::to_string(candidate.upscale_focus)});
    if (candidate.light_foveation)
        edits.push_back({"foveation", std::to_string(LightFoveation)});
    if (candidate.reduced_effects)
        for (const auto &[key, value] : ReducedEffects)
            edits.push_back({key, value});
    return edits;
}

// Match the runtime's one-time migrations before copying settings into a fresh profile.
static bool IniFlag(const std::string &ini, const char *key, bool fallback = false) {
    const auto value = VR::Ini::ValueOf(ini, key);
    return value ? *value == "1" || *value == "true" : fallback;
}

bool ScanFrameHooks(const std::string &ini) {
    return !IniFlag(ini, "frame_hooks_seen") || IniFlag(ini, "frame_hooks", true);
}

PictureLines PictureSettings(const std::string &ini) {
    static const std::vector<std::string> keys = [] {
        // The scan's own: what it picks, and what it holds still to measure (a fixed size, its
        // uncapped frame rate, the player's frame timing set apart).
        constexpr std::string_view scan_owned[]{"graphics_config", "upscale_focus",
                                                "dynamic_resolution", "dlss_model", "refresh_hz",
                                                "frame_cap", "game_fps", "frame_hooks"};
        // No row: the lamps' glow in the air and the moon glow's steps (the card's new graphics,
        // core/vr/card_tier.h), and DIBR's eye TAA (a scan's Apply wrote it until 0.9.76).
        std::vector<std::string> out{"fog_light", "moon_shafts_quality", "dibr_eye_taa"};
        for (const auto &row : Settings()) {
            const std::string_view tab = row.category;
            if (tab != "Picture" && tab != "Graphics")
                continue;
            for (const auto &key : row.keys)
                if (std::find(std::begin(scan_owned), std::end(scan_owned), key) ==
                        std::end(scan_owned) &&
                    std::find(out.begin(), out.end(), key) == out.end())
                    out.push_back(key);
        }
        return out;
    }();
    PictureLines out;
    for (const auto &key : keys) {
        auto value = VR::Ini::ValueOf(ini, key);
        if (!value)
            continue;
        if (key == "water_reflections" && !IniFlag(ini, "newgfx_096_seen"))
            continue; // pre-0.9.6 override: normal play uses the card default here
        out.emplace_back(key, std::move(*value));
    }
    return out;
}

PictureLines CandidatePicture(PictureLines picture, const Candidate &candidate) {
    if (candidate.reduced_effects) {
        for (const auto &[key, value] : ReducedEffects) {
            std::erase_if(picture, [&](const auto &line) { return line.first == key; });
            picture.emplace_back(key, value);
        }
    }
    if (candidate.light_foveation) {
        std::erase_if(picture, [](const auto &line) { return line.first == "foveation"; });
        picture.emplace_back("foveation", std::to_string(LightFoveation));
    }
    return picture;
}
bool LighterFoveationPossible(const std::string &ini) {
    // vr_session.cpp's words for Auto, On and Performance.
    const auto level = VR::Ini::ValueOf(ini, "foveation").value_or("-1");
    return level == "-1" || level == "auto" || level == "1" || level == "on" || level == "2" ||
           level == "performance";
}

// What can change a scan's result: not the picture's contrast, saturation and gamma (the same
// work whatever they are), and not a line that only names the game's own default (a setting put
// back). A default that is the card's stays a choice: without the line it follows the card.
static PictureLines Costly(PictureLines lines) {
    std::erase_if(lines, [](const auto &line) {
        const auto &[key, value] = line;
        return key.starts_with("color_") || (!CardDefault(key, 0) && CodeDefault(key) == value);
    });
    return lines;
}

bool SameScanPicture(PictureLines measured, PictureLines current, bool suggested_light,
                     bool reduced_effects) {
    // Accept the original picture or the complete set written by Apply. A
    // partial change to one of the three rows must still invalidate the scan.
    if (reduced_effects && std::all_of(std::begin(ReducedEffects), std::end(ReducedEffects),
            [&](const auto &edit) {
                return std::any_of(current.begin(), current.end(), [&](const auto &line) {
                    return line.first == edit.first && line.second == edit.second;
                });
            })) {
        for (const auto &[key, value] : ReducedEffects) {
            const auto matches = [&](const auto &line) { return line.first == key; };
            std::erase_if(measured, matches);
            std::erase_if(current, matches);
        }
    }
    // Applying a measured Light recommendation changes this one setting itself.
    const auto foveation = [](const auto &line) { return line.first == "foveation"; };
    if (suggested_light) {
        const auto level = std::find_if(current.begin(), current.end(), foveation);
        if (level != current.end() && level->second == std::to_string(LightFoveation)) {
            std::erase_if(measured, foveation);
            current.erase(level);
        }
    }
    return Costly(std::move(measured)) == Costly(std::move(current));
}

const char *ScanMismatch(const Report &report, const Profile &profile, const std::string &ini) {
    if (report.native_views != profile.native_views)
        return "The Native stereo eyes setting changed.";
    if (report.intel_sfx_workaround != profile.intel_sfx_workaround)
        return "The effects protection setting changed.";
    if (report.frame_hooks != ScanFrameHooks(ini))
        return "Frame timing changed.";
    const auto suggestion = report.recommended ? report.recommended : report.provisional;
    const bool light = suggestion && report.results[*suggestion].candidate.light_foveation;
    const bool reduced = suggestion && report.results[*suggestion].candidate.reduced_effects;
    if (!SameScanPicture(report.picture, PictureSettings(ini), light, reduced))
        return "Picture settings changed.";
    return nullptr;
}

Profile ScanProfile(Profile profile) {
    // Prepare selects OpenXR and the native stereo optimizations from this private copy.
    profile.flat_screen = profile.flat_first_person = false;
    profile.non_aggro = profile.free_camera = false;
    profile.stream_mirror = profile.mirror_stabilization = false;
    profile.refresh_hz = 90; // start with the standard patch before private uncapping
    profile.follow_headset = false;
    return profile;
}

std::string ScanIni(const std::string &launch_ini, const PictureLines &picture, bool frame_hooks,
                    const std::string &graphics, int focus, int display_hz) {
    std::vector<VR::Ini::Edit> edits;
    for (const auto &[key, value] : picture)
        edits.push_back({key, value});
    // The copied settings already account for migrations. Don't reset them on first boot.
    edits.push_back({"newgfx_096_seen", "1"});
    edits.push_back({"frame_hooks_seen", "1"});
    edits.push_back({"frame_hooks", frame_hooks ? "1" : "0"});
    edits.push_back({"graphics_config", graphics});
    edits.push_back({"upscale_focus", std::to_string(focus)});
    edits.push_back({"dlss_model", "builtin"});
    edits.push_back({"dynamic_resolution", "0"});
    edits.push_back({"frame_cap", "off"});
    edits.push_back({"refresh_hz", std::to_string(display_hz)});
    edits.push_back({"game_fps", "360"});
    return VR::Ini::ApplyEdits(launch_ini, edits);
}

std::string UncapPatch(const std::string &xml) { return PatchFrameRate(xml, 360); }

} // namespace Launcher::Benchmark
