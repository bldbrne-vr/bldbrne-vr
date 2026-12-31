// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#include "core.h"
#include "benchmark.h"
#include "mods.h"
#include "core/vr/game_reflections.h"
#include "common/addon_content.h"
#include "core/vr/aa_mode.h"
#include "core/vr/blade_sounds.h"
#include "core/vr/body_settings.h"
#include "core/vr/gun_settings.h"
#include "core/vr/melee_settings.h"
#include "core/vr/mirror_world.h"
#include "core/vr/native_views.h"
#include "core/vr/shader_cache_name.h"
#include "core/vr/quick_settings.h"
#include "core/vr/soft_save_paths.h"
#include "core/vr/trick_weapons.h"
#include "core/vr/two_hand_grip.h"
#include "core/vr/vr_page.h"
#include "core/vr/vr_session.h"
#include <algorithm>
#include <array>
#include <bcrypt.h>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <dxgi.h>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <pugixml.hpp>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdexcept>
#include <system_error>
#include <tlhelp32.h>
#include <wrl/client.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

namespace Launcher {
static void WinError(const char *message) {
    throw std::system_error(int(GetLastError()), std::system_category(), message);
}
std::string Utf8(std::wstring_view text) {
    if (text.empty())
        return {};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                                         int(text.size()), nullptr, 0, nullptr, nullptr);
    if (!size)
        WinError("Invalid Unicode");
    std::string out(size, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), int(text.size()), out.data(),
                        size, nullptr, nullptr);
    return out;
}
std::wstring Wide(std::string_view text) {
    if (text.empty())
        return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                         int(text.size()), nullptr, 0);
    if (!size)
        WinError("Invalid UTF-8");
    std::wstring out(size, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), out.data(),
                        size);
    return out;
}
std::string PathText(const fs::path &path) {
    return Utf8(path.native());
}
fs::path Path(std::string_view text) {
    std::string clean(VR::Ini::Trim(text));
    if (clean.size() >= 2 && clean.front() == '"' && clean.back() == '"')
        clean = clean.substr(1, clean.size() - 2);
    if (clean.empty())
        throw std::runtime_error("Choose a folder or file first.");
    return fs::absolute(fs::path(Wide(clean))).lexically_normal();
}
// error_code overloads: a runtime on a share that went away must not throw mid-frame.
static bool IsFile(const fs::path &path) {
    std::error_code error;
    return fs::is_regular_file(path, error);
}
std::string Read(const fs::path &path) {
    if (!fs::exists(path))
        return {};
    if (fs::file_size(path) > 4 * 1024 * 1024)
        throw std::runtime_error("Configuration file is too large.");
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("Cannot read " + PathText(path));
    std::string text((std::istreambuf_iterator<char>(file)), {});
    if (file.bad())
        throw std::runtime_error("Cannot finish reading " + PathText(path));
    return text;
}
fs::path Write(const fs::path &path, const std::string &text,
               const std::optional<std::string> &expected) {
    fs::create_directories(path.parent_path());
    const auto lock_path = fs::path(path.native() + L".lock");
    // The game's writer holds the same lock briefly (vr_ini.h FileLock); one older than its
    // LockStaleMs belongs to a writer that crashed, and is taken over as the game does.
    HANDLE lock = INVALID_HANDLE_VALUE;
    for (int attempt = 0; lock == INVALID_HANDLE_VALUE; ++attempt) {
        lock = CreateFileW(lock_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (lock != INVALID_HANDLE_VALUE)
            break;
        if (GetLastError() != ERROR_FILE_EXISTS || attempt == 20)
            WinError("The configuration is locked by another writer");
        std::error_code error;
        const auto written = fs::last_write_time(lock_path, error);
        if (!error && fs::file_time_type::clock::now() - written >
                          std::chrono::milliseconds(VR::Ini::LockStaleMs))
            fs::remove(lock_path, error);
        else
            Sleep(50);
    }
    struct Lease {
        HANDLE h;
        ~Lease() {
            CloseHandle(h);
        }
    } lease{lock};
    const auto before = Read(path);
    if (expected && before != *expected)
        throw std::runtime_error("This file changed outside the launcher. Reload before saving.");
    if (before == text && fs::exists(path))
        return {};
    const auto stamp = std::to_wstring(std::chrono::system_clock::now().time_since_epoch().count());
    fs::path backup;
    if (fs::exists(path)) {
        backup = fs::path(path.native() + L"." + stamp + L".bak");
        fs::copy_file(path, backup);
    }
    const auto temp = fs::path(path.native() + L"." + stamp + L".tmp");
    HANDLE out = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE)
        WinError("Cannot create temporary configuration");
    DWORD written = 0;
    const bool ok = WriteFile(out, text.data(), DWORD(text.size()), &written, nullptr) &&
                    written == text.size() && FlushFileBuffers(out);
    CloseHandle(out);
    if (!ok) {
        DeleteFileW(temp.c_str());
        throw std::runtime_error("Could not save the configuration.");
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const auto error = GetLastError();
        DeleteFileW(temp.c_str());
        SetLastError(error);
        WinError("Cannot replace configuration");
    }
    return backup;
}
std::wstring Quote(std::wstring_view text) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : text) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        out.append(slashes * (c == L'"' ? 2 : 1), L'\\');
        slashes = 0;
        if (c == L'"')
            out += L'\\';
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L'"';
}
fs::path NormalizeSaveHome(const fs::path &path) {
    if (path.empty())
        throw std::runtime_error("Choose a save home folder.");
    auto full = fs::absolute(path).lexically_normal();
    for (auto p = full; p != p.root_path() && !p.empty(); p = p.parent_path()) {
        if (_wcsicmp(p.filename().c_str(), L"savedata") == 0) {
            const auto user = p.parent_path().filename().native();
            if (!user.empty() && std::all_of(user.begin(), user.end(),
                                             [](wchar_t c) { return c >= L'0' && c <= L'9'; }))
                return p.parent_path().parent_path();
        }
    }
    if (full.filename().native().starts_with(L"CUSA"))
        throw std::runtime_error("Choose the home folder containing 1000 / savedata / CUSA..., "
                                 "rather than an individual save.");
    return full;
}
// Keep the PKG hint bounded to the selected folder and cache it between setup checks.
static bool PkgInstead(const fs::path &path) {
    const auto is_pkg = [](const fs::path &p) {
        return _wcsicmp(p.extension().c_str(), L".pkg") == 0;
    };
    if (is_pkg(path))
        return true;
    thread_local fs::path checked;
    thread_local bool found = false;
    if (path != checked) {
        checked = path;
        found = false;
        std::error_code ec;
        int seen = 0;
        for (fs::directory_iterator it(path, ec), end; !ec && it != end && seen < 64;
             it.increment(ec), ++seen)
            if (is_pkg(it->path()) && it->is_regular_file(ec)) {
                found = true;
                break;
            }
    }
    return found;
}
fs::path GameExecutable(const fs::path &path) {
    const bool folder = fs::is_directory(path);
    const auto exe = folder ? path / "eboot.bin" : path;
    // A selected base or update can be incomplete on its own. Use an existing
    // launch argument within the same mount, never a missing file on the CLI.
    const bool present = _wcsicmp(exe.filename().c_str(), L"eboot.bin") == 0 &&
                         fs::is_regular_file(exe);
    const bool metadata = present && fs::is_regular_file(exe.parent_path() / "sce_sys" / "param.sfo");
    if (!metadata && (folder || present)) {
        const auto files = ResolveGameFiles(exe);
        if (fs::is_regular_file(files.executable) && fs::is_regular_file(files.metadata) &&
            Mods::GameRoot(files.executable) == Mods::GameRoot(exe))
            return files.executable;
    }
    if (!present) {
        if (!path.empty() && PkgInstead(path))
            throw std::runtime_error(
                "That is a PKG file (or the folder it is in), not the game itself. Choose the "
                "game's extracted folder: the one with eboot.bin and sce_sys / param.sfo. "
                "Extract the PKG with a separate tool first, then choose that folder.");
        throw std::runtime_error("Choose the game folder containing eboot.bin.");
    }
    if (!metadata)
        throw std::runtime_error("The game folder is missing sce_sys / param.sfo.");
    return exe;
}
// Video memory no longer picks DIBR (2026-10-22): every card starts in native stereo, and DIBR is
// the player's choice on the Play page. Only a driver without native stereo's multiview and the
// AMD RX 400, RX 500 and RX 5000 cards (2026-10-26) start in DIBR (StartupStereo(const
// SystemInfo&)).
std::wstring NativeViewsValue(NativeViews choice) {
    switch (choice) {
    case NativeViews::Multiview:
        return L"multiview";
    case NativeViews::Layers:
        return L"layers";
    case NativeViews::Auto:
        break;
    }
    return {};
}
int GameRefreshRate(bool follow_headset, int manual_hz, float headset_hz) {
    if (!ValidGameRefreshHz(manual_hz)) throw std::runtime_error("Invalid game frame-rate cap.");
    if (!follow_headset) return manual_hz;
    return std::isfinite(headset_hz) && headset_hz >= MinGameRefreshHz && headset_hz <= MaxGameRefreshHz
        ? int(std::lround(headset_hz)) : 90;
}
std::wstring NativeIpd(const std::string &ini, bool bundled_runtime) {
    // The included runtime (0.3.1+) takes the eye distance per frame from vr.ini ipd_mm (live, the
    // in-game Menu + stick too) or the headset: "auto". A custom runtime may be older, and an older
    // runtime reads VR_NATIVE_IPD as a number only ("auto" would be 0: both eyes at one point, the
    // world huge): it gets the number, as before 0.3.1 (2026-10-18).
    if (bundled_runtime)
        return L"auto";
    float mm = 0;
    if (const auto value = VR::Ini::ValueOf(ini, "ipd_mm")) {
        try {
            mm = std::stof(*value);
        } catch (const std::exception &) {
        }
    }
    // 0 (or anything the game would not accept) is Standard: 64 mm for such a runtime. The page
    // allows 40..80, and Menu + stick in game up to 120.
    if (!(mm >= 40 && mm <= 120))
        mm = 64;
    return std::to_wstring(mm / 1000);
}
fs::path PatchFile(const fs::path &runtime) {
    for (const auto &folder :
         {runtime.parent_path(), ExecutableDirectory() / "runtime", ExecutableDirectory()}) {
        const auto file = folder / "bbvr_patch.xml";
        if (fs::is_regular_file(file))
            return file;
    }
    throw std::runtime_error("bbvr_patch.xml is missing. Use a complete package.");
}
using Common::Addons::SfoText;

