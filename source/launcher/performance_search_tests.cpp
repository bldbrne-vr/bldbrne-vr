#include "benchmark.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
using namespace Launcher;
using namespace Launcher::Benchmark;
namespace {
unsigned checks=0;
void Check(bool value, const char* message) {
    ++checks;
    if(!value) throw std::runtime_error(message);
}
Sample Measurement(double fps, double gpu, double pressure=.5) {
    Sample s;
    s.valid=true;s.fps=fps;s.gpu_ms=gpu;s.frame_p99=1000.0/fps*1.03;
    s.memory_pressure=pressure;s.windows=5;
    return s;
}
Candidate Configuration(int scale, int preset=2, StereoPreset stereo=StereoPreset::Native) {
    Candidate c;c.stereo=stereo;c.graphics[1]=scale-100;
    c.graphics[2]=1;
    c.graphics[3]=c.graphics[4]=preset;
    c.id=(stereo==StereoPreset::Native?"upscale-1-":"dibr-1-")+std::to_string(preset)+"-"+std::to_string(scale);
    c.quality=Rank(stereo,scale,c.graphics[2],preset);
    return c;
}
}
static void CheckAutomaticPreset(const Candidate& c, const std::vector<Result>& history) {
    const int preset = c.graphics[c.graphics[2] == 1 ? 3 : 4];
    Check(c.graphics[2] && (preset == ScanPreset || preset == BalancedPreset),
          "automatic trials use Quality or Balanced");
    if (preset == BalancedPreset) {
        Check(std::any_of(history.begin(), history.end(), [&](const Result& r) {
            const auto& q = r.candidate;
            return q.stereo == c.stereo && q.graphics[2] == c.graphics[2] &&
                   q.graphics[1] == c.graphics[1] && q.graphics[3] == ScanPreset &&
                   !r.meets_target && r.fps >= r.target_hz * .92 &&
                   r.gpu_ms > 1000.0 / (r.target_hz * RequiredReserve);
        }), "Balanced only follows a measured Quality near miss at the same size");
    }
}

static void ReducedEffectsOffer() {
    Report scan;
    scan.target_hz = 90;
    scan.lighting_vram = 12ull << 30;
    auto c = Configuration(80);
    const auto slow = Measurement(63, 14);
    scan.results = {Summarize(c, {slow}, 90)};
    Check(OfferReducedEffects(scan), "low screening result with card-default effects");
    scan.results.push_back(Summarize(c, {Measurement(83, 12)}, 90));
    Check(!OfferReducedEffects(scan), "a single usable result inside tolerance rules out a retry");
    scan.results = {Summarize(c, {slow, slow}, 90)};
    scan.lighting_vram = 8ull << 30;
    Check(!OfferReducedEffects(scan), "no retry when the GPU defaults are already light");
    scan.lighting_vram = 0;
    Check(!OfferReducedEffects(scan), "forced base lighting skips the retry");
    scan.picture = {{"fog_banks","true"}};
    Check(OfferReducedEffects(scan), "explicit effects still count on smaller cards");
    scan.cancelled = true;
    Check(!OfferReducedEffects(scan), "no retry on cancellation");
    scan.cancelled = false;
    scan.error = "interrupted";
    Check(!OfferReducedEffects(scan), "no retry on errors");
    scan.error.clear();
    scan.lighting_vram = 16ull << 30;
    scan.picture = {{"light_shadows","0"},{"fog_banks","0"},{"ambient_occlusion","0"},{"bounce_light","0"}};
    Check(!OfferReducedEffects(scan), "explicit off wins over card defaults");
    scan.picture.clear();
    c.graphics[2] = 0;
    scan.results = {Summarize(c, {slow, slow}, 90)};
    Check(!OfferReducedEffects(scan), "no card-default effects without upscaling");
    scan.picture = {{"light_shadows","1"}};
    Check(OfferReducedEffects(scan), "manual lamp shadows apply without upscaling");
    c.reduced_effects = true;
    scan.results = {Summarize(c, {slow, slow}, 90)};
    Check(!OfferReducedEffects(scan), "no repeated retry after the lighter scan");
    scan.results = {Summarize(Configuration(80), {Sample{}}, 90)};
    Check(!OfferReducedEffects(scan), "no retry for unusable data");
}

