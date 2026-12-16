// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// The Tk host owns the window, platform dialogs and background jobs. This child
// draws the same ImGui controls as Windows and returns user actions to that host.
#include "../core.h"
#include "../benchmark.h"
#include "../controls_guide.h"
#include "../mods.h"
#include "core/vr/card_tier.h"
#include "core/vr/graphics_resolution.h"
#include "core/vr/headset_panels.h"
#include "core/vr/mirror_world.h"
#include "core/vr/play_style.h"
#include "headset_panel.h"
#define GL_GLEXT_PROTOTYPES
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include "../controller_diagram.h"
#include <imgui_impl_opengl3.h>
#include <imgui_stdlib.h>
#include <imgui_internal.h>
#include <strings.h>
#include <GL/glx.h>
#include <X11/extensions/shape.h>
#undef Below
#undef Status
#include <chrono>

using namespace Launcher;
using Json = nlohmann::json;
namespace {
float scale = 1;
float S(float n) { return n*scale; }
ImVec4 gold{.70f,.65f,.54f,1}, muted{.62f,.63f,.62f,1};
ImFont *heading_font, *brand_font, *logo_font, *display_font, *italic_font, *launch_font,
       *sidebar_nav_font, *sidebar_tag_font, *dialog_font;
#include "../ui_style.inl"
#include "../ui_framed_list.inl"

struct Pages {
    HunterTheme::Art theme_art;
    AssetDevice artwork_root;
    AssetDevice* ArtDevice() { return &artwork_root; }
    Profile profile;
    SystemInfo system;
    struct { bool dlss{}, fsr4{}, fsr31{}, fsr41{}, dlss5{}; } providers;
    GraphicsFields graphics = DefaultGraphics;
    std::optional<HeadsetRequest> known;
    Json state, actions = Json::array();
    int page{}, repaint{}, frame_rate_draft{90}, benchmark_hz{90};
    bool running{}, profile_pending{}, reveal_play_setup{}, game_folder_needed{true},
         open_perf_scan{}, benchmark_auto_hz{true}, benchmark_thorough{},
         benchmark_headset{}, benchmark_cancel{}, frame_rate_editing{};
    static constexpr bool preview=false, pending_game_launch=false;
    static constexpr const char* PendingStatus = "Changes will be saved when you press Save or Launch.";
    struct { bool active{}; bool valid() const { return active; } } benchmark_task;
    std::string status, setup_issue, ini;
    bool Busy() const { return benchmark_task.active || state.value("verifying",false) || state.value("modding",false) || state.value("detecting",false); }
    bool Working() const { return Busy(); }
    void RequireStopped() { if(running || Busy()) throw std::runtime_error("Close the game or scan first."); }
    template<class F> void Try(F f) { try { f(); } catch(const std::exception& e) { status=e.what(); } }
    void Send(std::string action, Json data=nullptr) {
        actions.push_back({{"action",std::move(action)},{"data",std::move(data)}});
    }
    void SaveUiProfile(const Profile& p) {
        Send("profile", {{"stereo",p.stereo==StereoChoice::Auto?"Auto":p.stereo==StereoChoice::Dibr?"DIBR":"Native stereo"},
            {"views",p.native_views==NativeViews::Auto?"auto":p.native_views==NativeViews::Layers?"layers":"multiview"},
            {"hz",p.follow_headset?"Auto":std::to_string(p.refresh_hz)},{"headset",p.headset},
            {"free_camera",p.free_camera},{"non_aggro",p.non_aggro},{"sfx",p.intel_sfx_workaround}});
    }
    void ChooseGameFolder() { Send("browse","game"); }
    void SaveChange() { Send("profile",{{"game",profile.game}}); profile_pending=false; }
    void ValidatePlaySetup() {
        const bool inspected = state.at("options").at("game") == profile.game;
        game_folder_needed = !inspected || !state.value("verified",false);
        setup_issue = game_folder_needed ? (inspected ? state.value("inspection",std::string{}) : "Check the selected game folder.") : "";
        if(game_folder_needed && setup_issue.empty()) setup_issue="Choose the extracted Bloodborne folder.";
    }
    void HuntStatus() {
        DrawHuntStatus(!game_folder_needed && !running && !Busy(),
            running?"The hunt is in progress":state.value("modding",false)?"Updating the mod library":Busy()?"PERF SCAN is busy":
            game_folder_needed?"Game folder needed":"Ready to play",state.at("version").get_ref<const std::string&>().c_str());
    }
    const HeadsetRequest* KnownHeadset() const { return known ? &*known : nullptr; }
    std::optional<GraphicsFields> draft;
    std::string draft_ini,search;
    Json extra_edits=Json::object();
    int category=0;
    void ClearDraft() { draft.reset(); extra_edits=Json::object(); draft_ini.clear(); }
    void MarkDraft() { if(!HasUiEdits()) draft_ini=ini; }
    auto PendingGraphics() const { return draft.value_or(graphics); }
    auto Available() const { return providers; }
    void SetGraphics(const GraphicsFields& f) {
        MarkDraft();
        draft=f==graphics ? std::nullopt : std::optional(f);
    }
    Json DraftPayload(bool launch) const {
        return {{"original",draft_ini},{"fields",PendingGraphics()},{"graphics_changed",bool(draft)},
            {"edits",extra_edits},{"launch",launch}};
    }
    void SaveDraft(bool launch) { Send("save-graphics",DraftPayload(launch)); }
    void StartGame(bool bypass_mods = false) {
        if (HasUiEdits()) {
            auto data = DraftPayload(true);
            data["bypass_mods"] = bypass_mods;
            Send("save-graphics", std::move(data));
        } else Send(bypass_mods ? "play-without-mods" : "launch");
    }
    void RefreshPlayDlc() {} // The host validates DLC whenever the game or DLC path changes.
    bool PlayDlcFound() const { return state.value("dlc_found", false); }
    int PlayModCount() const { return state.value("enabled_mods", -1); }
    const char* ScannedHeadset() const {
        return benchmark_headset && known ? known->system.c_str() : nullptr;
    }
    void ApplyFittingScale(const GraphicsFields& scaled, VR::Graphics::Extent) {
        Try([&] {
            RequireStopped();
            const bool editing=HasUiEdits();
            SetGraphics(scaled);
            if (!editing) SaveDraft(false);
        });
    }
#include "../ui_resolution_warning.inl"
    std::string new_player_upscaler;
    bool new_player_shadows_reduced{};
    std::optional<std::string> Value(const std::string& key) {
        if(auto it=extra_edits.find(key); it!=extra_edits.end())
            return it->is_string() ? std::optional(it->get<std::string>()) : std::nullopt;
        return VR::Ini::ValueOf(ini,key);
    }
    void OptionalSetup() {
        bool mirror = state.at("options").at("mirror");
        if (WideMirrorOption(mirror)) Send("profile",{{"mirror",mirror}});
        bool stabilize = state.at("options").value("mirror_stabilization", false);
        if (MirrorStabilizationOption(stabilize, mirror))
            Send("profile", {{"mirror_stabilization", stabilize}});
        Hint(state.value("inspection",std::string{}).c_str());
        const auto& dlc=state.at("options").at("dlc").get_ref<const std::string&>();
        if(!dlc.empty()) Hint(dlc.c_str());
        if (!dlc.empty() || (state.value("verified", false) && !state.value("dlc_found", false))) {
            if (Button(dlc.empty() ? "Choose separate DLC folder" : "Change DLC folder"))
                Send("browse","dlc");
            if (!dlc.empty()) {
                ImGui::SameLine();
                if (Button("Use automatic detection")) Send("profile",{{"dlc",""}});
            }
        }
        if(Button("Save location and backups")) Send("saves");
        if(Button("Open system modules folder")) Send("modules");
    }
    std::string xr_runtime;
#include "../ui_system_cards.inl"
    void StatusCards() { DrawStatusCards("Start your Linux OpenXR runtime and connect your headset."); }
    void TextureUpgrades() { if(Button("Sharper skies and weapons")) Send("textures"); }
#include "../ui_settings_navigation.inl"
#include "../ui_settings_search.inl"
#include "../ui_extras.inl"
#include "../ui_online.inl"
    void DetectBenchmarkHeadset() { Send("detect"); }
    void StartScan() { Send("scan",{{"hz",benchmark_auto_hz?"Auto":std::to_string(benchmark_hz)},{"thorough",benchmark_thorough}}); }
    std::optional<Benchmark::Report> benchmark_report;
    std::string report_error;
    bool picked_controller{};
    struct AppliedScan { fs::path folder; std::string id; Profile before; std::string before_ini; };
    std::optional<AppliedScan> benchmark_applied;
    std::optional<AppliedScan> before_apply;
    const char* ScanBlocked() const {
        if (!benchmark_headset) return "Detect your headset first.";
        if (running) return "Close the game before starting a scan.";
        if (Busy()) return "Wait for the current launcher task to finish.";
        if (HasUiEdits()) return "Save or discard your settings before scanning.";
        if (game_folder_needed) return "Choose a supported Bloodborne game folder on Play.";
        if (!state.value("scan_files",false)) return "The benchmark files are missing from this installation.";
        return nullptr;
    }
    bool ScanSuggestionInUse() const {
        if(!benchmark_report) return false;
        const auto& r=*benchmark_report;
        const auto i=r.recommended ? r.recommended : r.provisional;
        return i && Benchmark::SettingsInUse(profile,ini,r.results[*i].candidate,r.target_hz);
    }
    void OpenReportFolder(const fs::path&) { Send("open-report"); }
    void ApplyScanReport(const Benchmark::Report& r,const Benchmark::Candidate& c) {
        before_apply=AppliedScan{r.folder,c.id,profile,ini};
        Send("apply");
    }
    bool HasUiEdits() const { return draft.has_value() || !extra_edits.empty(); }
#include "../ui_scan_results.inl"
    void SetReport(const Json& data) {
        benchmark_report.reset();
        if(data.is_null()) return;
        Benchmark::Report report;
        report.target_hz=data.at("hz"); report.cancelled=data.at("cancelled"); report.folder=data.at("folder").get<std::string>();
        report.picture=data.at("picture").get<Benchmark::PictureLines>(); report.time_limited=data.value("time_limited",false);
        for(auto& item:data.at("rows")) {
            Benchmark::Result r;
            auto& c=r.candidate; c.label=item.value("label",std::string{}); c.id=item.value("id",std::string{});
            c.graphics=ParseGraphics(item.value("graphics",std::string{}));
            c.stereo=item.value("stereo",std::string{})=="dibr"?StereoPreset::Dibr:StereoPreset::Native;
            c.upscale_focus=item.value("upscale_focus",0);
            r.fps=item.value("fps",0.0); r.gpu_ms=item.value("gpu_ms",0.0);
            r.reliable=item.value("reliable",false); r.provisional=item.value("provisional",false);
            r.meets_target=item.value("meets_target",false); r.reason=item.value("reason",std::string{});
            for(auto& entry:item.value("repeats",Json::array())) {
                Benchmark::Sample sample; sample.valid=entry.value("valid",false); sample.fps=entry.value("fps",0.0);
                sample.frame_p99=entry.value("frame_p99",0.0); sample.warning=entry.value("warning",std::string{});
                sample.input_width=entry.value("input_width",0u); sample.input_height=entry.value("input_height",0u);
                sample.output_width=entry.value("output_width",0u); sample.output_height=entry.value("output_height",0u);
                sample.peak_device_heap_mib=entry.value("peak_logged_device_heap_mib",0.);
                r.repeats.push_back(std::move(sample));
            }
            if(!c.id.empty() && data.at("chosen")==c.id) {
                (r.provisional ? report.provisional : report.recommended)=report.results.size();
            }
            report.results.push_back(std::move(r));
        }
        benchmark_report=std::move(report);
    }
    void ScanBody() {
        const auto& h=state.at("detected");
        if(benchmark_task.active || !benchmark_report || Header("Headset and scan setup")) {
            if(benchmark_headset) {
                ImGui::PushFont(brand_font); ImGui::TextColored(gold,"Headset: %s",h.at("name").get_ref<const std::string&>().c_str()); ImGui::PopFont();
                if(const double hz=h.value("refresh_hz",0.); hz>0)
                    ImGui::Text("Active headset refresh: %.0f Hz",hz);
                else Hint(benchmark_auto_hz ? "Headset refresh rate unknown: aiming for 90 FPS."
                                            : "Headset refresh rate unknown: using the selected target FPS.");
                ImGui::Text("Headset-requested resolution per eye: left %u x %u, right %u x %u",
                    h["width"][0].get<unsigned>(),h["height"][0].get<unsigned>(),h["width"][1].get<unsigned>(),h["height"][1].get<unsigned>());
            } else Hint(state.value("detecting",false)?"Detecting VR headset...":"Connect your headset and set its OpenXR runtime, then retry.");
            ImGui::BeginDisabled(running || Busy() || state.value("detecting",false));
            if(Button("Detect headset again")) DetectBenchmarkHeadset();
            ImGui::EndDisabled();
            if(benchmark_task.active) {
                const int elapsed=state.value("elapsed",0),limit=benchmark_thorough?1800:360;
                const auto label=std::to_string(std::min(99,elapsed*100/limit))+"% of time budget";
                ImGui::ProgressBar(std::clamp(float(elapsed)/limit,0.f,.99f),{-1,S(20)},label.c_str());
                ImGui::Text("Elapsed: %d:%02d",elapsed/60,elapsed%60);
                if(Button("Cancel scan")) Send("cancel");
            } else {
                const char* blocked=ScanBlocked();
                ScanOptions(blocked!=nullptr);
                if(benchmark_headset && blocked) Hint(blocked);
            }
        }
        if(!state.at("progress").get_ref<const std::string&>().empty()) Hint(state.at("progress").get_ref<const std::string&>().c_str());
        const auto& files=state.at("history");
        if(!files.empty()) {
            ImGui::Separator(); ImGui::TextUnformatted("Scan history");
            const auto index=state.value("report_index",0u);
            if(index<files.size() && ImGui::BeginCombo("##history",files[index].get_ref<const std::string&>().c_str())) {
                for(size_t i=0;i<files.size();++i) {
                    ImGui::PushID(static_cast<int>(i));
                    if(ImGui::Selectable(files[i].get_ref<const std::string&>().c_str(),i==index)) Send("report",i);
                    if(i==index) ImGui::SetItemDefaultFocus();
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            BenchmarkResults();
            if(!benchmark_report) Hint(report_error.empty() ? state.at("recommendation").get_ref<const std::string&>().c_str() : report_error.c_str());

        }
    }
#include "../ui_controls.inl"
#include "../ui_sidebar.inl"
#include "../ui_hunt_status.inl"
#include "../ui_play_options.inl"
#include "../ui_play.inl"
#include "../ui_graphics.inl"
#include "../ui_scan_options.inl"
#include "../ui_scan.inl"
    void Sync(Json next) {
        state=std::move(next);
        if (state.contains("first_graphics")) {
            const auto& first = state.at("first_graphics");
            new_player_upscaler = first.at("upscaler").get<std::string>();
            new_player_shadows_reduced = first.at("reduced_shadows").get<bool>();
        }
        auto& o=state.at("options");
        if(!profile_pending) profile.game=o.at("game");
        profile.stereo=o["stereo"]=="Auto"?StereoChoice::Auto:o["stereo"]=="DIBR"?StereoChoice::Dibr:StereoChoice::Native;
        profile.native_views=o["views"]=="auto"?NativeViews::Auto:o["views"]=="layers"?NativeViews::Layers:NativeViews::Multiview;
        profile.follow_headset=o["hz"]=="Auto"; profile.refresh_hz=profile.follow_headset?90:std::stoi(o["hz"].get<std::string>());
        profile.free_camera=o.at("free_camera"); profile.non_aggro=o.at("non_aggro");
        profile.intel_sfx_workaround=o.at("sfx");
        profile.headset=o.value("headset",std::string{});
        auto& hw=state.at("hardware");
        system.gpu=hw.at("gpu"); system.vram=hw.at("vram"); system.ram=hw.at("ram");
        system.amd=hw.at("amd"); system.nvidia=hw.at("nvidia"); system.auto_layers=hw.at("auto_layers");
        system.auto_dibr=hw["auto_stereo"]=="DIBR"; system.multiview_limited=hw.at("multiview_limited");
        providers={hw.at("dlss"),hw.at("fsr4"),hw.at("fsr31"),false,false};
        ini=state.at("ini"); graphics=ParseGraphics(Value("graphics_config"));
        known.reset();
        auto& h=state.at("known");
        if(!h.is_null()) known=HeadsetRequest{h.at("name"),h.at("width"),h.at("height"),h.at("max_width"),h.at("max_height")};
        const auto& detected=state.at("detected");
        if(detected.is_object()) {
            const auto widths=detected.at("width").get<std::array<unsigned,2>>();
            const auto heights=detected.at("height").get<std::array<unsigned,2>>();
            known=HeadsetRequest{detected.at("name"),std::max(widths[0],widths[1]),std::max(heights[0],heights[1]),
                std::min(8192u, detected.at("max_width").get<unsigned>()),
                std::min(8192u, detected.at("max_height").get<unsigned>())};
        }
        if(known && !picked_controller) {
            controls_platform=static_cast<int>(ControlsGuide::PlatformOf(known->system));
            controls_select=controls_platform;
            picked_controller=true;
        }
        if(state.contains("report_data")) {
            report_error.clear();
            try { SetReport(state.at("report_data")); }
            catch(const Json::exception&) {
                benchmark_report.reset();
                report_error="This saved Perf Scan report could not be read.";
            }
        }
        if(before_apply && state.value("applied",false) && benchmark_report && before_apply->folder==benchmark_report->folder)
            benchmark_applied=std::exchange(before_apply,std::nullopt);
        xr_runtime=known ? known->system : std::string{};
        system.driver=hw.at("driver");
        if(state.contains("mod_result")) SetMods(state.at("mod_result"));
        mod_note=state.value("mod_note",std::string{});
        running=state.at("running"); status=state.at("status");
        benchmark_headset=!state.at("detected").is_null();
        benchmark_task.active=state.at("scanning"); ValidatePlaySetup();
    }
    void PageStatus() { if(HasUiEdits()) Hint(PendingStatus); }
#include "../ui_settings_header.inl"
    uint64_t CardBytes() const { return system.vram; }
    bool LeftHandedNow() {
        return ControlsGuide::LeftHanded([this](const std::string& key){ return Value(key); });
    }
    std::vector<std::string> LinesOf(const std::string& key) {
        if(extra_edits.contains(key)) {
            if(const auto v=Value(key)) return {*v};
            return {};
        }
        return VR::Ini::ValuesOf(ini,key);
    }
    void Edit(const std::string& key, std::optional<std::string> v,
              const std::optional<std::string>& unset_default = std::nullopt) {
        MarkDraft();
        const bool reset=!v;
        if(reset) v=ResetValue(key);
        const auto file = VR::Ini::ValueOf(ini, key);
        bool same = v == file;
        if (!same && !reset && !file && v) {
            const auto fallback = unset_default ? unset_default : CodeDefault(key);
            same = fallback && SameValue(*fallback, *v);
        }
        if(same) extra_edits.erase(key);
        else extra_edits[key]=v?Json(*v):Json(nullptr);
        if(reset)
            for(const auto& other : ResetAlsoRemoves(key, LinesOf("melee_stamina"))) Edit(other, std::nullopt);
    }
#include "../ui_setting_rows.inl"
#include "../ui_controller_guide.inl"
#include "../ui_settings_words.inl"
    static constexpr const char* mod_import_hint = "Choose a ZIP or 7z to import. Imported mods start disabled.";
    fs::path mod_game;
    std::vector<Mods::Package> mods;
    std::optional<Mods::Package> mod_selection;
    Mods::Report mod_report;
    size_t mod_file_page{};
    bool confirm_mod_removal{}, mod_refresh{true}, mod_list_ok{};
    std::string mod_note;
    static std::string PathText(const fs::path& p) { return p.string(); }
    void RefreshMods() {
        if(mod_game!=profile.game) {
            mod_game=profile.game;
            mod_zip={};
            confirm_without_mods=false;
            mod_refresh=true;
            mods.clear();
            mod_selection.reset();
            mod_note.clear();
            mod_list_ok=false;
        }
        if(mod_refresh && !Working()) {
            mod_refresh=false;
            Send("mod",{{"action","list"}});
        }
    }
    void PickModZip() { Send("mod",{{"action","import"}}); }
    void ImportMod(const std::filesystem::path& zip, const std::string& token, size_t folder) {
        Send("mod",{{"action","select-zip"},{"zip",zip.string()},{"token",token},{"folder",folder}});
    }
    void CheckMod(const Mods::Package& pkg, Mods::Options options = {}) {
        Send("mod",{{"action","review"},{"package",pkg.path.string()},
                    {"mode",options.mode},{"position",options.position}});
    }
    void ApplyMod(const Mods::Package& pkg) { ToggleMod(pkg, "apply-order"); }
    void ToggleMod(const Mods::Package& pkg, const char* action = "toggle") {
        Send("mod",{{"action",action},{"package",pkg.path.string()},{"has_file_list",mod_report.has_file_list},
                    {"overrides",mod_report.overrides},{"reviewed",mod_report.reviewed},
                    {"mode",mod_report.options.mode},{"position",mod_report.options.position}});
    }
    void RemoveMod(const Mods::Package& pkg) { Send("mod",{{"action","remove"},{"package",pkg.path.string()}}); }
    void SetMods(const Json& result) {
        if(result.at("game")!=profile.game) { mod_refresh=true; return; }
        mod_zip={};
        zip_choice=0;
        if(result.contains("zip")) {
            mod_zip.zip=result.at("zip").get<std::string>();
            mod_zip.folders=result.at("folders").get<std::vector<std::string>>();
            mod_zip.bbhost_folders=result.value("bbhost_folders",std::vector<size_t>{});
            mod_zip.token=result.at("token").get<std::string>();
            mod_zip.skipped=result.at("skipped");
            return;
        }
        mods.clear();
        mod_selection.reset();
        mod_report={};
        mod_file_page=0;
        confirm_mod_removal=false;
        for(const auto& item : result.at("packages")) {
            mods.push_back({item.at("path").get<std::string>(),item.at("enabled")});
            if(result.at("selected")==item.at("path")) mod_selection=mods.back();
        }
        mod_list_ok=true;
        mod_refresh=false;
        if(mod_selection && result.contains("review")) {
            const auto& review=result.at("review");
            mod_report.files=review.at("files");
            mod_report.conflicts=review.at("conflicts");
            mod_report.overrides=review.at("overrides");
            mod_report.shared=review.at("shared");
            mod_report.has_file_list=review.at("has_file_list");
            mod_report.cautions=review.at("cautions");
            mod_report.bbhost_extras=review.value("bbhost_extras",false);
            mod_report.warnings=review.at("warnings");
            mod_report.resolved=review.at("resolved");
            mod_report.reviewed=review.at("reviewed").get<std::string>();
            mod_report.options.mode=review.at("mode").get<std::string>();
            mod_report.options.position=review.at("position");
            mod_report.positions=review.at("positions");
            mod_report.pending=review.at("pending");
            mod_report.priority_changed=review.value("priority_changed",false);
            PreviewModOrder();
        }
    }
#include "../ui_mods.inl"
    void OpenSearchPlace(int target) {
        if(target==4) OpenModLibrary();
        else if(target==0 || target==1 || target==3) page=target;
        else Send(target<0 ? "saves" : "updates");
    }
#include "../ui_settings_places.inl"
    int found_last{};
    float preview_scroll{-1}, settings_scroll_max{};
    void GraphicsTab() { GraphicsControls(false); }
#include "../ui_settings_list.inl"
#include "native_dialogs.inl"
    const HeadsetPanel* panel{};
    void Draw() {
        if (password_copied_until && std::chrono::steady_clock::now() >= *password_copied_until)
            password_copied_until.reset();
        const auto size=ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos({0,0}); ImGui::SetNextWindowSize(size);
        ImGui::Begin("Bldbrne-VR",nullptr,ImGuiWindowFlags_NoDecoration|ImGuiWindowFlags_NoSavedSettings);
        ImGui::BeginChild("sidebar",{S(205),0});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{S(10),S(7)});
        const float center=DrawSidebar(size,HasUiEdits(),false,[&](int i){
            if(i<=1 || i==3) { page=i; if(i==1) Send("refresh"); }
            else OpenSearchPlace(i);
        });
        ImGui::PushFont(brand_font);
        const std::string in_headset=panel->Status();
        const bool roomy=size.y>=S(700);
        const float tail=roomy ? 254 : 226, box=in_headset.empty() ? 36 : 80;
        ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY()+S(roomy?12:2),size.y-S(tail+box)));
        ImGui::SetCursorPosX(center-S(76));
        bool show=state.at("options").value("headset_panel",false);
        ImGui::BeginDisabled(running || Busy());
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{S(4),S(4)});
        if(Checkbox("Show in headset",&show)) Send("profile",{{"headset_panel",show}});
        ImGui::PopStyleVar();
        ImGui::EndDisabled();
        Details("Shows this launcher on a panel in your headset while no game runs. Point and pull the trigger to click, "
                "use the stick to scroll, B to go back. Click the stick to bring the panel in front of you.");
        if(!in_headset.empty()) {
            ImGui::PushFont(sidebar_tag_font);
            ImGui::SetCursorPosX(center-S(76));
            ImGui::PushTextWrapPos(center+S(78));
            ImGui::TextColored(muted,"%s",in_headset.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
            ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(),size.y-S(tail)));
        }
        for(auto [label,cmd]:{std::pair{"Desktop shortcut","shortcut"},{"Save backups","saves"},{"Data folder","data"},{"Open logs","logs"}}) {
            ImGui::SetCursorPosX(center-S(71)); if(Button(label,{S(142),S(roomy?30:26)},HunterTheme::ButtonFace::Utility)) Send(cmd);
        }
        ImGui::SetCursorPosX(center-S(71)); Hint("NATIVE / LINUX"); ImGui::PopFont();
        ImGui::PopStyleVar(); ImGui::EndChild(); ImGui::SameLine(0,0);
        ImGui::BeginChild("main",{0,0});
        const auto pos=ImGui::GetWindowPos();
        HunterTheme::Leather(ImGui::GetWindowDrawList(),pos,{pos.x+ImGui::GetWindowWidth(),pos.y+size.y},
            theme_art,S(1),IM_COL32(143,167,183,255),IM_COL32(34,39,43,40));
        HunterTheme::CabinetFrame(ImGui::GetForegroundDrawList(),size,theme_art,S(1),page==0);
        const float main_width=ImGui::GetWindowWidth();
        const float inset=page==0 ? std::max(S(24),(main_width-S(1080))*.5f) : S(24);
        const float width=main_width-2*inset;
        ImGui::SetCursorPos({inset,S(24)});
        ImGui::PushStyleColor(ImGuiCol_ChildBg,{0,0,0,0});
        const float button_h=S(size.y<S(700)?55:60);
        ImGui::BeginChild(page==0?"play-content":page==3?"controls-content":page==4?"mods-content":"graphics-content",{width,ImGui::GetContentRegionAvail().y-(page?S(28):button_h+S(66))});
        if(!page) PlayPage(inset);
        else if(page==4) ModsPage();
        else if(page==3) { picked_controller=true; ControlsPage(); }
        else {
            SettingsList();
            ImGui::BeginDisabled(running || Busy());
            ImGui::BeginDisabled(!HasUiEdits());
            if(HasUiEdits()) HunterTheme::PushAccent();
            if(Button("Save settings")) SaveDraft(false);
            if(HasUiEdits()) ImGui::PopStyleColor(4);
            ImGui::EndDisabled(); ImGui::SameLine();
            if(Button("Reload")) Send("reload",HasUiEdits());
            ImGui::SameLine(); if(Button("Import vr.ini")) Send("import-ini",HasUiEdits());
            ImGui::SameLine(); if(Button("Reset defaults")) Send("reset-ini");
            if(needle.empty()) {
                ImGui::SameLine(); const auto* tab=Categories()[category];
                if(Button(DefaultsLabel(tab).c_str())) CategoryDefaults(tab);
            }
            ImGui::EndDisabled();
            Hint("Reset restores every VR option.");

        }
        ImGui::EndChild(); ImGui::PopStyleColor();
        if(!page) {
            ImGui::SetCursorPosX(inset); ImGui::PushItemWidth(width);
            ImGui::BeginChild("launch",{width,button_h},0,ImGuiWindowFlags_NoBackground|ImGuiWindowFlags_NoScrollbar);
            PlayButton(button_h); ImGui::EndChild(); ImGui::PopItemWidth();
            const std::string footer=!setup_issue.empty() && !running && !Working() ? setup_issue
                : HasUiEdits() ? PendingStatus : status;
            PlayFooter(footer,inset,width);
        }
        ImGui::EndChild(); Modals(); ImGui::End();
        HunterTheme::PaintScrollbars(theme_art,S(1));
    }
};