std::string FileSha256(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("Cannot read executable");
    struct Hash {
        BCRYPT_ALG_HANDLE algorithm{};
        BCRYPT_HASH_HANDLE handle{};
        ~Hash() {
            if (handle)
                BCryptDestroyHash(handle);
            if (algorithm)
                BCryptCloseAlgorithmProvider(algorithm, 0);
        }
    } hash;
    if (BCryptOpenAlgorithmProvider(&hash.algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0 ||
        BCryptCreateHash(hash.algorithm, &hash.handle, nullptr, 0, nullptr, 0, 0) < 0)
        throw std::runtime_error("Cannot create SHA-256 hash");
    std::array<unsigned char, 64 * 1024> buffer;
    while (file) {
        file.read(reinterpret_cast<char *>(buffer.data()), std::streamsize(buffer.size()));
        const auto count = file.gcount();
        if (count && BCryptHashData(hash.handle, buffer.data(), ULONG(count), 0) < 0)
            throw std::runtime_error("Cannot hash executable");
    }
    if (file.bad() || !file.eof())
        throw std::runtime_error("Cannot finish reading executable");
    std::array<unsigned char, 32> digest{};
    if (BCryptFinishHash(hash.handle, digest.data(), ULONG(digest.size()), 0) < 0)
        throw std::runtime_error("Cannot finish SHA-256 hash");
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    for (const auto byte : digest) {
        out += hex[byte >> 4];
        out += hex[byte & 15];
    }
    return out;
}
std::string GameSupportInfo(const fs::path &eboot) {
    const auto files = ResolveGameFiles(eboot);
    std::string out = "Game metadata";
    for (const auto *key : {"TITLE_ID", "APP_VER", "VERSION"}) {
        std::optional<std::string> value;
        try {
            value = SfoText(files.metadata, key);
        } catch (const std::exception &) {
        }
        out += " " + std::string(key) + " " + value.value_or("unavailable");
    }
    std::string hash = "unavailable";
    try {
        hash = FileSha256(files.executable);
    } catch (const std::exception &) {
    }
    return out + "\nGame eboot.bin SHA-256 " + hash + "\n";
}
static bool ArgumentFitsCodePage(const std::wstring& text) {
    if (GetACP() == CP_UTF8)
        return true;
    BOOL lossy = FALSE;
    const int size = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, text.c_str(), -1,
                                         nullptr, 0, nullptr, &lossy);
    return size > 0 && !lossy;
}