static void BalancedFallbacks() {
    const Headset headset{"test", {1800,1800}, {1900,1900}, 4096,4096,90};
    const auto miss = Measurement(90, 10.8);
    const auto fast = Measurement(115, 8);
    for (const int provider : {1, 2, 3}) {
        SystemInfo pc;
        pc.nvidia = provider == 1;
        pc.vram = 16ull << 30;
        const auto quick = [&](const std::vector<Result>& results, bool room = true) {
            return NextQuickCandidate(pc, pc.nvidia, provider == 2, results, 90, room,
                                      provider == 3, &headset);
        };
        const auto quality = quick({});
        Check(quality && quality->graphics[3] == ScanPreset, "start at Quality");
        const auto first = Summarize(*quality, {miss}, 90);
        // Four 59-second runs with a 10% margin take 259.6 seconds.
        Check(CanTryBalanced(120, 59, {first}) && !CanTryBalanced(126, 59, {first}),
              "the 6:25 limit allows a late probe only when fallback and confirmation still fit");
        const auto trial = quick({first});
        Check(trial && trial->graphics[2] == provider && trial->graphics[1] == 0 &&
              trial->graphics[3] == BalancedPreset && trial->graphics[4] == BalancedPreset &&
              trial->label.find(" Balanced,") != std::string::npos, "Balanced keeps provider and output");
        const auto screened = Summarize(*trial, {fast}, 90);
        const auto confirm = quick({first, screened});
        Check(confirm && confirm->id == trial->id && !Recommend({first, screened}),
              "one good Balanced run needs a second measurement");
        const auto passed = Summarize(*trial, {fast, fast}, 90);
        Check(Recommend({first, passed}) == 1u && !quick({first, passed}),
              "confirmed Balanced wins over limited Quality");
        const auto saved = VR::Ini::ApplyEdits("", SettingEdits(*trial, 90));
        Check(ParseGraphics(VR::Ini::ValueOf(saved, "graphics_config")) == trial->graphics,
              "Apply preserves the measured Balanced preset");
        const auto cheaper = quick({first}, false);
        Check(cheaper && cheaper->graphics[1] < 0 && cheaper->graphics[3] == ScanPreset,
              "reserve time for the normal fallback and confirmation");
        // Two providers failed twice, then the third narrowly missed at Quality.
        // Even a fast machine cannot fit four more runs under the eight-run cap.
        auto failed1 = *quality, failed2 = *quality;
        failed1.id = "unavailable-a";
        failed2.id = "unavailable-b";
        const auto late = quick({Summarize(failed1, {Sample{}, Sample{}}, 90),
                                 Summarize(failed2, {Sample{}, Sample{}}, 90), first});
        Check(late && late->id == cheaper->id, "attempt limit preserves fallback and confirmation");
        for (const auto& failed : {Summarize(*trial, {Sample{}}, 90),
                                   Summarize(*trial, {fast, miss}, 90)}) {
            const auto resumed = quick({first, failed});
            Check(resumed && resumed->id == cheaper->id, "failed Balanced resumes Quality");
        }
        for (const auto& sample : {Measurement(90, 6), Measurement(90, 10.8, .86)}) {
            const auto fallback = quick({Summarize(*quality, {sample}, 90)});
            Check(fallback && fallback->graphics[3] == ScanPreset, "skip Balanced for CPU or VRAM pressure");
        }
        const auto long_next = [&](const std::vector<Result>& results) {
            return NextCandidate(pc, pc.nvidia, provider == 2, results, 90, provider == 3, &headset);
        };
        const auto pair = Summarize(*quality, {miss, miss}, 90);
        const auto retry = long_next({pair});
        Check(retry && retry->id == trial->id && !long_next({pair, passed}),
              "thorough search accepts a confirmed Balanced pair");
    }
}