struct Surface {
    Display* display{};
    Window window{};
    Colormap cmap{};
    GLXContext gl{};
    ImGuiContext* ctx{};
    bool backend{};
    std::unique_ptr<Pages> pages;
    std::string reply;
    int width{},height{};
    HeadsetPanel panel;
    bool panel_trigger{};
    GLuint frame_buffer{}, frame_color{};
    int frame_width{}, frame_height{};
    std::vector<uint8_t> frame_pixels, panel_pixels;
    decltype(std::chrono::steady_clock::now()) last=std::chrono::steady_clock::now();
    ~Surface() {
        if(ctx) {
            ImGui::SetCurrentContext(ctx);
            pages.reset();
            if(backend) ImGui_ImplOpenGL3_Shutdown();
            ImGui::DestroyContext(ctx);
        }
        if(gl) { glXMakeCurrent(display,None,nullptr); glXDestroyContext(display,gl); }
        if(window) XDestroyWindow(display,window);
        if(cmap) XFreeColormap(display,cmap);
        if(display) XCloseDisplay(display);
    }
    void Open(unsigned long parent, std::filesystem::path root, const Json& fonts) {
        display=XOpenDisplay(nullptr);
        if(!display) throw std::runtime_error("X11 display unavailable.");
        int attr[]={GLX_RGBA,GLX_DOUBLEBUFFER,GLX_RED_SIZE,8,GLX_GREEN_SIZE,8,GLX_BLUE_SIZE,8,None};
        std::unique_ptr<XVisualInfo,decltype(&XFree)> visual(glXChooseVisual(display,DefaultScreen(display),attr),XFree);
        if(!visual) throw std::runtime_error("No OpenGL window visual available.");
        cmap=XCreateColormap(display,parent,visual->visual,AllocNone);
        XSetWindowAttributes attrs{}; attrs.colormap=cmap; attrs.border_pixel=0;
        window=XCreateWindow(display,parent,0,0,1,1,0,visual->depth,InputOutput,visual->visual,CWColormap|CWBorderPixel,&attrs);
        // The child only displays pixels. Leave pointer ownership with the Tk
        // frame, including hover and release when X11 ends its implicit grab.
        int major{}, minor{};
        if(XShapeQueryVersion(display,&major,&minor) && (major>1 || (major==1 && minor>=1)))
            XShapeCombineRectangles(display,window,ShapeInput,0,0,nullptr,0,ShapeSet,Unsorted);
        gl=glXCreateContext(display,visual.get(),nullptr,True);
        if(!gl || !glXMakeCurrent(display,window,gl)) throw std::runtime_error("OpenGL context unavailable.");
        XMapWindow(display,window);
        IMGUI_CHECKVERSION(); ctx=ImGui::CreateContext();
        auto& io=ImGui::GetIO();
        io.IniFilename=nullptr; io.ConfigFlags|=ImGuiConfigFlags_NavEnableKeyboard;
        scale=std::clamp(fonts.value("scale",1.f),.75f,2.f);
        auto add=[&](const char* face,float size){
            auto file=fonts.value(face,std::string{});
            if(!file.empty() && std::filesystem::is_regular_file(file))
                if(auto* f=io.Fonts->AddFontFromFileTTF(file.c_str(),S(size))) return f;
            ImFontConfig cfg; cfg.SizePixels=S(size); return io.Fonts->AddFontDefault(&cfg);
        };
        add("sans",16); heading_font=add("serif",36); brand_font=add("serif",17); logo_font=add("serif",34);
        display_font=add("italic",56); sidebar_nav_font=add("serif",18); sidebar_tag_font=add("serif",12);
        italic_font=add("italic",18); launch_font=add("serif",31); dialog_font=add("serif",24);
        Theme();
        backend=ImGui_ImplOpenGL3_Init("#version 130");
        if(!backend) throw std::runtime_error("OpenGL renderer initialization failed.");
        pages=std::make_unique<Pages>(); pages->panel=&panel; pages->artwork_root=std::move(root); pages->theme_art.Load(pages->ArtDevice());
        const auto& tabs=Categories();
        pages->category=int(std::find_if(tabs.begin(),tabs.end(),[](auto tab){return std::string_view(tab)=="Graphics";})-tabs.begin());
    }
    // The controller on the panel is the mouse. The desktop's mouse keeps working beside it.
    void PanelPointer() {
        auto& io=ImGui::GetIO();
        if(panel.Idle()) {
            io.MouseDrawCursor=false;
            if(std::exchange(panel_trigger,false)) io.AddMouseButtonEvent(0,false);
            return;
        }
        const auto in=panel.Take();
        io.MouseDrawCursor=in.over; // in the picture: the headset has no pointer of its own
        if(in.over) io.AddMousePosEvent(in.u*float(width),in.v*float(height));
        if(in.down!=panel_trigger && (in.over || !in.down)) {
            io.AddMouseButtonEvent(0,in.down);
            panel_trigger=in.down;
        }
        if(in.scroll!=0 && in.over) io.AddMouseWheelEvent(0,in.scroll);
        if(in.back) pages->Back();
    }
    // Draws off screen while the panel is on, so a covered or minimized window still has its
    // picture, then shows the same picture in the window.
    void Present() {
        glViewport(0,0,width,height);
        if(panel.Idle()) {
            glClear(GL_COLOR_BUFFER_BIT);
            ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            glXSwapBuffers(display,window);
            return;
        }
        if(!frame_buffer) { glGenFramebuffers(1,&frame_buffer); glGenRenderbuffers(1,&frame_color); }
        glBindFramebuffer(GL_FRAMEBUFFER,frame_buffer);
        if(frame_width!=width || frame_height!=height) {
            glBindRenderbuffer(GL_RENDERBUFFER,frame_color);
            glRenderbufferStorage(GL_RENDERBUFFER,GL_RGBA8,width,height);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_RENDERBUFFER,frame_color);
            frame_width=width; frame_height=height;
            frame_pixels.resize(size_t(width)*height*4);
            panel_pixels.resize(frame_pixels.size());
        }
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glPixelStorei(GL_PACK_ALIGNMENT,1);
        glReadPixels(0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,frame_pixels.data());
        const size_t row=size_t(width)*4;
        for(int y=0;y<height;++y) // OpenGL's first row is the bottom one
            std::memcpy(&panel_pixels[y*row],&frame_pixels[(height-1-y)*row],row);
        panel.Show(panel_pixels.data(),width,height);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0);
        glBlitFramebuffer(0,0,width,height,0,0,width,height,GL_COLOR_BUFFER_BIT,GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER,0);
        glXSwapBuffers(display,window);
    }
    // A window nobody sees must not hold up the panel's drawing.
    void WaitForScreen(bool wait) {
        using Interval=void(*)(Display*,GLXDrawable,int);
        static const auto set=reinterpret_cast<Interval>(
            glXGetProcAddressARB(reinterpret_cast<const GLubyte*>("glXSwapIntervalEXT")));
        const char* offered=glXQueryExtensionsString(display,DefaultScreen(display));
        if(set && offered && std::strstr(offered,"GLX_EXT_swap_control")) set(display,window,wait?1:0);
    }
};
ImGuiKey Key(std::string_view k) {
    if(k.size()==1 && k[0]>='a' && k[0]<='z') return ImGuiKey(ImGuiKey_A+k[0]-'a');
    if(k.size()==1 && k[0]>='0' && k[0]<='9') return ImGuiKey(ImGuiKey_0+k[0]-'0');
    static const std::pair<const char*,ImGuiKey> map[]={{"Tab",ImGuiKey_Tab},{"ISO_Left_Tab",ImGuiKey_Tab},
        {"Left",ImGuiKey_LeftArrow},{"Right",ImGuiKey_RightArrow},{"Up",ImGuiKey_UpArrow},{"Down",ImGuiKey_DownArrow},
        {"Home",ImGuiKey_Home},{"End",ImGuiKey_End},{"Prior",ImGuiKey_PageUp},{"Next",ImGuiKey_PageDown},
        {"BackSpace",ImGuiKey_Backspace},{"Delete",ImGuiKey_Delete},{"Return",ImGuiKey_Enter},{"KP_Enter",ImGuiKey_Enter},
        {"Escape",ImGuiKey_Escape},{"space",ImGuiKey_Space},{"Control_L",ImGuiMod_Ctrl},{"Control_R",ImGuiMod_Ctrl},
        {"Shift_L",ImGuiMod_Shift},{"Shift_R",ImGuiMod_Shift},{"Alt_L",ImGuiMod_Alt},{"Alt_R",ImGuiMod_Alt}};
    for(auto [name,key]:map) if(k==name) return key;
    return ImGuiKey_None;
}
}
extern "C" {
void* bbui_open(unsigned long parent,const char* dir,const char* fonts) {
    try { auto s=std::make_unique<Surface>(); s->Open(parent,dir,Json::parse(fonts)); return s.release(); }
    catch(const std::exception& e) { fprintf(stderr,"Launcher UI: %s\n",e.what()); return nullptr; }
}
void bbui_clipboard(const char* (*get)(ImGuiContext*),void (*set)(ImGuiContext*,const char*)) {
    auto& platform=ImGui::GetPlatformIO();
    platform.Platform_GetClipboardTextFn=get;
    platform.Platform_SetClipboardTextFn=set;
}
void bbui_close(Surface* s) { delete s; }
// False: an earlier session is still closing, ask again.
bool bbui_panel(Surface* s,int on) {
    if(on && !s->panel.Start()) return false;
    if(!on) s->panel.RequestStop();
    s->WaitForScreen(!on);
    return true;
}
bool bbui_panel_idle(Surface* s) { return s->panel.Idle(); } // any thread
bool bbui_state(Surface* s,const char* json) {
    try { s->pages->Sync(Json::parse(json)); return true; }
    catch(const std::exception& e) { fprintf(stderr,"Launcher state: %s\n",e.what()); return false; }
}
const char* bbui_draft(Surface* s) {
    try {
        s->reply=s->pages->HasUiEdits() ? s->pages->DraftPayload(false).dump() : "null";
        return s->reply.c_str();
    } catch(const std::exception& e) { fprintf(stderr,"Launcher draft: %s\n",e.what()); return nullptr; }
}
void bbui_discard(Surface* s) { s->pages->ClearDraft(); }
const char* bbui_cursor() {
    switch(ImGui::GetMouseCursor()) {
    case ImGuiMouseCursor_Hand: return "hand2";
    case ImGuiMouseCursor_TextInput: return "xterm";
    case ImGuiMouseCursor_ResizeEW: return "sb_h_double_arrow";
    case ImGuiMouseCursor_ResizeNS: return "sb_v_double_arrow";
    default: return "";
    }
}
void bbui_input(int kind,int a,int b,const char* key,const char* text) {
    auto& io=ImGui::GetIO();
    switch(kind) {
    case 0: io.AddMousePosEvent(float(a),float(b)); break;
    case 1: io.AddMouseButtonEvent(a,b!=0); break;
    case 2: io.AddMouseWheelEvent(float(a),float(b)); break;
    case 3: {
        const auto k=Key(key);
        if(k!=ImGuiKey_None) io.AddKeyEvent(k,a!=0);
        if(a && text && *text) io.AddInputCharactersUTF8(text);
        break;
    }
    case 4: io.AddFocusEvent(a!=0); break;
    case 5: io.AddMousePosEvent(-FLT_MAX,-FLT_MAX); break;
    }
}
const char* bbui_frame(Surface* s,int w,int h) {
    try {
        if(w!=s->width || h!=s->height) {
            XResizeWindow(s->display,s->window,w,h); s->width=w; s->height=h;
        }
        auto& io=ImGui::GetIO();
        auto now=std::chrono::steady_clock::now();
        io.DisplaySize={float(w),float(h)};
        io.DeltaTime=std::clamp(std::chrono::duration<float>(now-s->last).count(),.001f,.25f);
        s->last=now;
        s->PanelPointer();
        ImGui_ImplOpenGL3_NewFrame(); ImGui::NewFrame(); HunterTheme::BeginTooltipFrame();
        s->pages->Draw(); ImGui::Render();
        s->Present();
        auto& actions=s->pages->actions;
        s->reply=actions.empty()?"[]":actions.dump(); actions.clear();
        return s->reply.c_str();
    } catch(const std::exception& e) { fprintf(stderr,"Launcher frame: %s\n",e.what()); return nullptr; }
}
}