std::wstring ArgumentPath(const fs::path &path) {
    const auto &text = path.native();
    if (std::all_of(text.begin(), text.end(), [](wchar_t c) { return c < 128; }))
        return text;
    // The Windows short name is plain ASCII when the volume keeps short names.
    std::wstring short_name(32768, L'\0');
    const DWORD size = GetShortPathNameW(text.c_str(), short_name.data(), DWORD(short_name.size()));
    short_name.resize(size < short_name.size() ? size : 0);
    if (!short_name.empty() && std::all_of(short_name.begin(), short_name.end(),
                                           [](wchar_t c) { return c < 128; }))
        return short_name;
    // Still fine when the system code page holds every character.
    if (ArgumentFitsCodePage(text))
        return text;
    throw std::runtime_error("The game cannot open " + PathText(path) +
                             ": its name has characters Windows passes on as '?'. Move it to a "
                             "folder whose name uses plain English letters.");
}
void CheckGameLibrary(const fs::path &game_root) {
    // Match /app0's loose-file order. Managed mods are confined to dvdroot_ps4.
    // Only the runtime can inspect .zar layers, so defer at the first such layer.
    bool have_update = false;
    for (std::wstring_view suffix : {L"-mods", L"-UPDATE", L"-patch", L""}) {
        if (have_update && suffix == L"-patch")
            continue;
        auto layer = game_root;
        layer += suffix;
        if (!fs::is_directory(layer)) {
            layer += L".zar";
            if (fs::is_regular_file(layer) && fs::file_size(layer) != 0)
                return;
            continue;
        }
        if (suffix == L"-UPDATE")
            have_update = true;
        const auto file = layer / "sce_module" / "libc.prx";
        std::error_code error;
        const auto status = fs::status(file, error);
        if (status.type() == fs::file_type::not_found || fs::is_directory(status))
            continue;
        if (error || !fs::is_regular_file(status) || std::ifstream(file, std::ios::binary).peek() == EOF)
            throw std::runtime_error("Bloodborne cannot read " + PathText(file) +
                                     ". Check that the file is accessible and isn't empty.");
        return;
    }
    throw std::runtime_error("Bloodborne needs sce_module/libc.prx. Select a complete 1.09 game "
                             "folder in Setup. For a separate update, put the base and update "
                             "folders side by side (for example CUSA03173 and CUSA03173-UPDATE) "
                             "and select the base folder.");
}
std::wstring GameArgumentPath(const fs::path &game) {
    // A short name for the game folder can hide sibling overlays. Preserve its
    // spelling whenever Windows can pass it to the runtime without conversion loss.
    const auto folder = game.parent_path();
    const auto name = folder.filename().native();
    if (!name.empty() && ArgumentFitsCodePage(name))
        return (fs::path(ArgumentPath(folder.parent_path())) / name / game.filename()).native();
    const fs::path argument = ArgumentPath(game);
    if (argument.parent_path().filename() != folder.filename()) {
        const auto original = Mods::GameRoot(game);
        const auto passed = Mods::GameRoot(argument);
        bool same = fs::equivalent(original, passed);
        for (const auto* suffix : {L"-mods", L"-UPDATE", L"-patch", L"-mods.zar", L"-UPDATE.zar", L"-patch.zar"}) {
            auto a = original, b = passed;
            a += suffix;
            b += suffix;
            const bool left = fs::exists(a), right = fs::exists(b);
            if (left != right || (left && !fs::equivalent(a, b)))
                same = false;
        }
        if (!same)
            throw std::runtime_error("Windows short names hide your game or update folder. "
                                     "Move it to a folder with a plain English name and keep the folders together.");
    }
    return argument.native();
}
fs::path ExecutableDirectory() {
    std::wstring path(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
    if (!size || size >= path.size())
        WinError("Cannot locate the launcher");
    path.resize(size);
    return fs::path(path).parent_path();
}
fs::path LocalAppData() {
    PWSTR value = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &value)))
        throw std::runtime_error("Cannot locate your local application data.");
    fs::path out = value;
    CoTaskMemFree(value);
    return out;
}
Paths Paths::Default() {
    const auto base = LocalAppData();
    const auto now = base / DataFolderName;
    // Not moved (MigrateLegacyData could not): the old folder stays in use, nothing is lost.
    std::error_code error;
    if (!fs::exists(now, error) && fs::exists(base / LegacyDataFolderName, error))
        return {base / LegacyDataFolderName};
    return {now};
}
// Profile paths under the old data folder, rewritten for the new one (case-insensitive prefix).
static std::string Rebase(const std::string &text, const fs::path &from, const fs::path &to) {
    const std::wstring value = Wide(text), prefix = from.native();
    if (value.size() < prefix.size() ||
        _wcsnicmp(value.c_str(), prefix.c_str(), prefix.size()) != 0 ||
        (value.size() > prefix.size() && value[prefix.size()] != L'\\' &&
         value[prefix.size()] != L'/'))
        return text;
    return Utf8(to.native() + value.substr(prefix.size()));
}
bool MigrateLegacyData() {
    return MigrateLegacyData(LocalAppData());
}
bool MigrateLegacyData(const fs::path &base) {
    const auto old = base / LegacyDataFolderName, now = base / DataFolderName;
    std::error_code error;
    if (fs::exists(now, error) || !fs::is_directory(old, error))
        return false;
    // Never while the game runs: its saves, settings and caches are in there.
    if (RuntimeRunning())
        return false;
    // The profile rewritten before anything moves, so a failure leaves everything as it was.
    std::optional<std::string> rewritten;
    if (const auto text = Read(old / "launcher.json"); !text.empty()) {
        try {
            auto json = Json::parse(text);
            for (const char *key : {"game", "saves", "runtime"})
                if (json.contains(key) && json[key].is_string())
                    json[key] = Rebase(json[key].get<std::string>(), old, now);
            rewritten = json.dump(2) + "\n";
        } catch (const std::exception &) {
            // Unreadable profile: moved as it is (Profile::Load also follows a moved save home).
        }
    }
    fs::rename(old, now, error); // same volume: instant; fails while something holds a file
    if (error)
        return false;
    if (rewritten) {
        try {
            Write(now / "launcher.json", *rewritten);
        } catch (const std::exception &) {
            fs::rename(now, old, error); // back as it was; the next start tries again
            return false;
        }
    }
    return true;
}
Profile Profile::Load(const Paths &paths) {
    Profile out;
    const auto text = Read(paths.Profile());
    if (!text.empty()) {
        const auto json = Json::parse(text);
        const auto stereo = json.value("stereo", Json{});
        out.stereo = stereo == "dibr" ? StereoChoice::Dibr
                     : stereo == "native" ? StereoChoice::Native : StereoChoice::Auto;
        const auto views = json.value("native_views", Json{});
        out.native_views = views == "multiview" ? NativeViews::Multiview
                           : views == "layers"  ? NativeViews::Layers
                                                : NativeViews::Auto;
        out.refresh_hz=json.value("refresh_hz",90);
        // A profile from before the choice existed (2026-10-21) follows the headset too, unless it
        // kept a rate other than the old default 90: that one was picked by hand.
        out.follow_headset=json.value("follow_headset",
                                      !json.contains("refresh_hz") || json.value("refresh_hz",90)==90);
        out.intel_sfx_workaround = json.value("intel_sfx_workaround", true);
        out.non_aggro = json.value("non_aggro", false);
        out.flat_screen = json.value("flat_screen", false);
        out.flat_first_person = json.value("flat_first_person", false);
        out.free_camera = json.value("free_camera", false);
        out.headset = json.value("headset", "");
        if(!ValidGameRefreshHz(out.refresh_hz))out.refresh_hz=90;
        out.game = json.value("game", "");
        out.dlc = json.value("dlc", "");
        out.saves = json.value("saves", "");
        out.runtime = json.value("runtime", "");
        out.fullscreen_chosen = json.value("fullscreen_chosen", false);
        out.fullscreen = out.fullscreen_chosen && json.value("fullscreen", false);
        out.stream_mirror = json.value("stream_mirror", false);
        out.mirror_stabilization = json.value("mirror_stabilization", false);
        out.check_updates_chosen = json.value("check_updates_chosen", false);
        out.check_updates =
            out.check_updates_chosen ? json.value("check_updates", true) : true;
        // Always the included runtime (2026-10-18): players pointed the launcher at their
        // own shadPS4, which lacks the VR renderer, its fixes and patches, and crashed or rendered
        // the world huge. A saved custom choice (use_bundled_runtime false) is ignored.
        out.use_bundled_runtime = true;
    }
    if (out.saves.empty()) {
        out.saves = PathText(paths.User() / "home");
        fs::create_directories(Path(out.saves));
    }
    // A save home still inside the old data folder after the move (an unreadable profile moved as
    // it was): the same place in the new one.
    if (std::error_code error; paths.root.filename() == DataFolderName &&
                               !fs::exists(Path(out.saves), error)) {
        const auto moved =
            Rebase(out.saves, paths.root.parent_path() / LegacyDataFolderName, paths.root);
        if (moved != out.saves && fs::exists(Path(moved), error))
            out.saves = moved;
    }
    const auto bundled = ExecutableDirectory() / "runtime" / "shadps4.exe";
    if (out.use_bundled_runtime)
        out.runtime = fs::is_regular_file(bundled) ? PathText(bundled) : std::string{};
    return out;
}
void Profile::Save(const Paths &paths) const {
    if (!ValidGameRefreshHz(refresh_hz)) throw std::runtime_error("Invalid game frame-rate cap.");
    Write(paths.Profile(), Json{{"game", game},{"dlc",dlc},{"refresh_hz",refresh_hz},{"follow_headset",follow_headset},
                                {"intel_sfx_workaround", intel_sfx_workaround},
                                {"non_aggro", non_aggro},
                                {"flat_screen", flat_screen},
                                {"flat_first_person", flat_first_person},
                                {"free_camera", free_camera},
                                {"headset", headset},
                                {"stereo", stereo == StereoChoice::Dibr ? "dibr"
                                           : stereo == StereoChoice::Native ? "native" : "auto"},
                                {"native_views",
                                 native_views == NativeViews::Multiview ? "multiview"
                                 : native_views == NativeViews::Layers  ? "layers"
                                                                        : "auto"},
                                {"saves", saves},
                                {"runtime", runtime},
                                {"fullscreen", fullscreen},
                                {"fullscreen_chosen", fullscreen_chosen},
                                {"stream_mirror", stream_mirror},
                                {"mirror_stabilization", mirror_stabilization},
                                {"check_updates", check_updates},
                                {"check_updates_chosen", check_updates_chosen},
                                {"use_bundled_runtime", use_bundled_runtime}}
                                   .dump(2) +
                               "\n");
}
// The Old Hunters' three areas in the game's own files: Hunter's Nightmare (m34), the Research
// Hall (m35) and the Fishing Hamlet (m36), each its map folder and its MapStudio layout. The Game
// of the Year Edition carries the DLC's licence itself: with no add-on mounted its saves mark the
// DLC in use (userdata0010 byte 0x16 = 1; CUSA00900 without the add-on: 0, 2026-11-03). The areas
// are in every 1.09 game folder, licensed or not, so they only show this edition's folder is
// complete; they never prove the DLC for another edition.
DlcStatus ResolveDlc(const Paths& paths, const Profile& profile) {
    const auto game = fs::absolute(GameExecutable(Path(profile.game))).parent_path();
    const auto title = SfoText(ResolveGameFiles(game / "eboot.bin").metadata, "TITLE_ID");
    if (!title || !Common::Addons::TitleId(*title))
        return {{}, "Cannot detect DLC: the game's TITLE_ID is missing or invalid.", false};
    fs::path configured;
    const auto text = Read(paths.Config());
    if (!text.empty()) {
        const auto json = Json::parse(text);
        // Most configs have no addon_install_dir (or an empty one): no configured folder, not an
        // error (Path("") throws "Choose a folder or file first.", which blocked every launch).
        if (json.contains("General") && json["General"].is_object()) {
            const auto& general = json["General"];
            if (general.contains("addon_install_dir") && general["addon_install_dir"].is_string() &&
                !VR::Ini::Trim(general["addon_install_dir"].get<std::string>()).empty())
                configured = Path(general["addon_install_dir"].get<std::string>());
        }
    }
    // The runtime starts in the data directory, not the launcher's working directory.
    // Resolve typed paths now; existing relative runtime config is relative to that data root.
    const auto data_root = fs::absolute(paths.root);
    if (!configured.empty() && configured.is_relative()) configured = data_root / configured;
    const auto requested = profile.dlc.empty() ? fs::path{} : fs::absolute(Path(profile.dlc));
    const auto selected = Common::Addons::Find(game, requested, configured,
                                               data_root/"user"/"addcont", *title, "SPEXPANSIONDLC03");
    // The Game of the Year Edition (CUSA03173) has The Old Hunters in the game itself: said to be
    // included only when its three areas are really in the game folder (BundledOldHunters).
    const bool bundled = *title == "CUSA03173";
    const bool bundled_found = bundled && BundledOldHunters(game);
    const std::string bundled_missing =
        "The Old Hunters not found: this edition includes it, but its areas are missing from the "
        "game folder (the game starts without it).";
    if (!selected.scan.entries.empty()) {
        const bool hunters = std::any_of(selected.scan.entries.begin(), selected.scan.entries.end(),
            [](const auto& e){ return e.label == "SPEXPANSIONDLC03"; });
        std::string message = hunters ? "DLC FOUND: The Old Hunters."
            : bundled_found ? "DLC INCLUDED: The Old Hunters is built into this edition."
            : bundled       ? bundled_missing
                            : "Additional content detected.";
        if (selected.scan.limited || selected.scan.unreadable)
            message += " (Some folders could not be checked; choose the DLC folder directly.)";
        return {selected.root, message, true, hunters || bundled_found};
    }
    // A stale separate-DLC choice must not block an edition with bundled DLC.
    if (bundled)
        return {data_root/"user"/"addcont",
                bundled_found ? "DLC INCLUDED: The Old Hunters is built into this edition."
                              : bundled_missing,
                true, bundled_found};
    if (!profile.dlc.empty())
        return {selected.root, "No compatible extracted DLC found for " + *title +
            " (the game starts without it). Choose the add-on itself, its parent, or an addcont "
            "folder. Each add-on needs sce_sys/param.sfo with matching game metadata; PKG files "
            "and folder names alone are not enough. Clear this field to use automatic discovery.", false};
    std::string message = "The Old Hunters not detected (the game starts without it). If installed elsewhere, choose its folder below.";
    if (selected.scan.limited || selected.scan.unreadable)
        message += " Some folders could not be checked; choose the DLC folder directly.";
    return {selected.root, message, true, false};
}
void ValidateSetup(const Profile &profile) {
    if (!ValidGameRefreshHz(profile.refresh_hz)) throw std::runtime_error("Invalid game frame-rate cap.");
    if (profile.game.empty())
        throw std::runtime_error("Choose your game folder to begin.");
    GameExecutable(Path(profile.game));
    const auto runtime = Path(profile.runtime);
    if (!fs::is_regular_file(runtime) || _wcsicmp(runtime.filename().c_str(), L"shadps4.exe") != 0)
        throw std::runtime_error(
            "The bundled VR runtime is missing. Open Bldbrne-VR from a complete installation.");
    const auto home = NormalizeSaveHome(Path(profile.saves));
    if (!fs::is_directory(home))
        throw std::runtime_error("The save home folder does not exist.");
    auto installation = ExecutableDirectory();
    if (installation.filename() == "current" &&
        fs::exists(installation.parent_path() / "Update.exe"))
        installation = installation.parent_path();
    const auto install_text = fs::weakly_canonical(installation).native();
    const auto home_text = fs::weakly_canonical(home).native();
    const auto prefix = install_text + fs::path::preferred_separator;
    if (_wcsicmp(home_text.c_str(), install_text.c_str()) == 0 ||
        _wcsnicmp(home_text.c_str(), prefix.c_str(), prefix.size()) == 0)
        throw std::runtime_error("Choose a save home outside the application installation so "
                                 "updates and uninstalling cannot remove it.");
}
fs::path SaveBackupRoot(const Paths &paths) {
    return paths.root / "save_backups";
}
static bool Numbered(const fs::path &name) {
    const auto text = name.native();
    return !text.empty() &&
           std::all_of(text.begin(), text.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
}
// Bloodborne's save folders (the title IDs bbvr_patch.xml lists): other games' saves in a shared
// shadPS4 home are neither copied nor touched.
static bool BloodborneSave(const fs::path &name) {
    static constexpr const wchar_t *ids[]{L"CUSA00207", L"CUSA00208", L"CUSA00299", L"CUSA00900",
                                          L"CUSA01363", L"CUSA03014", L"CUSA03023", L"CUSA03173"};
    return std::any_of(std::begin(ids), std::end(ids),
                       [&](const wchar_t *id) { return _wcsicmp(name.c_str(), id) == 0; });
}
// home/<user>/savedata/<Bloodborne ID> folders, as paths relative to `root`.
static std::vector<fs::path> SaveFolders(const fs::path &root) {
    std::vector<fs::path> out;
    std::error_code error;
    for (const auto &user : fs::directory_iterator(root, error)) {
        if (!user.is_directory() || !Numbered(user.path().filename()))
            continue;
        for (const auto &game : fs::directory_iterator(user.path() / "savedata", error))
            if (game.is_directory() && BloodborneSave(game.path().filename()))
                out.push_back(fs::relative(game.path(), root));
    }
    std::sort(out.begin(), out.end());
    return out;
}
// Every save file's path, size and time: equal fingerprints mean nothing changed.
static std::string SaveFingerprint(const fs::path &root) {
    std::vector<std::string> lines;
    for (const auto &folder : SaveFolders(root))
        for (const auto &file : fs::recursive_directory_iterator(root / folder)) {
            if (!file.is_regular_file())
                continue;
            lines.push_back(PathText(fs::relative(file.path(), root)) + "|" +
                            std::to_string(file.file_size()) + "|" +
                            std::to_string(file.last_write_time().time_since_epoch().count()));
        }
    std::sort(lines.begin(), lines.end());
    std::string out;
    for (const auto &line : lines)
        out += line + "\n";
    return out;
}
// Folder names are UTC (YYYYMMDD-HHMMSS-mmm[-NN]) so they sort by age even when the clock's
// time zone or daylight saving changes; the label is the local time.
static std::string BackupLabel(const std::string &name) {
    SYSTEMTIME utc{}, local{};
    utc.wYear = WORD(std::atoi(name.substr(0, 4).c_str()));
    utc.wMonth = WORD(std::atoi(name.substr(4, 2).c_str()));
    utc.wDay = WORD(std::atoi(name.substr(6, 2).c_str()));
    utc.wHour = WORD(std::atoi(name.substr(9, 2).c_str()));
    utc.wMinute = WORD(std::atoi(name.substr(11, 2).c_str()));
    utc.wSecond = WORD(std::atoi(name.substr(13, 2).c_str()));
    if (!SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
        local = utc;
    char text[32];
    snprintf(text, sizeof(text), "%04u-%02u-%02u %02u:%02u:%02u", local.wYear, local.wMonth,
             local.wDay, local.wHour, local.wMinute, local.wSecond);
    return text;
}
std::vector<SaveBackup> SaveBackups(const Paths &paths) {
    std::vector<SaveBackup> out;
    std::error_code error;
    for (const auto &entry : fs::directory_iterator(SaveBackupRoot(paths), error)) {
        const auto name = PathText(entry.path().filename());
        // A partial copy starts with '.'.
        if (!entry.is_directory() || name.size() < 19 || name[0] == '.' ||
            !fs::exists(entry.path() / "fingerprint.txt"))
            continue;
        out.push_back({entry.path(), BackupLabel(name)});
    }
    std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) {
        return a.folder.filename().native() > b.folder.filename().native();
    });
    return out;
}
fs::path BackupSaves(const Paths &paths, const fs::path &home) {
    if (!fs::is_directory(home))
        return {};
    const auto fingerprint = SaveFingerprint(home);
    if (fingerprint.empty())
        return {};
    auto backups = SaveBackups(paths);
    if (!backups.empty() && Read(backups.front().folder / "fingerprint.txt") == fingerprint)
        return {};
    const auto root = SaveBackupRoot(paths);
    fs::create_directories(root);
    // Partial copies a failed backup left behind.
    std::error_code error;
    for (const auto &entry : fs::directory_iterator(root, error))
        if (entry.path().filename().native().starts_with(L"."))
            fs::remove_all(entry.path(), error);
    SYSTEMTIME t{};
    GetSystemTime(&t);
    wchar_t stamp[32]{};
    swprintf_s(stamp, L"%04u%02u%02u-%02u%02u%02u-%03u", t.wYear, t.wMonth, t.wDay, t.wHour,
               t.wMinute, t.wSecond, t.wMilliseconds);
    auto folder = root / stamp;
    for (int n = 2; fs::exists(folder); ++n) {
        wchar_t suffix[8]{};
        swprintf_s(suffix, L"-%02d", n);
        folder = root / (std::wstring(stamp) + suffix);
    }
    const auto partial = root / (L"." + folder.filename().native());
    for (const auto &save : SaveFolders(home)) {
        fs::create_directories((partial / save).parent_path());
        fs::copy(home / save, partial / save, fs::copy_options::recursive);
    }
    Write(partial / "fingerprint.txt", fingerprint);
    fs::rename(partial, folder);
    // Retire the oldest, never the one just made (a clock set back would sort it last).
    backups = SaveBackups(paths);
    size_t kept = 1;
    for (const auto &backup : backups)
        if (backup.folder != folder && ++kept > MaxSaveBackups)
            fs::remove_all(backup.folder, error);
    return folder;
}
fs::path LaunchBackup(const Paths &paths, const fs::path &home) {
    if (auto made = BackupSaves(paths, home); !made.empty())
        return made;
    // Unchanged since the newest backup: that one holds these very saves.
    const auto fingerprint = SaveFingerprint(home);
    const auto backups = SaveBackups(paths);
    if (!fingerprint.empty() && !backups.empty() &&
        Read(backups.front().folder / "fingerprint.txt") == fingerprint)
        return backups.front().folder;
    return {};
}
void RestoreSaves(const Paths &paths, const fs::path &home, const fs::path &backup) {
    if (!fs::exists(backup / "fingerprint.txt"))
        throw std::runtime_error("That backup is incomplete.");
    const auto saves = SaveFolders(backup);
    if (saves.empty())
        throw std::runtime_error("That backup holds no saves.");
    // Stage the copy first: backing up the current saves may retire the oldest backup.
    struct StagedSave {
        fs::path stage, target, journal;
    };
    std::vector<StagedSave> staged;
    for (const auto &save : saves) {
        const auto target = home / save;
        const auto stage = fs::path(target.native() + L".restoring");
        fs::remove_all(stage);
        fs::create_directories(stage.parent_path());
        fs::copy(backup / save, stage, fs::copy_options::recursive);
        auto title = save.filename().string();
        for (auto &c : title)
            if (c >= 'a' && c <= 'z')
                c = static_cast<char>(c - 'a' + 'A');
        const VR::SoftSave::SaveLocation location{save.parent_path().parent_path().string(), title};
        staged.push_back({stage, target, VR::SoftSave::ManualRestoreJournal(home, location, stage)});
    }
    // Finish unrelated titles before superseding any pending recovery.
    std::stable_partition(staged.begin(), staged.end(),
                          [](const StagedSave &save) { return save.journal.empty(); });
    BackupSaves(paths, home);
    // All or nothing (12-14 review): every save goes in first, and only then are the recovery
    // journals they supersede set aside. Any failure puts back every save already installed and
    // every journal already set aside, so no title is left half restored.
    struct Installed {
        fs::path stage, target, replaced;
        bool had;
    };
    std::vector<Installed> installed;
    std::vector<std::pair<fs::path, fs::path>> retired; // journal, its set-aside name
    std::error_code error;
    try {
        for (const auto &[stage, target, journal] : staged) {
            const auto replaced = fs::path(target.native() + L".replaced");
            fs::remove_all(replaced, error);
            const bool had = fs::exists(target);
            if (had)
                fs::rename(target, replaced);
            try {
                fs::rename(stage, target);
            } catch (...) {
                if (had)
                    fs::rename(replaced, target, error);
                throw;
            }
            installed.push_back({stage, target, replaced, had});
        }
        for (const auto &save : staged) {
            if (save.journal.empty())
                continue;
            if (!fs::exists(save.journal))
                throw std::runtime_error("Missing recovery journal.");
            const auto aside = fs::path(save.journal.native() + L".retired");
            fs::remove(aside, error);
            fs::rename(save.journal, aside);
            retired.push_back({save.journal, aside});
        }
    } catch (const std::exception &) {
        // Put the current saves and their pending recoveries back; the saves are also in the
        // newest backup.
        for (auto it = retired.rbegin(); it != retired.rend(); ++it)
            fs::rename(it->second, it->first, error);
        for (auto it = installed.rbegin(); it != installed.rend(); ++it) {
            fs::rename(it->target, it->stage, error);
            if (it->had)
                fs::rename(it->replaced, it->target, error);
        }
        throw std::runtime_error("Could not restore the saves (a file may be in use). Your "
                                 "current saves were kept.");
    }
    for (const auto &[journal, aside] : retired)
        fs::remove(aside, error);
    for (const auto &save : installed)
        fs::remove_all(save.replaced, error);
}
bool DlssIncluded(const fs::path &runtime) {
    const auto folder = runtime.parent_path() / "dlss";
    return IsFile(folder / "nvngx_dlss.dll") && IsFile(folder / "vr_dlss_stereo.dll");
}
bool Fsr31Included(const fs::path &runtime) {
    return IsFile(runtime.parent_path() / "fsr31" / "vr_fsr31_stereo.dll");
}
// FSR 4.1: its bridge and AMD's signed loader and upscaler (FSR SDK 2.4.0) in runtime/fsr41.
bool Fsr41Included(const fs::path &runtime) {
    const auto folder = runtime.parent_path() / "fsr41";
    return IsFile(folder / "vr_fsr41_stereo.dll") &&
           IsFile(folder / "amd_fidelityfx_loader_vk.dll") &&
           IsFile(folder / "amd_fidelityfx_upscaler_vk.dll");
}
bool Fsr4Included(const fs::path &runtime) {
    const auto folder = runtime.parent_path() / "fsr4";
    return IsFile(folder / "vr_fsr4_stereo.dll") &&
           IsFile(folder / "fsr4_shaders" / "LICENSE-FSR4-v07.txt");
}
DWORD RestartedProcess(DWORD pid) {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return 0;
    PROCESSENTRY32W entry{sizeof(entry)};
    DWORD found = 0;
    for (BOOL next = Process32FirstW(snapshot, &entry); next && !found;
         next = Process32NextW(snapshot, &entry))
        if (entry.th32ParentProcessID == pid && _wcsicmp(entry.szExeFile, L"shadps4.exe") == 0)
            found = entry.th32ProcessID;
    CloseHandle(snapshot);
    return found;
}
std::string ExitReason(DWORD code) {
    switch (code) {
    case VR::SoftSave::RecoveryExitCode:
        return "an interrupted soft-save recovery";
    case 0:
        return {};
    case 1:
        return "it could not start";
    case 0x80000003:
        return "an internal check failed";
    case 0xC0000005:
        return "a memory access error";
    case 0xC00000FD:
        return "a stack overflow";
    case 0xC0000409:
        return "a fatal runtime error";
    case 20000:
    case 20001:
    case 20002:
        return "an unhandled error";
    }
    char text[32];
    snprintf(text, sizeof(text), "error 0x%08lX", code);
    return text;
}
fs::path LogFile(const Paths &paths) {
    const auto folder = paths.User() / "log";
    if (IsFile(folder / "shad_log.txt"))
        return folder / "shad_log.txt";
    fs::path newest;
    fs::file_time_type newest_time{};
    std::error_code error;
    for (const auto &entry : fs::directory_iterator(folder, error)) {
        const auto time = entry.last_write_time(error);
        if (!error && entry.path().extension() == ".log" && (newest.empty() || time > newest_time)) {
            newest = entry.path();
            newest_time = time;
        }
    }
    return newest;
}
// The game's crash record (src/common/crash_record.h: user/log/crash.txt, written by every build,
// the play build too): its newest lines when it changed in the last few minutes (this crash).
static std::vector<std::string> RecentCrashRecord(const Paths &paths) {
    std::vector<std::string> out;
    const auto file = paths.User() / "log" / "crash.txt";
    std::error_code error;
    const auto written = fs::last_write_time(file, error);
    if (error || fs::file_time_type::clock::now() - written > std::chrono::minutes(5))
        return out;
    std::istringstream lines(Read(file));
    std::vector<std::string> all;
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!line.empty())
            all.push_back(line);
    }
    // Keep the last three notes, including their indented diagnostic lines. Cap the output
    // even if a damaged record consists entirely of continuation lines.
    size_t first = all.size();
    size_t notes = 0;
    while (first > 0 && all.size() - first < 64) {
        --first;
        if (all[first].front() != ' ' && ++notes == 3)
            break;
    }
    for (size_t i = first; i < all.size(); ++i) {
        if (all[i].find("out of memory") != std::string::npos) {
            out.push_back("The PC ran out of memory (graphics memory, or RAM and page file). Close "
                          "other programs, keep 30 GB or more free on the system drive (Windows "
                          "grows its page file there), or lower Graphics > Scaling.");
            break;
        }
    }
    for (size_t i = first; i < all.size(); ++i)
        out.push_back("Crash record: " + all[i]);
    if (!out.empty())
        out.push_back("Details for a report: " + PathText(file));
    return out;
}

