// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Windows over the launcher's pages: the host's questions (dialogs.py), the file browser, save
// backups and texture upgrades. Part of native_ui.cpp's Pages. One is shown at a time.
    struct Browser {
        int dialog{};
        fs::path folder;
        std::string typed, problem, look_for;
        bool found{};
        std::vector<std::string> folders, files;
    } browser;
    int focused_dialog{}, texture_kind{};
    std::string save_selected; // by name: the list changes when a backup is made
    bool resume_scan{};

    const Json* Current(const char* key) const {
        const auto it=state.find(key);
        return it==state.end() || it->is_null() ? nullptr : &*it;
    }
    void Answer(Json value) {
        if(const auto* d=Current("dialog")) Send("dialog",{{"id",d->at("id")},{"answer",std::move(value)}});
    }
    // suffixes: ".zip;.7z"
    static bool HasSuffix(const std::string& name, const std::string& suffixes) {
        for(size_t at=0; at<suffixes.size();) {
            const auto end=std::min(suffixes.find(';',at),suffixes.size());
            const auto suffix=suffixes.substr(at,end-at);
            if(!suffix.empty() && name.size()>=suffix.size() &&
                    strcasecmp(name.c_str()+name.size()-suffix.size(),suffix.c_str())==0) return true;
            at=end+1;
        }
        return false;
    }
    void Browse(const fs::path& folder, const std::string& suffix) {
        std::error_code error;
        std::vector<std::string> folders, files;
        for(fs::directory_iterator it(folder,error), end; !error && it!=end; it.increment(error)) {
            const std::string name=it->path().filename().string();
            if(name.starts_with('.')) continue;
            try { (void)Json(name).dump(); } catch(const Json::exception&) { continue; } // not text
            std::error_code unreadable;
            if(it->is_directory(unreadable)) folders.push_back(name);
            else if(HasSuffix(name,suffix)) files.push_back(name);
        }
        if(error) {
            browser.problem="Could not open "+folder.string()+": "+error.message();
            return;
        }
        const auto by_name=[](const std::string& a,const std::string& b) {
            const int order=strcasecmp(a.c_str(),b.c_str());
            return order ? order<0 : a<b;
        };
        std::sort(folders.begin(),folders.end(),by_name);
        std::sort(files.begin(),files.end(),by_name);
        browser.folder=folder;
        browser.typed=folder.string();
        browser.problem.clear();
        browser.folders=std::move(folders);
        browser.files=std::move(files);
        browser.found=!browser.look_for.empty() && fs::is_regular_file(folder/browser.look_for,error);
    }
    // PERF SCAN's frame. False where nothing of it is visible yet.
    bool BeginCabinet(const char* title, float wanted) {
        constexpr const char* id="##cabinet";
        if(!ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
        const auto display=ImGui::GetIO().DisplaySize;
        const float width=std::min(S(wanted),display.x-S(40));
        ImGui::SetNextWindowPos({display.x*.5f,display.y*.5f},ImGuiCond_Always,{.5f,.5f});
        ImGui::SetNextWindowSizeConstraints({width,0},{width,display.y-S(60)});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,0.f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{S(28),S(26)});
        const bool shown=ImGui::BeginPopupModal(id,nullptr,ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar |
            ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar(2);
        if(!shown) return false;
        HunterTheme::ScanCabinet(ImGui::GetCurrentWindow(),theme_art,S(1));
        ImGui::PushFont(dialog_font);
        const float room=ImGui::GetContentRegionAvail().x;
        const auto at=ImGui::GetCursorScreenPos();
        const auto size=ImGui::CalcTextSize(title);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX()+std::max(0.f,(room-size.x)*.5f));
        ImGui::TextWrapped("%s",title);
        ImGui::PopFont();
        HunterTheme::Divider(ImGui::GetWindowDrawList(),{at.x+room*.5f-S(109),ImGui::GetCursorScreenPos().y-S(5)},S(218),S(1));
        ImGui::Dummy({0,S(4)});
        return true;
    }
    bool CancelPressed() const { return ImGui::IsKeyPressed(ImGuiKey_Escape,false); }

    void MessageDialog(const Json& d) {
        if(!BeginCabinet(d.at("title").get_ref<const std::string&>().c_str(),520)) return;
        const auto& text=d.at("text").get_ref<const std::string&>();
        const float most=ImGui::GetIO().DisplaySize.y-S(260);
        ImGui::SetNextWindowSizeConstraints({0,0},{FLT_MAX,std::max(S(80),most)});
        if(ImGui::BeginChild("text",{-1,0},ImGuiChildFlags_AutoResizeY|ImGuiChildFlags_AlwaysAutoResize,ImGuiWindowFlags_NoBackground))
            ImGui::TextWrapped("%s",text.c_str());
        ImGui::EndChild();
        ImGui::Dummy({0,S(4)});
        const auto& buttons=d.at("buttons");
        const int id=d.at("id"), safe=d.at("safe"), count=int(buttons.size());
        const float width=S(118), gap=ImGui::GetStyle().ItemSpacing.x;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX()+
            std::max(0.f,(ImGui::GetContentRegionAvail().x-count*width-(count-1)*gap)*.5f));
        for(int i=0;i<count;++i) {
            if(i) ImGui::SameLine();
            if(i==safe && focused_dialog!=id) ImGui::SetKeyboardFocusHere();
            if(Button(buttons[i].get_ref<const std::string&>().c_str(),{width,S(38)},
                      i==safe ? HunterTheme::ButtonFace::Gilt : HunterTheme::ButtonFace::Standard)) Answer(i);
        }
        // Enter takes the marked button until the arrow keys or Tab have picked another.
        const bool enter=ImGui::IsKeyPressed(ImGuiKey_Enter,false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter,false);
        if(enter && focused_dialog==id && !ImGui::GetCurrentContext()->NavCursorVisible) Answer(safe);
        focused_dialog=id;
        if(CancelPressed()) Answer(nullptr);
        ImGui::EndPopup();
    }
    void BrowserDialog(const Json& d, bool want_folder) {
        const auto suffix=d.at("suffix").get<std::string>();
        if(browser.dialog!=d.at("id")) {
            browser={};
            browser.dialog=d.at("id");
            browser.look_for=d.at("look_for");
            browser.folder="/";
            Browse(d.at("start").get<std::string>(),suffix);
            if(!browser.problem.empty()) {
                const auto problem=browser.problem;
                Browse("/",suffix);
                browser.problem=problem;
            }
        }
        if(!BeginCabinet(d.at("title").get_ref<const std::string&>().c_str(),700)) return;
        std::optional<fs::path> open;
        if(SmallButton("Up")) open=browser.folder.parent_path();
        for(const auto& [label,path] : Places()) {
            ImGui::SameLine(0,S(6));
            if(SmallButton(label.c_str())) open=path;
        }
        ImGui::SetNextItemWidth(-1);
        TextField("##path",browser.typed,"Folder path");
        if(ImGui::IsItemDeactivatedAfterEdit()) open=fs::path(browser.typed).lexically_normal();
        if(!browser.problem.empty()) ImGui::TextColored({.90f,.48f,.40f,1},"%s",browser.problem.c_str());
        InsetList("entries",std::clamp(ImGui::GetIO().DisplaySize.y-S(410),S(150),S(330)),theme_art);
        if(browser.folders.empty() && browser.files.empty())
            Hint(want_folder ? "No folders in here." : "Nothing to choose in here.");
        for(const auto& name : browser.folders)
            if(ImGui::Selectable((name+"/").c_str(),false,ImGuiSelectableFlags_NoAutoClosePopups)) open=browser.folder/name;
        for(const auto& name : browser.files) {
            ImGui::PushStyleColor(ImGuiCol_Text,gold);
            if(ImGui::Selectable(name.c_str(),false,ImGuiSelectableFlags_NoAutoClosePopups)) Answer((browser.folder/name).string());
            ImGui::PopStyleColor();
        }
        if(open) ImGui::SetScrollY(0);
        EndInsetList();
        if(want_folder) {
            if(!browser.look_for.empty())
                Hint(browser.found ? (browser.look_for+" found here.").c_str()
                                   : ("Open the folder that holds "+browser.look_for+".").c_str());
            if(Button("Choose this folder",{S(190),S(38)},browser.found || browser.look_for.empty()
                      ? HunterTheme::ButtonFace::Gilt : HunterTheme::ButtonFace::Standard)) Answer(browser.folder.string());
            ImGui::SameLine();
        }
        if(Button("Cancel",{S(118),S(38)}) || (CancelPressed() && !ImGui::IsAnyItemActive())) Answer(nullptr);
        ImGui::EndPopup();
        if(open && !open->empty()) Browse(*open,suffix);
    }
    static std::vector<std::pair<std::string,fs::path>> Places() {
        std::vector<std::pair<std::string,fs::path>> places;
        std::error_code error;
        const char* home=std::getenv("HOME");
        const char* user=std::getenv("USER");
        if(home) places.emplace_back("Home",home);
        if(user && fs::is_directory(fs::path("/run/media")/user,error)) places.emplace_back("Drives",fs::path("/run/media")/user);
        if(fs::is_directory("/mnt",error)) places.emplace_back("/mnt","/mnt");
        places.emplace_back("/","/");
        return places;
    }
    void SavesTool(const Json& tool) {
        if(!BeginCabinet("Save backups",600)) return;
        Hint("The save home in use:");
        ImGui::TextWrapped("%s",tool.at("home").get_ref<const std::string&>().c_str());
        const auto& items=tool.at("items");
        if(std::find(items.begin(),items.end(),Json(save_selected))==items.end()) save_selected.clear();
        InsetList("backups",std::clamp(ImGui::GetIO().DisplaySize.y-S(400),S(120),S(260)),theme_art);
        if(items.empty()) Hint("No backups yet.");
        for(const auto& item : items) {
            const auto& name=item.get_ref<const std::string&>();
            if(ImGui::Selectable(name.c_str(),name==save_selected,ImGuiSelectableFlags_NoAutoClosePopups)) save_selected=name;
        }
        EndInsetList();
        if(Button("Back up now")) Send("saves-backup");
        ImGui::SameLine();
        ImGui::BeginDisabled(save_selected.empty());
        if(Button("Restore selected...")) Send("saves-restore",save_selected);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if(Button("Select save home...")) Send("saves-home");
        ImGui::Dummy({0,S(2)});
        if(Button("Close",{S(118),0},HunterTheme::ButtonFace::Utility) || CancelPressed()) Send("tool-close");
        ImGui::EndPopup();
    }
    void TexturesTool(const Json& tool) {
        if(!BeginCabinet("Sharper textures",520)) return;
        constexpr const char* kinds[]{"Skies","Weapons"};
        const bool busy=tool.at("busy");
        ImGui::BeginDisabled(busy);
        for(int i=0;i<2;++i) {
            if(i) ImGui::SameLine();
            const bool chosen=texture_kind==i;
            if(chosen) HunterTheme::PushAccent();
            if(Button(kinds[i],{S(130),0})) texture_kind=i;
            if(chosen) ImGui::PopStyleColor(4);
        }
        ImGui::EndDisabled();
        const auto& progress=tool.at("status").get_ref<const std::string&>();
        ImGui::TextWrapped("%s",progress.empty() ? "Makes sharper copies of the game's own textures. The game's files stay as they are."
                                                 : progress.c_str());
        ImGui::BeginDisabled(busy);
        if(Button("Generate",{S(130),0},HunterTheme::ButtonFace::Gilt)) Send("textures-run",{{"kind",kinds[texture_kind]},{"remove",false}});
        ImGui::SameLine();
        if(Button("Remove...",{S(130),0})) Send("textures-run",{{"kind",kinds[texture_kind]},{"remove",true}});
        ImGui::SameLine();
        if(Button("Close",{S(118),0},HunterTheme::ButtonFace::Utility) || (!busy && CancelPressed())) Send("tool-close");
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }
    void Modals() {
        const auto* dialog=Current("dialog");
        const auto* tool=Current("tool");
        if(dialog || tool) {
            // Opening this one closes PERF SCAN: it comes back afterwards.
            if(ImGui::IsPopupOpen("PERF SCAN")) resume_scan=true;
            if(!dialog) (tool->at("name")=="saves" ? SavesTool(*tool) : TexturesTool(*tool));
            else if(dialog->at("kind")=="message") MessageDialog(*dialog);
            else BrowserDialog(*dialog,dialog->at("kind")=="folder");
            return;
        }
        if(ImGui::IsPopupOpen("##cabinet")) ImGui::ClosePopupToLevel(0,true);
        if(std::exchange(resume_scan,false)) ImGui::OpenPopup("PERF SCAN");
        BenchmarkWindow();
    }
    // B in the headset: one step back.
    void Back() {
        if(Current("dialog")) Answer(nullptr);
        else if(const auto* tool=Current("tool")) { if(!tool->value("busy",false)) Send("tool-close"); }
        else if(const int open=ImGui::GetCurrentContext()->OpenPopupStack.Size) ImGui::ClosePopupToLevel(open-1,true);
        else page=0;
    }
