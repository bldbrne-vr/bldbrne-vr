// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
#include "../core.h"
#include "../first_run.h"
#include "core/vr/provider_files.h"
#include "../mods.h"
#include "../controls_guide.h"
#include "../benchmark.h"
#include "common/addon_content.h"
#include "core/vr/vr_ini.h"
#include "core/vr/play_style.h"
#include <iostream>
#include <nlohmann/json.hpp>

// Validate everything before the frontend writes any files. stdin/stdout are JSON, so
// Unicode paths and game metadata never become shell commands.
int main() try {
    using namespace Launcher;
    using Json = nlohmann::json;
    const Json request = Json::parse(std::cin);
    const auto action = request.value("action", std::string("play"));
    if (action == "hardware" || action == "initial-graphics") {
        const auto hw = ReadSystem(request.value("gpu_uuid", std::string{}));
        const auto base = fs::read_symlink("/proc/self/exe").parent_path();
        const bool dlss = hw.IsRtx() &&
            fs::is_regular_file(base/"dlss"/VR::ProviderFiles::Dlss) && fs::is_regular_file(base/"dlss"/VR::ProviderFiles::Ngx);
        const bool fsr4 = hw.fsr4_supported && fs::is_regular_file(base/"fsr4"/VR::ProviderFiles::Fsr4) &&
            fs::is_regular_file(base/"fsr4/fsr4_shaders/LICENSE-FSR4-v07.txt");
        const bool fsr31 = hw.fsr31_supported && fs::is_regular_file(base/"fsr31"/VR::ProviderFiles::Fsr31);
        if (action == "initial-graphics") {
            const auto ini = request.at("ini").get<std::string>();
            const auto fields = StartupGraphics(hw);
            std::vector<VR::Ini::Edit> edits;
            // Independent of the GPU and installed upscalers. Older frontends
            // without a data path keep the runtime fallback.
            if (ini.empty() && request.contains("data_root") &&
                FreshPlayerData(request.at("data_root").get<std::string>()))
                edits = NewPlayerAssists();
            std::string upscaler;
            bool reduced_shadows = false;
            if (!hw.gpu.empty() && !VR::Ini::ValueOf(ini, "graphics_config") &&
                !(fields[2] == 1 && !dlss) && !(fields[2] == 3 && !fsr31) && fields[2] != 4) {
                const bool light = StartupFoveation(hw) == 3 && !VR::Ini::ValueOf(ini,"foveation");
                if (fields != DefaultGraphics) {
                    edits.push_back({"graphics_config", GraphicsText(fields)});
                    const bool use_dlss = fields[2] == 1;
                    upscaler = std::string(use_dlss ? "DLSS " : "FSR 3.1.5 ") +
                               PresetName(fields[use_dlss ? 3 : 4]) +
                               (light ? " with Light foveation" : "");
                }
                if (light)
                    edits.push_back({"foveation","3"});
                reduced_shadows = StartupReducedShadows(hw) && !VR::Ini::ValueOf(ini,"shadows_far");
                if (reduced_shadows)
                    edits.push_back({"shadows_far","reduced"});
            }
            std::cout << Json{{"ini", VR::Ini::ApplyEdits(ini, edits)}, {"upscaler", upscaler},
                              {"reduced_shadows", reduced_shadows}, {"multiple_gpus", hw.multiple_gpus},
                              {"gpu_uuid", hw.gpu_uuid}}.dump();
            return 0;
        }
        std::cout << Json{{"dlss",dlss}, {"fsr4",fsr4}, {"fsr31",fsr31}, {"auto_layers",hw.auto_layers}, {"amd",hw.amd}, {"nvidia",hw.nvidia}, {"gpu", hw.gpu}, {"driver", hw.driver}, {"vram", hw.vram},
            {"multiple_gpus", hw.multiple_gpus}, {"gpu_uuid", hw.gpu_uuid},
            {"ram", hw.ram}, {"multiview_limited", hw.multiview_limited},
            {"base_vr_lighting", BaseVrLighting(hw)},
            {"auto_stereo", StartupStereo(hw) == StereoPreset::Native ? "Native stereo" : "DIBR"}}.dump();
        return 0;
    }
    if (action == "apply-scan" || action == "scan-preview") {
        Benchmark::Candidate choice;
        const std::string graphics = request.at("graphics");
        choice.graphics = ParseGraphics(graphics);
        choice.stereo = request.at("native").get<bool>() ? StereoPreset::Native : StereoPreset::Dibr;
        choice.upscale_focus = request.at("focus");
        choice.light_foveation = request.value("light_foveation", false);
        choice.reduced_effects = request.value("reduced_effects", false);
        const int hz = request.at("hz");
        if (!ValidGameRefreshHz(hz) || GraphicsText(choice.graphics) != graphics ||
            choice.graphics[2] > 3 || choice.upscale_focus < 0 || choice.upscale_focus > 3)
            throw std::runtime_error("Invalid scan recommendation.");
        if (action == "scan-preview") {
            Profile profile;
            const std::string rate=request.at("before_hz"), stereo=request.at("before_stereo");
            profile.follow_headset=rate=="Auto";
            profile.refresh_hz=profile.follow_headset ? 90 : std::stoi(rate);
            profile.stereo=stereo=="Auto" ? StereoChoice::Auto : stereo=="DIBR" ? StereoChoice::Dibr : StereoChoice::Native;
            const auto ini=request.at("ini").get<std::string>();
            std::cout << Json{{"in_use",Benchmark::SettingsInUse(profile,ini,choice,hz)}}.dump();
            return 0;
        }
        std::cout << Json(VR::Ini::ApplyEdits(request.at("ini").get<std::string>(), Benchmark::SettingEdits(choice, hz))).dump();
        return 0;
    }
    if (action == "scan-config") {
        const std::string ini = request.at("ini");
        const int hz = request.at("hz").get<int>();
        const fs::path game = request.at("game").get<std::string>();
        const auto preset = request.at("native").get<bool>() ? StereoPreset::Native : StereoPreset::Dibr;
        Benchmark::Candidate choice;
        choice.light_foveation = request.value("light_foveation", false);
        choice.reduced_effects = request.value("reduced_effects", false);
        const auto picture = Benchmark::CandidatePicture(Benchmark::PictureSettings(ini), choice);
        const auto measured = Benchmark::ScanIni(LaunchIni("", preset, hz), picture,
                                                 Benchmark::ScanFrameHooks(ini), request.at("graphics").get<std::string>(),
                                                 request.value("focus", 0), hz);
        std::cout << Json{{"ini", measured},
            {"patch", Benchmark::UncapPatch(request.at("patch"))},
            {"script", Benchmark::ScanInput()}, {"save_folder", SaveDataFolder(ResolveGameFiles(game / "eboot.bin").metadata)}}.dump();
        return 0;
    }
    if (action == "scan-result") {
        using namespace Benchmark;
        const auto& h = request.at("headset");
        const Headset headset{h.at("name"), h.at("width"), h.at("height"),
                              h.at("max_width"), h.at("max_height"), h.at("refresh_hz")};
        const auto hw = request.value("hardware", Json::object());
        SystemInfo system{};
        system.nvidia = hw.value("dlss",false);
        system.vram = hw.value("vram", uint64_t{});
        system.multiview_limited = hw.value("multiview_limited", false);
        system.auto_dibr = hw.value("auto_stereo", std::string{}) == "DIBR";
        std::vector<Candidate> candidates;
        for (const auto& run : request.at("runs")) {
            const auto& item = run.at("candidate");
            if (std::any_of(candidates.begin(), candidates.end(), [&](const auto& c) { return c.id == item.at("id").get<std::string>(); }))
                continue;
            Candidate c;
            c.id = item.at("id");
            c.label = item.at("label");
            c.stereo = item.at("native").get<bool>() ? StereoPreset::Native : StereoPreset::Dibr;
            c.graphics = ParseGraphics(item.at("graphics").get<std::string>());
            c.upscale_focus = item.value("focus", 0);
            c.light_foveation = item.value("light_foveation", false);
            c.reduced_effects = item.value("reduced_effects", false);
            c.model = item.value("model", std::string("builtin"));
            c.quality = item.value("quality", Rank(c.stereo, c.graphics[1]+100, c.graphics[2],
                                                 c.graphics[c.graphics[2]>=2?4:3], c.light_foveation));
            candidates.push_back(std::move(c));
        }
        std::vector<Result> results;
        for (const auto& c : candidates) {
            std::vector<Sample> samples;
            for (const auto& run : request.at("runs")) {
                if (run.at("id") != c.id) continue;
                const fs::path path = run.at("log").get<std::string>();
                std::ifstream file(path, std::ios::binary);
                if (!file || fs::file_size(path) > (64ull << 20))
                    throw std::runtime_error("Invalid measurement log.");
                const std::string log{std::istreambuf_iterator<char>(file), {}};
                const auto range = SelectMeasurementRange(log);
                double other = std::numeric_limits<double>::quiet_NaN();
                if (range) {
                    const Json* first = nullptr;
                    const Json* last = nullptr;
                    for (const auto& sample : run.at("cpu"))
                        if (sample[0] >= range->begin && sample[0] <= range->end) {
                            if (!first) first = &sample;
                            last = &sample;
                        }
                    if (first && last != first) {
                        const double dt = (*last)[1].get<double>() - (*first)[1].get<double>();
                        if (dt > 0) other = std::max(0., ((*last)[2].get<double>() - (*first)[2].get<double>()) / dt);
                    }
                }
                auto sample = Analyze(log, headset, c, other);
                if (sample.valid && (!run.at("completed").get<bool>() || !ScanActivityObserved(log))) {
                    sample.valid = false;
                    sample.reason = "Scan stopped early or measured movement and attacks were missing.";
                }
                samples.push_back(std::move(sample));
            }
            if (!samples.empty()) results.push_back(Summarize(c, samples, request.at("hz")));
        }
        Json output = Json::array();
        for (const auto& result : results) output.push_back(ToJson(result));
        const auto best = Recommend(results);
        auto provisional = Recommend(results, true);
        Json reply{{"results", output}, {"recommended", best ? Json(results[*best].candidate.id) : Json(nullptr)}};
        if (request.contains("thorough")) {
            reply["budget_seconds"] = request.at("thorough").get<bool>()
                ? LongScanBudgetSeconds : QuickScanHardSeconds;
            const int hz = request.at("hz");
            const bool lighter = LighterFoveationPossible(request.value("ini", std::string{}));
            std::optional<Candidate> next;
            if (request.at("thorough").get<bool>()) {
                const double elapsed = request.value("elapsed_seconds", 0.0);
                const auto attempts = request.at("runs").size();
                const double estimate = attempts && elapsed > 0 ? elapsed / attempts : 65.0;
                if (attempts && !CanStartLongPairs(elapsed, estimate)) {
                    reply["time_limited"] = true;
                } else {
                    next = NextCandidate(system, system.nvidia, hw.value("fsr4",false), results, hz,
                                         hw.value("fsr31",false), &headset, lighter, LongScanOrder(elapsed, estimate));
                }
            } else {
                next = NextQuickCandidate(system, system.nvidia, hw.value("fsr4",false), results, hz,
                                          CanTryBalanced(request.value("elapsed_seconds", 0.0),
                                                         request.value("estimated_run", 65.0), results),
                                          hw.value("fsr31",false), &headset, lighter);
            }
            reply["provisional"] = provisional ? Json(results[*provisional].candidate.id) : Json(nullptr);
            reply["next"] = nullptr;
            if (next) reply["next"] = {{"quality",next->quality}, {"model", next->model}, {"focus", FoveatedUpscaleAvailable(next->graphics,next->stereo)?ScanFoveatedUpscale:0}, {"id", next->id}, {"label", next->label}, {"graphics", GraphicsText(next->graphics)},
                                       {"native", next->stereo == StereoPreset::Native},
                                       {"light_foveation", next->light_foveation},
                                       {"reduced_effects", request.value("reduced_effects", false)}};
        }
        std::cout << reply.dump();
        return 0;
    }
    if (action == "scan-candidates") {
        Json choices = Json::array();
        for (const auto& c : Benchmark::Candidates(SystemInfo{}, false, false, false))
            choices.push_back({{"id", c.id}, {"label", c.label}, {"graphics", GraphicsText(c.graphics)},
                               {"native", c.stereo == StereoPreset::Native}});
        std::cout << choices.dump();
        return 0;
    }
    if (action == "graphics") {
        const std::string ini = request.at("ini");
        auto fields = ParseGraphics(VR::Ini::ValueOf(ini, "graphics_config"));
        if (request.contains("fields")) {
            const auto next=request.at("fields").get<GraphicsFields>();
            const auto serialized=GraphicsText(next);
            if(ParseGraphics(serialized)!=next || (next[2]==4 && fields[2]!=4) || (next[5] && !fields[5]))
                throw std::runtime_error("Invalid or unavailable graphics configuration.");
            const std::optional<std::string> value=next==DefaultGraphics ? std::nullopt : std::optional(serialized);
            std::cout << Json(MigrateIni(ini,{{"graphics_config",value}})).dump();
        } else if (request.contains("scale")) {
            const int scale = request.at("scale");
            if (scale < -50 || scale > 50) throw std::runtime_error("Invalid render scale.");
            const int provider = request.value("provider",fields[2]);
            const int preset = request.value("preset",fields[3]);
            if (provider < 0 || (provider > 3 && provider != fields[2]) || preset < 0 || preset > 5) throw std::runtime_error("Unsupported upscaler or profile.");
            fields[1] = scale;
            if (provider != fields[2] || request.value("replace_neural", false)) fields[5] = 0;
            fields[2] = provider;
            if (provider) fields[provider == 1 ? 3 : 4] = preset;
            std::cout << Json(MigrateIni(ini, {{"graphics_config", GraphicsText(fields)}})).dump();
        } else {
            std::cout << Json{{"fields",fields}, {"scale",fields[1]}, {"provider",fields[2]}, {"neural",fields[5]}, {"preset",fields[fields[2] >= 2 ? 4 : 3]}}.dump();
        }
        return 0;
    }
    if (action == "settings") {
        Json rows = Json::array();
        const std::string ini = request.at("ini");
        const auto lookup = [&](const std::string& key) { return VR::Ini::ValueOf(ini, key); };
        const auto style = VR::PlayStyle::Parse(request.value("style", lookup("play_style").value_or("motion")))
            .value_or(VR::PlayStyle::Style::Motion);
        for (const auto& row : Settings()) {
            Json current = Json::array();
            size_t forced_count = 0;
            for (const auto& key : row.keys) {
                auto value = ChoiceOverride(key, lookup(key));
                if (const auto forced = VR::PlayStyle::ForcedValue(style, key)) {
                    value = std::string(*forced);
                    ++forced_count;
                }
                current.push_back(value ? Json(*value) : Json(nullptr));
            }
            const bool locked = forced_count != 0 && (row.Number() || forced_count == row.keys.size());
            Json options = Json::array();
            for (const auto& option : row.options) {
                if (option.ini_only) continue;
                auto values = option.values;
                bool allowed = true;
                if (forced_count && !locked) {
                    for (size_t j = 0; j < row.keys.size(); ++j) {
                        const auto forced = VR::PlayStyle::ForcedValue(style, row.keys[j]);
                        if (!forced) continue;
                        if (values[j] == Keep || !SameValue(std::string(*forced), values[j])) {
                            allowed = false;
                            break;
                        }
                        values[j] = Keep; // an edit preserves the player's motion setting
                    }
                }
                if (allowed)
                    options.push_back({{"label", option.label}, {"values", std::move(values)}});
            }
            const auto words = row.id ? ControlsGuide::RowWords(row.id, ControlsGuide::Platform::Quest, lookup)
                                      : ControlsGuide::RowText{};
            rows.push_back({{"locked", locked}, {"current", current}, {"category", row.category},
                            {"label", words.label.empty() ? row.label : words.label},
                            {"help", words.help.empty() ? row.help : words.help},
                            {"keys", row.keys}, {"options", options}, {"min", row.min},
                            {"max", row.max}, {"step", row.step}, {"scale", row.scale},
                            {"fallback", row.fallback}, {"zero", row.zero ? row.zero : ""}});
        }
        std::cout << rows.dump();
        return 0;
    }
    if (action == "migrate-style") {
        const std::string ini = request.at("ini");
        const auto style = VR::PlayStyle::Parse(request.at("style").get<std::string>());
        if (style && *style != VR::PlayStyle::Style::Motion && !VR::Ini::ValueOf(ini, "play_style"))
            std::cout << Json(VR::Ini::ApplyEdits(ini, {{"play_style", VR::PlayStyle::Name(*style)}})).dump();
        else
            std::cout << Json(ini).dump();
        return 0;
    }
    if (action == "edit") {
        const std::string original = request.at("ini");
        std::vector<VR::Ini::Edit> edits;
        for (const auto& [key, value] : request.at("values").items()) {
            edits.push_back({key, value.is_null() ? ResetValue(key) : std::optional(value.get<std::string>())});
            if (value.is_null())
                for (const auto& legacy : ResetAlsoRemoves(key, VR::Ini::ValuesOf(original, "melee_stamina")))
                    edits.push_back({legacy, std::nullopt});
        }
        std::cout << Json(MigrateIni(request.at("ini").get<std::string>(), edits)).dump();
        return 0;
    }
    if (action == "scan-timing") {
        std::cout << Json(Benchmark::ScanFrameHooks(request.at("ini").get<std::string>())).dump();
        return 0;
    }
    if (action == "picture-settings") {
        std::cout << Json(Benchmark::PictureSettings(request.at("ini"))).dump();
        return 0;
    }
    if (action == "same-scan-picture") {
        using namespace Benchmark;
        std::cout << Json(SameScanPicture(request.at("measured").get<PictureLines>(),
                                         request.at("current").get<PictureLines>(),
                                         request.value("light_foveation", false),
                                         request.value("reduced_effects", false))).dump();
        return 0;
    }
    if (action == "controls" || action == "diagram" || action == "guide") {
        const int index = request.at("controller");
        if (index < 0 || index >= ControlsGuide::PlatformCount)
            throw std::runtime_error("Unknown controller.");
        const auto platform = static_cast<ControlsGuide::Platform>(index);
        const std::string ini = request.at("ini");
        const auto value = [&](const std::string& key) { return VR::Ini::ValueOf(ini, key); };
        if (action == "diagram") {
            Json buttons = Json::array();
            for (const auto& b : ControlsGuide::Diagram(platform, value, request.value("menus", false),
                                                       request.value("runtime", std::string{}))) {
                buttons.push_back({{"right", b.right}, {"x", b.x / 240}, {"y", b.y / 440},
                    {"control", b.line.control}, {"title", b.line.title}, {"help", b.line.help}, {"sub", b.line.sub}});
            }
            std::cout << buttons.dump();
            return 0;
        }
        Json guide = Json::array();
        std::ostringstream text;
        const auto show = [&](const auto& sections) {
            for (const auto& section : sections) {
                if (action == "guide") {
                    Json rows = Json::array();
                    for (const auto& line : section.lines)
                        rows.push_back({{"title",line.title},{"control",line.control},{"sub",line.sub},
                                        {"help",line.help},{"words",line.words}});
                    guide.push_back({{"title",section.title},{"rows",std::move(rows)}});
                    continue;
                }
                text << section.title << '\n' << section.note << '\n';
                for (const auto& line : section.lines) {
                    if (!line.control.empty()) text << line.control << " — ";
                    text << line.title << "  " << line.sub << '\n' << line.help << '\n';
                }
                text << '\n';
            }
        };
        show(ControlsGuide::Controls(platform, value, request.value("runtime", std::string{})));
        show(ControlsGuide::Interactions(platform, value, request.value("runtime", std::string{})));
        std::cout << (action == "guide" ? guide : Json(text.str())).dump();
        return 0;
    }
    const fs::path game = request.at("game").get<std::string>();
    if (!fs::is_directory(game))
        throw std::runtime_error("Choose the extracted game folder first.");
    const auto exe = game / "eboot.bin";
    if (action == "game-executable") {
        std::cout << Json(ResolveGameFiles(exe).executable.string()).dump();
        return 0;
    }
    const auto root = Mods::GameRoot(exe);
    if (action != "play" && action != "inspect") {
        if (!fs::is_regular_file(exe) && !fs::is_regular_file(ResolveGameFiles(exe).executable))
            throw std::runtime_error("Choose the game folder first.");
        Json reply = Json::array();
        const bool detailed = request.value("details",false);
        std::optional<Mods::Package> selection;
        const Mods::Options options{request.value("mode", std::string{}), request.value("position", -1)};
        if (action == "import" || action == "select-zip") {
            const fs::path zip = request.at("zip").get<std::string>();
            if (action == "import" && detailed) {
                const auto preview = Mods::PreviewZip(zip);
                if (preview.NeedsChoice()) {
                    std::cout << Json{{"zip",zip.string()}, {"folders",preview.folders},
                                      {"bbhost_folders",preview.bbhost_folders},
                                      {"token",preview.token}, {"skipped",preview.skipped}}.dump();
                    return 0;
                }
            }
            selection=Mods::Import(root,zip,request.value("token",std::string{}),request.value("folder",size_t{}));
        } else if (action != "list") {
            const fs::path path = request.at("package").get<std::string>();
            const auto packages = Mods::List(root);
            const auto it = std::find_if(packages.begin(), packages.end(),
                [&](const auto& item) { return item.path == path; });
            if (it == packages.end()) throw std::runtime_error("The mod list changed. Refresh it.");
            if (action == "remove") Mods::Remove(root, *it);
            else if (action == "review") selection=*it;
            else if (action == "toggle" || action == "apply-order") {
                Mods::Report report{};
                report.overrides = request.at("overrides").get<std::vector<std::string>>();
                report.has_file_list = request.at("has_file_list");
                report.options = options;
                report.reviewed = request.value("reviewed", std::string{});
                if (action == "apply-order") {
                    Mods::Apply(root, *it, report);
                    selection = *it;
                } else selection=Mods::Toggle(root,*it,report);
            } else throw std::runtime_error("Unknown mod operation.");
        }
        Json review;
        if (selection && (detailed || action=="review")) {
            Mods::Report report;
            try { report=Mods::Scan(root,*selection,action=="review" ? options : Mods::Options{}); }
            catch(const std::exception& e) {
                if(!detailed) throw;
                report.conflicts.emplace_back(e.what());
            }
            review={{"files",report.files},{"shared",report.shared},{"conflicts",report.conflicts},
                    {"bbhost_extras",report.bbhost_extras},
                    {"overrides",report.overrides},{"has_file_list",report.has_file_list},
                    {"cautions",report.cautions},{"warnings",report.warnings},{"resolved",report.resolved},{"reviewed",report.reviewed},
                    {"mode",report.options.mode},{"position",report.options.position},
                    {"positions",report.positions},{"pending",report.pending},
                    {"priority_changed",report.priority_changed}};
            if(!detailed) { std::cout << review.dump(); return 0; }
        }
        for (const auto& package : Mods::List(root))
            reply.push_back({{"path", package.path.string()}, {"enabled", package.enabled},
                             {"unfinished", package.Interrupted()}});
        if (detailed) {
            Json result{{"packages",std::move(reply)},{"selected",nullptr}};
            if(selection) {
                result["selected"]=selection->path.string();
                result["review"]=std::move(review);
            }
            std::cout << result.dump();
        } else std::cout << reply.dump();
        return 0;
    }
    const auto files = ResolveGameFiles(exe);
    const auto version = CheckGameBuild(files);
    // The CLI requires an existing path. Passing the directory lets the runtime
    // resolve eboot.bin within the mount, including a sibling update or mixed case.
    const auto launch_path = fs::is_regular_file(exe) ? exe : game;
    const std::string title = Common::Addons::SfoText(files.metadata, "TITLE_ID").value_or("");
    const fs::path user = request.at("user").get<std::string>();
    const std::string config = request.at("config");
    const auto general = config.empty() ? Json::object() :
        Json::parse(config).value("General", Json::object());
    const std::string home = general.value("home_dir", std::string{});
    fs::path configured = general.value("addon_install_dir", std::string{});
    if (!configured.empty() && configured.is_relative())
        configured = user.parent_path() / configured; // runtime working directory
    const auto requested = request.value("dlc", std::string{});
    const auto dlc = Common::Addons::Find(game, requested.empty() ? fs::path{} : fs::absolute(requested),
        configured, user / "addcont", title,
        Common::Addons::OldHuntersLabel);
    const bool found = (title == Common::Addons::OldHuntersBuiltInTitle && BundledOldHunters(game)) ||
        std::any_of(dlc.scan.entries.begin(), dlc.scan.entries.end(), [](const auto& entry) {
            return entry.label == Common::Addons::OldHuntersLabel;
        });
    if (action == "inspect") {
        std::cout << Json{{"title", title}, {"version", version}, {"dlc_found", found},
                          {"launch_path", launch_path.string()}, {"source", files.source},
                          {"executable", files.executable.string()},
                          {"metadata", files.metadata.string()}, {"enabled_mods", Mods::EnabledCount(root)},
                          {"addon_root", dlc.scan.entries.empty() ? std::string{} : dlc.root.string()}}.dump();
        return 0;
    }
    const bool bypass_mods = request.value("bypass_mods", false);
    Mods::CheckForLaunch(root, {}, bypass_mods);
    const int hz = request.at("hz");
    const bool native = request.at("native");
    auto patch = PatchIntelSfx(PatchForVersion(request.at("patch"), version), files.executable, request.value("sfx", true));
    patch = PatchNonAggro(patch, request.value("non_aggro", false));
    if (hz != 90) patch = PatchFrameRate(patch, hz);
    auto ini = LaunchIni(request.at("ini"), native ? StereoPreset::Native : StereoPreset::Dibr,
                               hz, request.at("follow"), request.at("mirror"));
    if (request.contains("style")) {
        const std::string style = request.at("style");
        if (style != "motion" && style != "gamepad_first" && style != "gamepad_third")
            throw std::runtime_error("Invalid play style.");
        ini = VR::Ini::ApplyEdits(ini, {{"play_style", style}});
    }
    Json env = Json::object();
    if (bypass_mods) env["VR_SKIP_MANAGED_MODS"] = "1";
    const std::string views = request.value("views", std::string("auto"));
    if (views == "multiview" || views == "layers") env["VR_NATIVE_VIEWS"] = views;
    if (request.value("free_camera", false)) env["VR_FREE_CAMERA"] = "1";
    if (request.at("mirror").get<bool>() && request.value("mirror_stabilization", false))
        env["VR_MIRROR_STABILIZE"] = "1";
    for (const auto* entry : RendererEnvironment) {
        std::wstring_view wide(entry);
        const std::string text(wide.begin(), wide.end()); // preset keys and values are ASCII
        if (!native && text.starts_with("VR_NATIVE_")) continue;
        const auto sep = text.find('=');
        env[text.substr(0, sep)] = text.substr(sep + 1);
    }
    if (native) env["VR_NATIVE_IPD"] = "auto";
    env["VR_S1_DRS"] = VR::Ini::ValueOf(ini, "dynamic_resolution") == "0" ? "0" : "1";
    std::optional<fs::path> addons;
    if (!dlc.scan.entries.empty()) addons = dlc.root;
    std::cout << Json{{"env", env}, {"patch", patch}, {"ini", ini}, {"config",
        LaunchConfig(config, home.empty() ? user / "home" : fs::path(home), hz, addons)},
        {"launch_path", launch_path.string()}, {"dlc_found", found}}.dump();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