std::vector<std::string> LogProblems(const Paths &paths, size_t max) {
    std::vector<std::string> out;
    const auto file = LogFile(paths);
    if (file.empty())
        return RecentCrashRecord(paths); // the play build: no log, but its crash record
    // The tail is enough: a crash is logged last.
    std::ifstream in(file, std::ios::binary);
    in.seekg(0, std::ios::end);
    const auto size = std::streamoff(in.tellg());
    if (!in || size <= 0)
        return out;
    const auto start = std::max<std::streamoff>(0, size - 256 * 1024);
    in.seekg(start);
    std::string tail(size_t(size - start), '\0');
    in.read(tail.data(), std::streamsize(tail.size()));
    size_t at = 0;
    while (at < tail.size()) {
        auto end = tail.find('\n', at);
        if (end == std::string::npos)
            end = tail.size();
        auto line = tail.substr(at, end - at);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.find("<Critical>") != std::string::npos ||
            line.find("<Error>") != std::string::npos) {
            out.push_back(line.size() > 400 ? line.substr(0, 400) + "..." : line);
            if (out.size() > max)
                out.erase(out.begin());
        }
        at = end + 1;
    }
    for (auto &line : RecentCrashRecord(paths))
        out.push_back(std::move(line));
    return out;
}
bool ShaderCacheReady(const Paths &paths, std::optional<std::string_view> kind) {
    std::error_code error;
    for (const auto &entry : fs::directory_iterator(paths.User() / "cache", error))
        if (entry.is_directory(error) && IsFile(entry.path() / "profile.bin") &&
            (!kind || VR::ShaderCacheName::IsFolder(entry.path().filename().string(), *kind)))
            return true;
    return false;
}
std::string_view ShaderCacheKind(const Profile &profile, StereoPreset preset) {
    return VR::ShaderCacheName::Suffix(preset == StereoPreset::Native && !profile.flat_screen,
                                       !profile.flat_screen);
}
// A game's folder of compiled shaders: named by its title ID (CUSA03173, CUSA03173-flat: core/vr/
// shader_cache_name.h), or holding the cache's own profile.bin. The cache folder's other tenants (red-zone, zar_meta, vr-dlss) are not shaders
// and stay.
static std::vector<fs::path> ShaderCacheFolders(const Paths &paths) {
    std::vector<fs::path> out;
    std::error_code error;
    for (const auto &entry : fs::directory_iterator(paths.User() / "cache", error)) {
        if (!entry.is_directory(error))
            continue;
        if (VR::ShaderCacheName::IsFolder(entry.path().filename().string()) || IsFile(entry.path() / "profile.bin"))
            out.push_back(entry.path());
    }
    return out;
}
uint64_t ShaderCacheBytes(const Paths &paths) {
    uint64_t bytes = 0;
    for (const auto &folder : ShaderCacheFolders(paths)) {
        std::error_code error;
        for (fs::recursive_directory_iterator at(folder, error), end; !error && at != end;
             at.increment(error)) {
            std::error_code size_error;
            const auto size = at->is_regular_file(size_error) ? at->file_size(size_error) : 0;
            if (!size_error)
                bytes += size;
        }
    }
    return bytes;
}
uint64_t ClearShaderCache(const Paths &paths) {
    const auto folders = ShaderCacheFolders(paths);
    std::error_code error;
    // A running game keeps its folder's lock file open without sharing (common/shader_cache_lock.h).
    // Every lock file goes first: if one is held, nothing else has been removed yet.
    for (const auto &folder : folders) {
        const auto lock = folder / ".bbvr-cache.lock";
        if (fs::exists(lock, error) && !fs::remove(lock, error))
            throw std::runtime_error(
                "The game is using its shader cache. Close the game, then try again.");
    }
    const uint64_t bytes = ShaderCacheBytes(paths);
    for (const auto &folder : folders) {
        fs::remove_all(folder, error);
        if (error)
            throw std::runtime_error("Could not remove the shader cache in " + folder.string() +
                                     ": " + error.message());
    }
    return bytes;
}
std::string OpenXrRuntime() {
    wchar_t value[4096]{};
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1", L"ActiveRuntime",
                     RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS ||
        !IsFile(value))
        return {};
    try {
        const auto json = Json::parse(Read(value));
        const auto name = json.at("runtime").value("name", std::string{});
        if (!name.empty())
            return name;
    } catch (const std::exception &) {
    }
    return PathText(fs::path(value).stem());
}
bool Dlss5Included(const fs::path &runtime) {
    if (!DlssIncluded(runtime) || !IsFile(runtime.parent_path() / "dlss" / "nvngx.dll_dlssnr.dll"))
        return false;
    // Mapped without running it or loading what it imports: only its export table is read.
    const HMODULE bridge = LoadLibraryExW((runtime.parent_path() / "dlss" / "vr_dlss_stereo.dll").c_str(),
                                          nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (!bridge)
        return false;
    const bool neural = GetProcAddress(bridge, "VrDlssSetNeuralConfig") != nullptr &&
                        GetProcAddress(bridge, "VrDlssSetNeuralRuntime") != nullptr;
    FreeLibrary(bridge);
    return neural;
}
namespace {
std::wstring RegistryText(HKEY root, const wchar_t *key, const wchar_t *value) {
    wchar_t text[1024]{};
    DWORD size = sizeof(text);
    if (RegGetValueW(root, key, value, RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS)
        return {};
    return text;
}
// The folders games are installed in: every Steam library's steamapps/common, Epic's install
// locations, and the Xbox app's and Epic's default folders on each drive.
std::vector<fs::path> GameFolders() {
    std::vector<fs::path> roots, out;
    const auto steam = RegistryText(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
    if (!steam.empty()) {
        roots.push_back(fs::path(steam) / "steamapps" / "common");
        // libraryfolders.vdf lines: "path"		"D:\\SteamLibrary"
        std::istringstream vdf(Read(fs::path(steam) / "steamapps" / "libraryfolders.vdf"));
        for (std::string line; std::getline(vdf, line);) {
            const auto key = line.find("\"path\"");
            if (key == std::string::npos)
                continue;
            const auto open = line.find('"', key + 6), close = line.rfind('"');
            if (open == std::string::npos || close <= open)
                continue;
            std::string path;
            for (size_t i = open + 1; i < close; ++i) {
                path += line[i];
                if (line[i] == '\\' && i + 1 < close && line[i + 1] == '\\')
                    ++i;
            }
            roots.push_back(fs::path(Wide(path)) / "steamapps" / "common");
        }
    }
    std::error_code error;
    for (const auto &item :
         fs::directory_iterator("C:/ProgramData/Epic/EpicGamesLauncher/Data/Manifests", error)) {
        if (item.path().extension() != ".item")
            continue;
        try {
            const auto json = Json::parse(Read(item.path()));
            if (json.contains("InstallLocation"))
                out.push_back(fs::path(Wide(json["InstallLocation"].get<std::string>())));
        } catch (const std::exception &) {
        }
    }
    for (wchar_t drive = L'C'; drive <= L'Z'; ++drive) {
        const std::wstring root{drive, L':', L'\\'};
        if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED)
            continue;
        for (const wchar_t *folder :
             {L"XboxGames", L"Program Files\\Epic Games", L"SteamLibrary\\steamapps\\common"})
            roots.push_back(fs::path(root) / folder);
    }
    for (const auto &root : roots) {
        for (const auto &item : fs::directory_iterator(root, error))
            if (item.is_directory(error))
                out.push_back(item.path());
        error.clear();
    }
    return out;
}
bool SameName(const fs::path &path, const wchar_t *name) {
    return _wcsicmp(path.filename().c_str(), name) == 0;
}
} // namespace
std::vector<Dlss5Found> FindDlss5(const fs::path &runtime) {
    std::vector<fs::path> files;
    std::error_code error;
    const auto options = fs::directory_options::skip_permission_denied;
    // A game keeps it in its own folder or a few folders down (bin/, Binaries/Win64/...).
    for (const auto &game : GameFolders()) {
        for (fs::recursive_directory_iterator it(game, options, error), end; !error && it != end;
             it.increment(error)) {
            if (it.depth() >= 4)
                it.disable_recursion_pending();
            if (SameName(it->path(), VR::Dlss5File::Name))
                files.push_back(it->path());
        }
        error.clear();
    }
    // NVIDIA's driver keeps the DLSS files it downloads under NGX/models/<feature>/versions.
    for (fs::recursive_directory_iterator it("C:/ProgramData/NVIDIA/NGX/models", options, error), end;
         !error && it != end; it.increment(error)) {
        if (it->is_regular_file(error) && PathText(it->path()).find("dlssnr") != std::string::npos)
            files.push_back(it->path());
    }
    error.clear();
    files.push_back(runtime.parent_path() / "dlss" / VR::Dlss5File::Name);
    std::vector<Dlss5Found> out;
    for (const auto &file : files) {
        if (!IsFile(file) || std::any_of(out.begin(), out.end(), [&](const Dlss5Found &f) {
                return fs::equivalent(f.file, file, error);
            }))
            continue;
        out.push_back({file, VR::Dlss5File::Verify(file)});
    }
    std::stable_sort(out.begin(), out.end(), [](const Dlss5Found &a, const Dlss5Found &b) {
        if (a.check.ok != b.check.ok)
            return a.check.ok;
        return VR::Dlss5File::Newer(a.check.version, b.check.version);
    });
    return out;
}
VR::Dlss5File::Check AddDlss5(const Paths &paths, const fs::path &from) {
    const auto source = VR::Dlss5File::Verify(from);
    if (!source.ok)
        throw std::runtime_error(source.problem);
    const auto target = VR::Dlss5File::InUser(paths.User());
    std::error_code error;
    if (fs::equivalent(from, target, error))
        return source;
    fs::create_directories(target.parent_path());
    auto temporary = target;
    temporary += ".new";
    fs::copy_file(from, temporary, fs::copy_options::overwrite_existing);
    const auto copy = VR::Dlss5File::Verify(temporary);
    if (!copy.ok) {
        fs::remove(temporary, error);
        throw std::runtime_error("The copy failed its check: " + copy.problem);
    }
    fs::rename(temporary, target);
    return copy;
}
void RemoveDlss5(const Paths &paths) {
    std::error_code error;
    fs::remove(VR::Dlss5File::InUser(paths.User()), error);
    if (error)
        throw std::runtime_error("Cannot remove the DLSS 5 file: " + error.message());
}
std::string NvidiaDriver(uint64_t umd) {
    // 32.0.15.6094 -> 560.94: the last digit of the third part and the fourth part.
    const auto value = (umd >> 16 & 0xffff) % 10 * 10000 + (umd & 0xffff);
    const auto text = std::to_string(value);
    return text.size() < 3 ? text : text.substr(0, text.size() - 2) + "." + text.substr(text.size() - 2);
}
namespace {
// The card's multiview features through the system Vulkan loader, matched to the DXGI adapter by
// vendor and device id. Unknown (no loader, no match, an error): nothing is assumed.
struct MultiviewSupport {
    bool known{}, multiview{}, geometry{}, tessellation{};
};
MultiviewSupport ProbeMultiview(UINT vendor, UINT device) {
    MultiviewSupport out;
    const HMODULE lib = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib)
        return out;
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(lib, "vkGetInstanceProcAddr")));
    const auto create =
        gipa ? reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance")) : nullptr;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Bldbrne-VR launcher";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    if (create && create(&info, nullptr, &instance) == VK_SUCCESS && instance) {
        const auto destroy =
            reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
        const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
            gipa(instance, "vkEnumeratePhysicalDevices"));
        const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
            gipa(instance, "vkGetPhysicalDeviceProperties"));
        const auto features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
            gipa(instance, "vkGetPhysicalDeviceFeatures2"));
        uint32_t count = 0;
        if (enumerate && properties && features &&
            enumerate(instance, &count, nullptr) == VK_SUCCESS) {
            std::vector<VkPhysicalDevice> devices(count);
            if (enumerate(instance, &count, devices.data()) >= VK_SUCCESS)
                for (uint32_t i = 0; i < count && !out.known; ++i) {
                    VkPhysicalDeviceProperties p{};
                    properties(devices[i], &p);
                    if (p.vendorID != vendor || p.deviceID != device ||
                        p.apiVersion < VK_API_VERSION_1_1)
                        continue;
                    VkPhysicalDeviceMultiviewFeatures mv{
                        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES};
                    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
                    f.pNext = &mv;
                    features(devices[i], &f);
                    out = {true, mv.multiview == VK_TRUE, mv.multiviewGeometryShader == VK_TRUE,
                           mv.multiviewTessellationShader == VK_TRUE};
                }
        }
        if (destroy)
            destroy(instance, nullptr);
    }
    // The loader stays loaded: unloading it while an overlay layer's thread lingers can crash.
    return out;
}
} // namespace
SystemInfo ReadSystem(bool probe_multiview) {
    SystemInfo out;
    UINT vendor = 0, device = 0;
    MEMORYSTATUSEX memory{sizeof(memory)};
    if (GlobalMemoryStatusEx(&memory))
        out.ram = memory.ullTotalPhys;
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        bool have_adapter = false, saw_base = false, saw_other = false;
        for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, &adapter)); ++i) {
            DXGI_ADAPTER_DESC1 d{};
            if (FAILED(adapter->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
                continue;
            out.multiple_gpus |= have_adapter;
            have_adapter = true;
            SystemInfo card;
            card.gpu = Utf8(d.Description);
            card.nvidia = d.VendorId == 0x10de;
            if (BaseVrLighting(card)) saw_base = true;
            else saw_other = true;
            out.mixed_vr_lighting = saw_base && saw_other;
            if (d.DedicatedVideoMemory <= out.vram)
                continue;
            out.gpu = std::move(card.gpu);
            out.nvidia = card.nvidia;
            out.amd = d.VendorId == 0x1002;
            out.auto_layers = VR::NativeViews::LayersByDefault(d.VendorId, d.DeviceId, out.gpu);
            out.auto_dibr = VR::NativeViews::DibrByDefault(d.VendorId, d.DeviceId, out.gpu);
            out.vram = d.DedicatedVideoMemory;
            vendor = d.VendorId;
            device = d.DeviceId;
            LARGE_INTEGER umd{};
            if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
                const auto v = uint64_t(umd.QuadPart);
                out.driver = d.VendorId == 0x10de
                                 ? NvidiaDriver(v)
                                 : std::to_string(v >> 48) + "." + std::to_string(v >> 32 & 0xffff) +
                                       "." + std::to_string(v >> 16 & 0xffff) + "." +
                                       std::to_string(v & 0xffff);
            }
        }
    }
    if (vendor && probe_multiview) {
        // Once per card and run: creating a Vulkan instance costs tens of milliseconds.
        static std::mutex probe_mutex; // the scan and the UI both read the system
        std::lock_guard probe_lock{probe_mutex};
        static UINT probed_vendor = 0, probed_device = 0;
        static MultiviewSupport probed{};
        if (probed_vendor != vendor || probed_device != device) {
            probed = ProbeMultiview(vendor, device);
            probed_vendor = vendor;
            probed_device = device;
        }
        out.multiview_known = probed.known;
        out.multiview_limited =
            probed.known && !(probed.multiview && probed.geometry && probed.tessellation);
    }
    constexpr uint64_t GiB = 1ull << 30;
    // Integrated graphics report a small carve-out (typically 128-512 MB) as dedicated memory.
    out.integrated = out.vram < GiB;
    if (out.gpu.empty())
        out.notes.push_back("No graphics card was found.");
    else if (out.integrated)
        out.notes.push_back("This looks like integrated graphics. Bldbrne-VR needs a dedicated graphics "
                            "card.");
    else if (out.vram < 8 * GiB - GiB / 2)
        out.notes.push_back("Less than 8 GB of video memory has not been tested.");
    if (out.multiview_limited)
        out.notes.push_back("This graphics driver lacks the multiview support native stereo needs "
                            "(geometry or tessellation shaders). Auto uses Simplified Rendering.");
    else if (out.auto_dibr)
        out.notes.push_back("On this AMD card Auto uses Simplified Rendering. Native stereo draws each "
                            "eye itself (layers). Native stereo is untested on it.");
    if (out.ram && out.ram < 16 * GiB - GiB)
        out.notes.push_back("Less than 16 GB of system memory has not been tested.");
    return out;
}
static void CheckShell(HRESULT result, const char *action) {
    if (FAILED(result)) {
        const int code =
            HRESULT_FACILITY(result) == FACILITY_WIN32 ? HRESULT_CODE(result) : int(result);
        throw std::system_error(code, std::system_category(), action);
    }
}
fs::path CreateDesktopShortcut() {
    PWSTR desktop = nullptr;
    CheckShell(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop),
               "Cannot locate your desktop");
    const fs::path folder = desktop;
    CoTaskMemFree(desktop);
    return CreateDesktopShortcut(folder);
}
fs::path CreateDesktopShortcut(const fs::path &folder) {
    const auto file = folder / L"Bldbrne-VR.lnk";
    std::wstring exe(32768, L'\0');
    exe.resize(GetModuleFileNameW(nullptr, exe.data(), DWORD(exe.size())));
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    Microsoft::WRL::ComPtr<IPersistFile> persist;
    CheckShell(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&link)), "Could not start Windows shortcut creation");
    // The full icon beside the launcher (all sizes, sharp on a large desktop); the exe itself
    // carries only the 16 to 64 px frames (launcher.rc). The exe's when the file is missing.
    std::error_code error;
    const auto full_icon = fs::path(exe).parent_path() / L"app-icon.ico";
    const std::wstring icon =
        fs::is_regular_file(full_icon, error) ? full_icon.native() : exe;
    if (
        FAILED(link->SetPath(exe.c_str())) || FAILED(link->SetArguments(L"")) ||
        FAILED(link->SetWorkingDirectory(fs::path(exe).parent_path().c_str())) ||
        FAILED(link->SetIconLocation(icon.c_str(), 0)) ||
        FAILED(link->SetDescription(L"Open the Bldbrne-VR launcher")) ||
        FAILED(link.As(&persist)))
        throw std::runtime_error("Could not configure the Bldbrne-VR shortcut.");
    const auto save_message = "Could not save the shortcut to " + PathText(file);
    CheckShell(persist->Save(file.c_str(), TRUE), save_message.c_str());
    return file;
}
// A shortcut's target, or empty when it cannot be read.
static fs::path ShortcutTarget(const fs::path &file) {
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    Microsoft::WRL::ComPtr<IPersistFile> persist;
    std::wstring target(32768, L'\0');
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&link))) ||
        FAILED(link.As(&persist)) || FAILED(persist->Load(file.c_str(), STGM_READ)) ||
        FAILED(link->GetPath(target.data(), int(target.size()), nullptr, SLGP_RAWPATH)))
        return {};
    target.resize(wcslen(target.c_str()));
    return target;
}
// Whether a desktop shortcut's target is this launcher's to take over: gone; in this launcher's own
// folder (a portable ZIP extracted over an older one leaves the old BloodborneVR.exe beside it);
// or in the old installer's folder, %LocalAppData%\BloodborneVR (the app this one replaces).
static bool OursToRepair(const fs::path &target) {
    std::error_code error;
    if (!fs::exists(target, error))
        return true;
    std::wstring self(32768, L'\0');
    self.resize(GetModuleFileNameW(nullptr, self.data(), DWORD(self.size())));
    if (fs::equivalent(target.parent_path(), fs::path(self).parent_path(), error))
        return true;
    const std::wstring installed = (LocalAppData() / LegacyInstallFolderName).native() + L"\\";
    return _wcsnicmp(target.c_str(), installed.c_str(), installed.size()) == 0;
}
bool RepairDesktopShortcut() {
    PWSTR desktop = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)))
        return false;
    const fs::path folder = desktop;
    CoTaskMemFree(desktop);
    return RepairDesktopShortcut(folder);
}
bool RepairDesktopShortcut(const fs::path &folder) {
    const auto current = folder / L"Bldbrne-VR.lnk";
    std::error_code error;
    std::wstring self(32768, L'\0');
    self.resize(GetModuleFileNameW(nullptr, self.data(), DWORD(self.size())));
    bool repaired = false;
    // The Play shortcuts (Play BB-VR before 0.2.7, then Play Bldbrne-VR) started the game
    // (--play); since 2026-11-29 the shortcut opens the launcher (the user: "I want it to open
    // the launcher not the game"). One that is this app's, this very launcher's included, is
    // replaced by the new one.
    for (const auto *name : {L"Play BB-VR.lnk", L"Play Bldbrne-VR.lnk"}) {
        const auto legacy = folder / name;
        if (!fs::exists(legacy, error))
            continue;
        const auto target = ShortcutTarget(legacy);
        if (!target.empty() && OursToRepair(target)) {
            if (!repaired)
                CreateDesktopShortcut(folder);
            fs::remove(legacy, error);
            repaired = true;
        }
    }
    if (!repaired && fs::exists(current, error)) {
        const auto target = ShortcutTarget(current);
        // This very launcher: nothing to do. Another working copy's: left alone.
        if (!target.empty() && !fs::equivalent(target, fs::path(self), error) &&
            OursToRepair(target)) {
            CreateDesktopShortcut(folder);
            repaired = true;
        }
    }
    return repaired;
}
LaunchPlan Prepare(const Profile &profile, const Paths &paths) {
    const auto gpu = ReadSystem();
    return Prepare(profile, paths, profile.SelectedStereo(gpu), false, &gpu);
}
LaunchPlan Prepare(const Profile &profile, const Paths &paths, StereoPreset preset,
                   bool bypass_mods, const SystemInfo* gpu) {
    ValidateSetup(profile);
    const auto game = GameExecutable(Path(profile.game));
    const auto runtime = Path(profile.runtime);
    Mods::CheckForLaunch(Mods::GameRoot(game), runtime, bypass_mods);
    const auto home = NormalizeSaveHome(Path(profile.saves));
    const auto patch = PatchFile(runtime);
    const auto game_argument = GameArgumentPath(game);
    const auto files = ResolveGameFiles(game_argument);
    const auto version = CheckGameBuild(files);
    // The runtime finds its sibling folders from the argument it actually receives.
    CheckGameLibrary(Mods::GameRoot(game_argument));
    auto launch_patch = PatchForVersion(Read(patch), version);
    launch_patch = PatchIntelSfx(launch_patch, files.executable, profile.intel_sfx_workaround);
    // Free camera brings its own non-aggro while it is on (bloodborne_camera.cpp): the patch is
    // only the player's own Non-aggro mode, so Y in a free camera launch gives aggro back.
    launch_patch = PatchNonAggro(launch_patch, profile.non_aggro);
    // (A flat start leaves the headset's resolution patch as it is: the game itself leaves it out
    // or retargets it to vr.ini flat_res, src/common/memory_patcher.cpp ApplyFlatResolution.)
    if(profile.refresh_hz!=90)launch_patch=PatchFrameRate(launch_patch,profile.refresh_hz);
    const auto runtime_argument = ArgumentPath(runtime);
    // DLC is optional: found or not, a folder that holds none or a check that fails, the game
    // launches. Only a usable folder is written; otherwise config.json's add-on folder is left.
    DlcStatus dlc;
    try {
        dlc = ResolveDlc(paths, profile);
    } catch (const std::exception &e) {
        dlc = {{}, std::string("Couldn't check for DLC (the game starts without it): ") + e.what(), false};
    }
    std::optional<fs::path> addons;
    if (dlc.valid && !dlc.root.empty())
        addons = dlc.root;
    const auto save_backup = LaunchBackup(paths, home);
    fs::create_directories(paths.User());
    const auto before = Read(paths.Config());
    Write(paths.Config(), LaunchConfig(before, home, profile.refresh_hz, addons), before);
    const auto ini_before = Read(paths.Ini());
    const auto ini = LaunchIni(ini_before, preset, profile.refresh_hz, profile.follow_headset,
                               profile.stream_mirror);
    Write(paths.Ini(), ini, ini_before);
    // The patch goes by bare name: the game finds it in user/patches through its own (wide)
    // user path, whatever characters the installation's path has.
    const auto patch_copy = paths.User() / "patches" / "bbvr_patch.xml";
    Write(patch_copy, launch_patch, Read(patch_copy));
    LaunchPlan plan{runtime, paths.root};
    // The SFX line stays last (the support report's Windows details follow it).
    plan.game_support_info = GameSupportInfo(game) + "DLC: " + dlc.message +
                             "\nDLC directory: " + PathText(dlc.root) + "\nFree camera " +
                             (profile.free_camera ? "ON\n" : "OFF\n") + "Non-aggro mode " +
                             (profile.non_aggro       ? "ON\n"
                              : profile.free_camera ? "WHILE FREE CAMERA\n"
                                                    : "OFF\n") +
                             "Skip dangerous SFX " +
                             (profile.intel_sfx_workaround ? "ON\n" : "OFF\n");
    // argv[0] too: a graphics restart relaunches the game from it.
    // Fullscreen goes with the wide mirror (the user, 2026-11-30: no fullscreen box, the full
    // FPS + both eyes view starts fullscreen); the light 30 fps view stays in a window.
    // The flat screen: no headset session, the VR build's graphics, the game in its own fullscreen.
    plan.command = Quote(runtime_argument) +
                   (profile.flat_screen ? std::wstring(L" --flat-graphics") +
                                              (profile.flat_first_person ? L" --flat-first-person"
                                                                         : L" --flat-third-person") +
                                              L" --fullscreen true"
                                        : std::wstring(L" --openxr --fullscreen ") +
                                              (profile.stream_mirror ? L"true" : L"false")) +
                   L" -p bbvr_patch.xml --game " + Quote(game_argument);
    wchar_t *environment = GetEnvironmentStringsW();
    if (!environment)
        WinError("Cannot read process environment");
    std::vector<std::wstring> entries;
    // Inherited renderer switches (a developer shell's) never reach the game: it runs the preset.
    for (const wchar_t *at = environment; *at; at += wcslen(at) + 1) {
        if (_wcsnicmp(at, L"VR_", 3) != 0 && _wcsnicmp(at, L"FAST_", 5) != 0 &&
            _wcsnicmp(at, L"MOCKXR_", 7) != 0 && _wcsnicmp(at, L"BBVR_BENCHMARK", 14) != 0 &&
            _wcsnicmp(at, L"BBVR_SHADER_CACHE_ROOT=", 23) != 0)
            entries.emplace_back(at);
    }
    FreeEnvironmentStringsW(environment);
    entries.push_back(L"VR_INI=" + ArgumentPath(paths.Ini()));
    if (bypass_mods) {
        entries.emplace_back(L"VR_SKIP_MANAGED_MODS=1");
        plan.game_support_info += "Imported mods skipped for this launch\n";
    }
    if (profile.stream_mirror && profile.mirror_stabilization)
        entries.emplace_back(L"VR_MIRROR_STABILIZE=1");
    const auto dynamic_resolution = VR::Ini::ValueOf(ini, "dynamic_resolution");
    entries.emplace_back(dynamic_resolution && SameValue(*dynamic_resolution, "0")
                             ? L"VR_S1_DRS=0" : L"VR_S1_DRS=1");
    // Soft save for every player (2026-10-30, the user): the game turns it on only when this
    // backup is a byte-for-byte copy of the save it starts with (core/vr/soft_save_backup.h).
    if (!save_backup.empty())
        entries.push_back(L"VR_SOFT_SAVE_LAUNCHER_BACKUP=" + ArgumentPath(save_backup));
    if (profile.free_camera) entries.emplace_back(L"VR_FREE_CAMERA=1");
    if (!profile.flat_screen && gpu && BaseVrLighting(*gpu))
        entries.emplace_back(L"VR_BASE_LIGHTING=1");
    // The flat screen has one view: with native stereo the game would draw every frame for two eyes
    // and show one of them (until 2026-12-24; half the frame rate at 4K).
    const bool native_stereo = preset == StereoPreset::Native && !profile.flat_screen;
    for (const auto *entry : RendererEnvironment) {
        // Native flags are presence-based: '=0' would still turn stereo on.
        if (!native_stereo && std::wstring_view(entry).starts_with(L"VR_NATIVE_"))
            continue;
        entries.emplace_back(entry);
    }
    if (native_stereo)
        entries.push_back(L"VR_NATIVE_IPD=" + NativeIpd(ini, profile.use_bundled_runtime));
    // Native stereo's eyes, named in every launch (no stereo of its own).
    if (const auto views = NativeViewsValue(profile.native_views); !views.empty())
        entries.push_back(L"VR_NATIVE_VIEWS=" + views);
    std::sort(entries.begin(), entries.end(),
              [](const auto &a, const auto &b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    for (const auto &entry : entries) {
        plan.environment.insert(plan.environment.end(), entry.begin(), entry.end());
        plan.environment.push_back(0);
    }
    plan.environment.push_back(0);
    return plan;
}
HANDLE Launch(const LaunchPlan &plan) {
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    auto command = plan.command;
    if (!CreateProcessW(plan.executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                        (void *)plan.environment.data(), plan.directory.c_str(), &startup,
                        &process))
        WinError("Cannot start the VR runtime");
    CloseHandle(process.hThread);
    return process.hProcess;
}
bool RuntimeRunning() {
    return RunningRuntimePid() != 0;
}
DWORD RunningRuntimePid() {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        WinError("Cannot check running games");
    PROCESSENTRY32W entry{sizeof(entry)};
    DWORD pid = 0;
    for (BOOL next = Process32FirstW(snapshot, &entry); next;
         next = Process32NextW(snapshot, &entry)) {
        if (_wcsicmp(entry.szExeFile, L"shadps4.exe") == 0) {
            pid = entry.th32ProcessID;
            break;
        }
    }
    const DWORD error = pid ? ERROR_SUCCESS : GetLastError();
    CloseHandle(snapshot);
    if (!pid && error != ERROR_NO_MORE_FILES)
        throw std::system_error(int(error), std::system_category(), "Cannot check running games");
    return pid;
}
std::optional<fs::path> PickPath(HWND owner, bool folder, const wchar_t *title,
                                 const wchar_t *pattern) {
    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog))))
        throw std::runtime_error("Cannot open the Windows file picker.");
    DWORD flags{};
    dialog->GetOptions(&flags);
    dialog->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                       (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST));
    dialog->SetTitle(title);
    COMDLG_FILTERSPEC filter{L"Supported files", pattern};
    if (!folder)
        dialog->SetFileTypes(1, &filter);
    const auto result = dialog->Show(owner);
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED))
        return {};
    if (FAILED(result))
        throw std::runtime_error("The file picker could not complete.");
    Microsoft::WRL::ComPtr<IShellItem> item;
    dialog->GetResult(&item);
    PWSTR selected = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &selected)))
        throw std::runtime_error("Cannot read the selected path.");
    fs::path path(selected);
    CoTaskMemFree(selected);
    return path;
}
void OpenPath(const fs::path &path) {
    if (reinterpret_cast<INT_PTR>(
            ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        throw std::runtime_error("Cannot open " + PathText(path));
}
std::optional<HeadsetRequest> LastHeadsetRequest(const Paths &paths) {
    try {
        const auto text = Read(paths.User() / "log" / "headset.json");
        if (text.empty())
            return std::nullopt;
        const auto json = Json::parse(text);
        HeadsetRequest out{json.value("system", std::string{})};
        for (int eye = 0; eye < 2; ++eye) {
            out.width = std::max(out.width, json.at("width").at(eye).get<unsigned>());
            out.height = std::max(out.height, json.at("height").at(eye).get<unsigned>());
        }
        out.max_width = json.value("max_width", 8192u);
        out.max_height = json.value("max_height", 8192u);
        if (out.max_width < 64 || out.max_height < 64 ||
            out.max_width > 8192 || out.max_height > 8192)
            return std::nullopt;
        if (!out.width || !out.height || out.width > 16384 || out.height > 16384)
            return std::nullopt;
        return out;
    } catch (const std::exception &) {
        return std::nullopt;
    }
}
} // namespace Launcher

namespace Launcher::Benchmark {
Profile ApplySettings(const Paths &paths, const Profile &profile, const Candidate &candidate,
                      int target_hz, const std::string &expected_ini) {
    if (!ValidGameRefreshHz(target_hz))
        throw std::runtime_error("Invalid recommended refresh rate.");
    const auto next_ini = VR::Ini::ApplyEdits(expected_ini, SettingEdits(candidate, target_hz));
    const auto next = AppliedProfile(profile, candidate, target_hz);
    const auto previous_profile = Read(paths.Profile());
    next.Save(paths);
    const auto applied_profile = Read(paths.Profile());
    try {
        Write(paths.Ini(), next_ini, expected_ini);
    } catch (...) {
        // Guard rollback too: never overwrite another writer's intervening profile edit.
        Write(paths.Profile(), previous_profile, applied_profile);
        throw;
    }
    return next;
}
}