// Quality at 80% runs like the Balanced trial at 90% that just missed: about as many pixels go in.
// Only a card that also had less to do was not the limit.
static void SameSpeedAcrossPresets() {
    const Headset headset{"test", {1800,1800}, {1900,1900}, 4096,4096,90};
    SystemInfo pc;
    pc.nvidia = true;
    pc.vram = 16ull << 30;
    const auto after = [&](const Sample& smaller) {
        return NextQuickCandidate(pc, true, false,
                                  {Summarize(Configuration(90), {Measurement(89, 11.2)}, 90),
                                   Summarize(Configuration(90, BalancedPreset), {Measurement(101, 9.9)}, 90),
                                   Summarize(Configuration(80), {smaller}, 90)},
                                  90, true, false, &headset);
    };
    const auto card = after(Measurement(99, 10.1));
    Check(card && card->id == Configuration(70).id,
          "the same speed as Balanced at a larger output is no processor limit");
    const auto processor = after(Measurement(99, 8.2));
    Check(processor && processor->stereo == StereoPreset::Dibr,
          "less graphics time at the same speed is a processor limit, whatever the preset");
}

static void LongScanProviderFallbacks() {
    const Headset headset{"large", {2500, 2500}, {2600, 2600}, 4200, 4200, 90};
    SystemInfo pc;
    pc.nvidia = true;
    pc.vram = 8ull << 30;
    std::vector<Result> history;
    const auto next = [&] {
        return NextCandidate(pc, pc.nvidia, pc.amd, history, 90, true, &headset);
    };
    const auto measure = [&](const char* expected, double fps) {
        const auto c = next();
        Check(c && c->id == expected, expected);
        const auto sample = Measurement(fps, 1000.0 / fps);
        history.push_back(Summarize(*c, {sample, sample}, 90));
    };

    // A five-point refinement can become the next provider's starting size.
    measure("upscale-1-2-50", 135);
    measure("upscale-1-2-55", 106);
    measure("upscale-3-2-55", 75);
    measure("upscale-3-2-50", 96);
    Check(!next(), "the long scan stops at the output floor");

    // A slow PC can spend the final pairs comparing upscalers before it reaches
    // Simplified Rendering. Exercise the runner's elapsed-time gate at 90 Hz.
    for (const int seconds : {90, 95, 105}) {
        history.clear();
        pc.vram = 16ull << 30;
        const Headset small{"small", {1700, 1700}, {1836, 1836}, 5000, 5000, 90};
        for (int spent = 0; CanStartLongPairs(spent, seconds); spent += 2 * seconds) {
            const auto c = NextCandidate(pc, true, true, history, 90, true, &small, false,
                                         LongScanOrder(spent, seconds));
            if (!c) break;
            for (const auto& previous : history)
                Check(previous.candidate.id != c->id, "the fallback is never measured twice");
            if (history.size() == 4)
                Check(c->stereo == StereoPreset::Dibr && c->graphics[1] == 0,
                      "a slow scan still tries full output before reducing Simplified resolution");
            const bool holds = c->stereo == StereoPreset::Dibr && c->graphics[1] == -50;
            const auto sample = holds ? Measurement(110, 9) : Measurement(55, 18);
            history.push_back(Summarize(*c, {sample, sample}, 90));
        }
        const auto best = Recommend(history);
        Check(best && history[*best].meets_target && history[*best].reliable,
              "slow scans confirm a working Simplified fallback before time runs out");
    }
    pc.vram = 8ull << 30;

    // Only the second provider keeps the reserve, even at the minimum size.
    history.clear();
    pc.nvidia = false;
    pc.amd = pc.multiview_limited = true;
    measure("dibr-3-2-50", 101);
    measure("dibr-3-1-50", 102);
    measure("dibr-2-2-50", 104);
    const auto winner = Recommend(history);
    Check(!next() && winner && history[*winner].candidate.id == "dibr-2-2-50" && history[*winner].meets_target,
          "a later upscaler with headroom beats the first provider's near miss");
}

// Whole scans on many kinds of PC, as the runner drives them: what is suggested must have an
// upscaler, keep its reserve, and be close to the best this PC could really hold.
void WholeScans() {
    struct Pc { const char* name; SystemInfo system; bool dlss, fsr31; };
    SystemInfo nvidia; nvidia.nvidia=true; nvidia.vram=16ull<<30;
    SystemInfo amd; amd.amd=true; amd.vram=12ull<<30;
    SystemInfo old_amd=amd; old_amd.auto_dibr=old_amd.auto_layers=true; old_amd.vram=8ull<<30;
    SystemInfo limited=amd; limited.multiview_known=limited.multiview_limited=true;
    const Pc pcs[]{{"NVIDIA",nvidia,true,true},{"AMD",amd,false,true},{"old AMD",old_amd,false,true},{"no multiview",limited,false,true}};
    const Headset headset{"test",{2064,2064},{2208,2208},4128,4416,90};
    for(const bool quick:{true,false}) {
        unsigned scans=0,feasible=0,found=0,lights=0,above=0,most=0,far_off=0; double gap=0,worst=0; unsigned runs_total=0;
        for(const auto& pc:pcs) for(const bool foveated:{true,false}) for(const bool light:{true,false})
        for(int target:{72,90,120}) for(double gpu100:{2.5,4.,5.6,8.,12.,18.,26.,38.,52.}) for(double cpu:{60.,95.,130.,170.,260.}) {
            // gpu100: DLSS Quality at 100% in native stereo with Auto foveation. A third of a frame
            // does not shrink with the output's size.
            const auto measure=[&](const Candidate& c) {
                const bool dibr=c.stereo==StereoPreset::Dibr;
                const double size=(100+c.graphics[1])/100.0;
                double gpu=gpu100*(1/3.+2/3.*size*size)*(dibr?.6:1.)*(c.graphics[2]==2?1.25:1.)*
                    (c.graphics[2] && c.graphics[c.graphics[2]==1?3:4]==BalancedPreset?.9:1.);
                if(foveated && c.light_foveation) gpu*=1.07;
                auto s=Measurement(std::min(1000/gpu,cpu*(dibr?1.3:1.)),gpu,.4*size);
                s.foveation_available=foveated;
                return s;
            };
            const auto passes=[&](const Candidate& c) {
                const auto s=measure(c);
                return Summarize(c,{s,s},target).meets_target;
            };
            std::vector<Result> history;
            unsigned runs=0;
            for(int step=0;step<30;++step) {
                std::optional<Candidate> c;
                if(quick) {
                    const auto chosen=Recommend(history);
                    if(chosen && history[*chosen].meets_target) break;
                    c=NextQuickCandidate(pc.system,pc.dlss,true,history,target,CanTryBalanced(runs*62,62,history),pc.fsr31,&headset,light);
                    if(!c) break;
                    if(runs && (runs+2)*62*1.05>QuickScanHardSeconds)
                        if(const auto best=Recommend(history,true)) c=history[*best].candidate;
                    if(runs && (runs+1)*62*1.05>QuickScanHardSeconds) break;
                } else {
                    c=NextCandidate(pc.system,pc.dlss,true,history,target,pc.fsr31,&headset,light);
                    if(!c) break;
                }
                CheckAutomaticPreset(*c, history);
                Check(!c->light_foveation || (light && foveated),"Light foveation only where it can help");
                Check(!pc.system.multiview_limited || c->stereo==StereoPreset::Dibr,"no native stereo without multiview");
                auto it=std::find_if(history.begin(),history.end(),[&](const auto& r){return r.candidate.id==c->id;});
                auto samples=it==history.end()?std::vector<Sample>{}:it->repeats;
                for(int n=0;n<(quick?1:2);++n) { samples.push_back(measure(*c)); ++runs; }
                const auto result=Summarize(*c,samples,target);
                if(it==history.end()) history.push_back(result); else *it=result;
            }
            Check(runs<=(quick?QuickScanMaxRuns:28),"a whole scan stays inside its time");
            most=std::max(most,runs); runs_total+=runs; ++scans;
            // The best this PC holds, at the card's first upscaler.
            int best_native=0,best_dibr=0;
            Candidate probe; probe.graphics[2]=pc.dlss?1:3; probe.graphics[3]=probe.graphics[4]=2;
            for(int out=50;out<=100;out+=5) {
                probe.graphics[1]=out-100;
                probe.stereo=StereoPreset::Native; if(!pc.system.multiview_limited && passes(probe)) best_native=out;
                probe.stereo=StereoPreset::Dibr; if(passes(probe)) best_dibr=out;
            }
            const bool possible=best_native || best_dibr;
            feasible+=possible;
            const auto winner=Recommend(history);
            const bool good=winner && history[*winner].meets_target;
            if(good!=possible && possible) {
                std::cout<<"Miss: "<<pc.name<<" target "<<target<<" GPU "<<gpu100<<" CPU "<<cpu<<" best "<<best_native<<"/"<<best_dibr<<":";
                for(const auto& r:history) std::cout<<" "<<r.candidate.id<<"="<<r.fps<<"/"<<r.gpu_ms;
                std::cout<<'\n';
            }
            // (`best_` is Quality's: the Balanced trial may hold a target that Quality does not.)
            const bool balanced=good && history[*winner].candidate.graphics[pc.dlss?3:4]==BalancedPreset;
            Check(good==possible || balanced,"a scan finds a comfortable choice whenever this PC has one, and never invents one");
            if(!good) continue;
            ++found;
            const auto& c=history[*winner].candidate;
            Check(history[*winner].reliable && c.graphics[2]==(pc.dlss?1:3),"the suggestion is confirmed and uses the card's own upscaler");
            lights+=c.light_foveation; above+=c.graphics[1]>0;
            if(c.graphics[1]>0) Check(measure(c).fps>=target*1.25,"above the headset's size only with a lot left");
            if(best_native && !pc.system.auto_dibr) Check(c.stereo==StereoPreset::Native,"native stereo wherever it holds the target");
            const int best=c.stereo==StereoPreset::Native?best_native:best_dibr;
            const double short_of=std::max(0,best-(100+c.graphics[1]));
            gap+=short_of; worst=std::max(worst,short_of);
            if(short_of>20) {
                ++far_off;
                std::cout<<"Far: "<<pc.name<<" target "<<target<<" GPU "<<gpu100<<" CPU "<<cpu<<" best "<<best<<":";
                for(const auto& r:history) std::cout<<" "<<r.candidate.id<<"="<<r.fps<<"/"<<r.gpu_ms;
                std::cout<<'\n';
            }
        }
        std::cout<<(quick?"Quick: ":"Long: ")<<scans<<" PCs, "<<found<<" suggestions for the "<<feasible
                 <<" that can hold the target; "<<lights<<" with Light foveation, "<<above<<" at 110%; output "
                 <<gap/std::max(1u,found)<<" points under the best on average, "<<worst<<" at most; "
                 <<double(runs_total)/scans<<" runs on average, "<<most<<" at most\n";
        // (The quick scan's time limit ends some slow PCs' climb early, and a rate just over the
        // reserve allows no larger step.)
        Check(worst<=30 && far_off*50<=found,"suggestions are close to what the PC can hold");
        Check(lights>0 && above>0,"fast PCs get Light foveation and 110%");
    }
}
int main() {
    try {
        SystemInfo system;system.nvidia=true;system.vram=16ull<<30;
        Headset headset{"test",{2448,2448},{2672,2672},8192,8192,90};
        const auto base=Configuration(70);
        auto next=[&](std::vector<Result> history, int target=90, bool allow_balanced=true) {
            return NextQuickCandidate(system,true,true,history,target,allow_balanced,true,&headset);
        };
        for(int target:{72,80,90,120,144}) {
            const double minimum = target * RequiredReserve;
            const double gpu_budget = 1000.0 / minimum;
            const auto boundary = Measurement(minimum, gpu_budget);
            const auto confirmed = Summarize(base,{boundary,boundary},target);
            Check(confirmed.meets_target,"exactly 13.8% FPS and GPU reserve is accepted");
            Check(ToJson(confirmed).at("required_reserve_percent").get<double>()==RequiredReservePercent,
                  "report preserves fractional reserve without rounding to an integer");
            const auto weak_fps = Measurement(minimum-.001,gpu_budget);
            Check(!Summarize(base,{boundary,weak_fps},target).meets_target,
                  "one repeat just below 13.8% FPS reserve is not comfortable");
            const auto weak_gpu = Measurement(minimum,gpu_budget+.001);
            Check(!Summarize(base,{boundary,weak_gpu},target).meets_target,
                  "one repeat just over the GPU reserve budget is not comfortable");
            for(double reserve:{RequiredReserve,1.14,1.15,1.20,1.29}) {
                const auto s=Measurement(target*reserve,1000.0/(target*reserve)*.9);
                const auto c=next({Summarize(base,{s},target)},target);
                Check(c && c->id==base.id,"comfortable 13.8-29% band confirms instead of spending reserve");
            }
            const auto insufficient=Measurement(target*(RequiredReserve-.0001),1000.0/(target*(RequiredReserve-.0001))*.9);
            const auto lower=next({Summarize(base,{insufficient},target)},target);
            Check(lower && lower->id!=base.id,"less than 13.8% reserve continues downward");
            const auto fast=Measurement(target*2.0,1000.0/(target*2.0)*.9);
            const auto higher=next({Summarize(base,{fast},target)},target);
            Check(higher && higher->graphics[1]>base.graphics[1],"large excess raises output");
        }
        const auto comfortable=Measurement(108,8);
        const auto fine=next({Summarize(Configuration(50),{Measurement(140,6.8)},90)});
        Check(fine && fine->graphics[1]==-45,
              "strong headroom permits a smaller quality increase when a coarse step costs too much");
        Sample unsupported;unsupported.reason="Controlled runtime rejected swapchain dimensions.";
        const auto safe=Configuration(50);
        const auto bad=Configuration(55);
        const auto recovered=next({Summarize(safe,{Measurement(140,6.8)},90),
                                    Summarize(bad,{unsupported,unsupported},90)});
        Check(recovered && recovered->id==safe.id,
              "unsupported higher resolution returns to the measured fallback after bounded retries");
        Check(!Recommend({Summarize(bad,{unsupported,unsupported},90)}),
              "unsupported dimensions cannot become a recommendation");
        auto bad_pacing=Measurement(112,8);bad_pacing.frame_times.assign(1000,20);
        const auto eligible=next({Summarize(safe,{Measurement(100,9)},90),
            Summarize(base,{Measurement(108,8),bad_pacing},90),
            Summarize(bad,{unsupported,unsupported},90)});
        Check(eligible && eligible->id==safe.id,
              "a repeat with bad pacing cannot displace an eligible fallback through one good sample");
        const auto weak=Measurement(100,9);
        const auto mixed=Summarize(base,{comfortable,weak},90);
        Check(mixed.reliable && !mixed.meets_target && mixed.fps==100,
              "close repeats cannot average a weak result into 13.8% reserve");
        const auto gpu_mixed=Summarize(base,{Measurement(120,7),Measurement(120,10)},90);
        Check(!gpu_mixed.meets_target && gpu_mixed.gpu_ms==10,"slower GPU repeat must preserve reserve too");
        Check(!Summarize(base,{Measurement(140,7,.85),Measurement(140,7,.85)},90).meets_target,
              "memory reserve is required in confirmation");
        auto stutter=Measurement(140,7);stutter.frame_times.assign(1000,7);
        for(int i=200;i<225;++i) stutter.frame_times[i]=20;
        Check(!Summarize(base,{stutter,stutter},90).meets_target,
              "a long slow burst defeats otherwise high FPS");
        const auto flat=Measurement(95,9);
        const auto plateau=next({Summarize(Configuration(90),{flat},90),Summarize(Configuration(70),{flat},90)});
        Check(plateau && plateau->stereo==StereoPreset::Dibr,
              "large pixel reduction without FPS gain tests stereo cost rather than further blurring");
        const auto reversal=next({Summarize(base,{Measurement(100,9)},90),
                                  Summarize(Configuration(60),{Measurement(86,10)},90)});
        Check(reversal && reversal->stereo==StereoPreset::Native && reversal->graphics[1]==-50,
              "a large performance reversal is not mistaken for a stable CPU plateau");
        std::vector<Result> dibr_miss{Summarize(Configuration(50),{Measurement(100,9)},90),
            Summarize(Configuration(50,2,StereoPreset::Dibr),{Measurement(90,10)},90)};
        const auto dibr_balanced = next(dibr_miss);
        Check(dibr_balanced && dibr_balanced->id == "dibr-1-1-50",
              "a GPU-bound Simplified near miss can try Balanced at the floor");
        dibr_miss.push_back(Summarize(*dibr_balanced,{Measurement(90,10)},90));
        const auto after_dibr=next(dibr_miss);
        Check(after_dibr && after_dibr->stereo==StereoPreset::Native &&
              after_dibr->graphics[1]==-50 && after_dibr->graphics[2]!=0 && after_dibr->graphics[3]==2,
              "failed DIBR still tests another native upscaler at Quality");
        const auto floor=next({Summarize(Configuration(50),{Measurement(60,16)},90)});
        Check(floor && floor->graphics[1]==-50 && floor->graphics[3]==2 && floor->graphics[2]==1 &&
              floor->stereo==StereoPreset::Dibr,
              "a severe miss at the output floor goes straight to Simplified Rendering");
        const auto limited=Summarize(base,{weak,weak},90);
        const auto continue_search=next({limited});
        Check(continue_search && continue_search->id!=base.id,
              "confirmed limited fallback does not end search for comfortable performance");
        Check(!ScanActivityObserved("VR anim: class locomotion\nVR melee: #1 attack open ("),
              "startup activity cannot substitute for measured gameplay");
        std::string activity="VR projection: image\nVR gpu frame: windows of 5.0 s\n";
        for(int i=0;i<7;++i) activity+="VR gpu frame: 100 game frames:\nVR anim: class locomotion\nVR melee: #1 attack open (onset) ok=1\n";
        Check(ScanActivityObserved(activity),"movement and attacks inside warmed-up windows are accepted");
        auto no_attack=activity;
        for(size_t pos=0;(pos=no_attack.find(" open (",pos))!=std::string::npos;) no_attack.replace(pos,7," denied");
        Check(!ScanActivityObserved(no_attack),"denied swings cannot certify attack workload");
        auto failed_attack=activity;
        for(size_t pos=0;(pos=failed_attack.find("ok=1",pos))!=std::string::npos;) failed_attack.replace(pos,4,"ok=0");
        Check(!ScanActivityObserved(failed_attack),"failed game attack registration cannot certify workload");
        const auto noisy=Summarize(base,{Measurement(122,7),Measurement(100,9)},90);
        const auto recovery=next({noisy});
        Check(!noisy.reliable && recovery && recovery->quality<base.quality,
              "noisy confirmation retries at lower cost without promoting uncertain measurements");

        // Independent performance models: enumerate the feasible floor, then drive the
        // production search with GPU/CPU limits, refresh rates and startup costs.
        unsigned scenarios=0, feasible=0, found=0;
        for(int target:{60,72,80,90,120,144}) for(double gpu100:{4.,8.,12.,18.,26.,38.,52.,72.,96.})
        for(double cpu:{60.,80.,95.,110.,130.,160.,200.,260.}) for(double run_seconds:{42.,59.}) {
            const auto measure=[&](const Candidate& c) {
                const double ratio=c.graphics[2] ? (c.graphics[3]==2?1.:c.graphics[3]==1?.58/(2./3.):.5/(2./3.)) : 1.5;
                const bool dibr=c.stereo==StereoPreset::Dibr;
                const double gpu=gpu100*std::pow((100+c.graphics[1])/100.0*ratio,2)*(dibr?.55:1.);
                return Measurement(std::min(1000/gpu,cpu*(dibr?1.3:1.)),gpu);
            };
            const auto at_floor=measure(Configuration(50,1));
            const auto at_dibr_floor=measure(Configuration(50,1,StereoPreset::Dibr));
            const bool possible=Summarize(base,{at_floor,at_floor},target).meets_target ||
                                Summarize(base,{at_dibr_floor,at_dibr_floor},target).meets_target;
            std::vector<Result> history;
            unsigned runs=0;
            while(runs<12) {
                const auto chosen=Recommend(history);
                if(chosen && history[*chosen].meets_target) break;
                auto c=next(history,target,CanTryBalanced(runs*run_seconds,run_seconds,history));
                if(!c) break;
                const double elapsed=runs*run_seconds;
                if(runs && elapsed+2*run_seconds*1.1>QuickScanHardSeconds)
                    if(const auto best=Recommend(history,true)) c=history[*best].candidate;
                if(runs && elapsed+run_seconds*1.1>QuickScanHardSeconds) break;
                Check(c->graphics[1]>=-50 && c->graphics[1]<=10,"all search outputs stay within supported bounds");
                CheckAutomaticPreset(*c, history);
                auto it=std::find_if(history.begin(),history.end(),[&](const auto& r){return r.candidate.id==c->id;});
                auto samples=it==history.end()?std::vector<Sample>{}:it->repeats;
                samples.push_back(measure(*c));
                const auto result=Summarize(*c,samples,target);
                if(it==history.end()) history.push_back(result); else *it=result;
                ++runs;
            }
            Check(runs<=QuickScanMaxRuns,"every simulated scan respects attempt limit");
            const auto winner=Recommend(history);
            if(winner && history[*winner].meets_target) {
                const auto& result=history[*winner];
                Check(result.reliable && result.repeats.size()>=2,"recommendation has repeated evidence");
                Check(result.fps>=target*RequiredReserve && result.gpu_ms<=1000.0/(target*RequiredReserve),"recommendation retains real reserve");
                ++found;
            }
            if(possible) ++feasible;
            if(possible && !(winner && history[*winner].meets_target)) {
                std::cout<<"Miss: target "<<target<<" GPU "<<gpu100<<" CPU "<<cpu<<" run "<<run_seconds<<":";
                for(const auto& r:history) std::cout<<" "<<r.candidate.id<<"="<<r.fps;
                std::cout<<'\n';
            }
            ++scenarios;
        }
        std::cout<<scenarios<<" simulated scans; "<<found<<" comfortable results / "<<feasible<<" feasible models\n";
        Check(found==feasible,"bounded search finds comfortable values for every feasible model in this matrix");
        ReducedEffectsOffer();
        BalancedFallbacks();
        SameSpeedAcrossPresets();
        LongScanProviderFallbacks();
        WholeScans();
        std::cout<<checks<<" performance strategy checks passed\n";
    } catch(const std::exception& e) {std::cerr<<"FAILED: "<<e.what()<<'\n';return 1;}
}
