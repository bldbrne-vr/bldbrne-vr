// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#include "mods.h"
#include "mod_7z.h"
#ifdef _WIN32
#include "core.h"
#else
#include <nlohmann/json.hpp>
#include <fstream>
#include <unistd.h>
namespace Launcher {
using Json = nlohmann::json;
static std::string PathText(const std::filesystem::path& path) { return path.string(); }
static std::string Read(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size < 0 || size > 4 * 1024 * 1024) throw std::runtime_error("Invalid mod metadata: " + path.string());
    std::string text(static_cast<size_t>(size), '\0');
    file.seekg(0);
    if (!file.read(text.data(), size)) throw std::runtime_error("Cannot read " + path.string());
    return text;
}
static void Write(const std::filesystem::path& path, const std::string& text) {
    auto tmp = path.string() + ".XXXXXX";
    const int fd = mkstemp(tmp.data());
    if (fd < 0) throw std::runtime_error("Cannot create " + path.string());
    FILE* file = fdopen(fd, "wb");
    if (!file) close(fd);
    const bool written = file && fwrite(text.data(), 1, text.size(), file) == text.size();
    const bool closed = file && fclose(file) == 0;
    if (!written || !closed || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        throw std::runtime_error("Cannot save " + path.string());
    }
}
}
#endif
#include "core/file_sys/mod_layers.h"
#include "mod_params.h"
#define XXH_INLINE_ALL
#include <xxhash.h>
#include <miniz.h>
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <map>
#include <memory>
#include <set>

namespace Launcher::Mods {
namespace {
using File = std::unique_ptr<FILE, decltype(&fclose)>;
constexpr unsigned DosReparsePoint = 0x0400; // Windows file attribute stored in archive metadata
constexpr unsigned MaxEntries = 20000;
constexpr uint64_t MaxBytes = 8ull << 30;
constexpr char ImportMetadata[] = "bbvr-import-v1";
constexpr char FileList[] = "files.txt";
constexpr char BbhostMarker[] = "skipped-bbhost";

std::string Lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
}
void Check(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}
bool Reparse(const fs::path& p) {
#ifdef _WIN32
    auto flags = GetFileAttributesW(p.c_str());
    Check(flags != INVALID_FILE_ATTRIBUTES, "Cannot inspect " + PathText(p));
    return (flags & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    return fs::is_symlink(fs::symlink_status(p));
#endif
}
void PlainLibrary(const fs::path& p) {
    if (fs::exists(p)) Check(fs::is_directory(p) && !Reparse(p),
        "The mod library must be a regular folder. Check this location: " + PathText(p));
}
bool SafePart(const std::string& s) {
    if (s.empty() || s.size() > 180 || s.back() == '.' || s.back() == ' ' ||
        s.find_first_of(":<>|\"?*~") != s.npos) return false;
    for (unsigned char c : s) if (c < 32 || c >= 127) return false;
    const auto base = Lower(s.substr(0, s.find('.')));
    return base != "aux" && base != "con" && base != "prn" && base != "nul" &&
           base != "conin$" && base != "conout$" &&
           !(base.size() == 4 && (base.starts_with("com") || base.starts_with("lpt")) &&
             base.back() >= '0' && base.back() <= '9');
}
bool AssetDir(const std::string& s) {
    static const std::set<std::string> dirs{"chr","event","facegen","font","map","menu","msg","mtd",
        "obj","other","param","paramdef","parts","remo","script","sfx","shader","sound"};
    return dirs.contains(s);
}
bool CollisionArchive(std::string_view path) {
    return path.starts_with("dvdroot_ps4/map/") &&
           (path.ends_with(".hkxbhd") || path.ends_with(".hkxbdt"));
}
// The other half of an archive whose index addresses its exact data file (empty: not one): a
// map's collision (.hkxbhd / .hkxbdt) and a texture bundle (.tpfbhd / .tpfbdt, the .patch forms
// too: a header's offsets point into its own data file, sky_textures.h). Both halves always come
// from one provider (2026-12-13 review: a recolour's data with another mod's header broke the
// area's textures).
std::string PairPartner(std::string_view path) {
    if (CollisionArchive(path))
        return std::string(path.substr(0, path.size() - 7)) +
               (path.ends_with(".hkxbhd") ? ".hkxbdt" : ".hkxbhd");
    static constexpr std::pair<std::string_view, std::string_view> textures[] = {
        {".tpfbhd", ".tpfbdt"}, {".tpfbdt", ".tpfbhd"},
        {".tpfbhd.patch", ".tpfbdt.patch"}, {".tpfbdt.patch", ".tpfbhd.patch"}};
    for (const auto& [from, to] : textures)
        if (path.ends_with(from))
            return std::string(path.substr(0, path.size() - from.size())) + std::string(to);
    return {};
}
bool PairedArchive(std::string_view path) {
    return !PairPartner(path).empty();
}
// Use the same normalized game-relative path for import, review and generated layers.
bool AssetFile(std::string_view s) {
    static const std::set<std::string> types{".dcx",".fev",".fsb",".tpf",".tpfbhd",".tpfbdt",
        ".gfx",".gnf",".hkx",".dds",".emevd",".msb",".arealoadlist",".bnk",".wem"};
    if (CollisionArchive(s) ||
        (s.starts_with("dvdroot_ps4/param/drawparam/") && s.ends_with(".gparam"))) return true;
    if (s.ends_with(".tpfbhd.patch") || s.ends_with(".tpfbdt.patch")) return true;
    return types.contains(fs::path(s).extension().string());
}
fs::path Legacy(const fs::path& game) { auto p = game; return p += L"-mods"; }
FILE* OpenFile(const fs::path& path, bool create) {
#ifdef _WIN32
    return _wfopen(path.c_str(), create ? L"wbx" : L"rb");
#else
    return fopen(path.c_str(), create ? "wbx" : "rb");
#endif
}
struct Archive {
    File file{nullptr, fclose};
    std::unique_ptr<SevenZip> seven;
    mz_zip_archive zip{};
    explicit Archive(const fs::path& path) {
        const auto ext = Lower(PathText(path.extension()));
        Check(ext == ".zip" || ext == ".7z", "Choose a ZIP or 7z file.");
        Check(fs::file_size(path) <= MaxBytes, "Mod archives cannot exceed 8 GiB.");
        if (ext == ".7z") {
            seven = std::make_unique<SevenZip>(path);
            return;
        }
        file.reset(OpenFile(path, false));
        // miniz reads the ZIP directory before exposing its entry count. Bound its allocations
        // even for a malformed ZIP64 header. File contents themselves are streamed to disk.
        // (static: the captureless allocators below may use it; clang-cl rejects a local one.)
        static constexpr auto bounded = [](size_t count, size_t size) {
            return size && count <= (16u << 20) / size;
        };
        zip.m_pAlloc = [](void*, size_t count, size_t size) -> void* {
            return bounded(count, size) ? std::calloc(count, size) : nullptr;
        };
        zip.m_pRealloc = [](void*, void* p, size_t count, size_t size) -> void* {
            return bounded(count, size) ? std::realloc(p, count * size) : nullptr;
        };
        zip.m_pFree = [](void*, void* p) { std::free(p); };
        Check(file && mz_zip_reader_init_cfile(&zip, file.get(), 0, 0),
              "Cannot open this ZIP.");
    }
    ~Archive() { if (!seven) mz_zip_reader_end(&zip); }
    unsigned Count() { return seven ? seven->Count() : mz_zip_reader_get_num_files(&zip); }
    ArchiveMember Member(unsigned i) {
        if (seven) return seven->Member(i);
        mz_zip_archive_file_stat st{};
        const auto len = mz_zip_reader_get_filename(&zip, i, nullptr, 0);
        Check(len > 1 && len <= 240 && mz_zip_reader_file_stat(&zip, i, &st), "Invalid ZIP entry.");
        std::string name(len, '\0');
        mz_zip_reader_get_filename(&zip, i, name.data(), len);
        name.pop_back();
        return {std::move(name), st.m_uncomp_size, st.m_crc32, st.m_external_attr,
                st.m_is_directory != 0, st.m_is_supported && !st.m_is_encrypted &&
                (st.m_method != 0 || st.m_comp_size == st.m_uncomp_size)};
    }
    bool Extract(unsigned index, FILE* out) {
        return seven ? seven->Extract(index, out) : mz_zip_reader_extract_to_cfile(&zip, index, out, 0);
    }
};
struct Digest {
    XXH3_state_t state{};
    Digest() {
        XXH3_128bits_reset(&state);
    }
    void Add(std::string_view value) {
        const uint64_t n = value.size();
        XXH3_128bits_update(&state, &n, sizeof(n));
        XXH3_128bits_update(&state, value.data(), value.size());
    }
    std::string Finish() const {
        const auto h = XXH3_128bits_digest(&state);
        return std::to_string(h.high64) + "-" + std::to_string(h.low64);
    }
};

struct Entry { unsigned index; std::string dest; uint64_t size; unsigned crc; };
struct Group {
    std::string prefix;
    bool explicit_root;
    std::vector<Entry> entries;
    std::string option{};
};
struct Contents {
    ZipPreview preview;
    std::vector<Group> groups;
};
Contents Entries(Archive& a, const fs::path& zip) {
    const auto count = a.Count();
    Check(count <= MaxEntries, "This archive exceeds the limit of 20,000 entries. Choose a smaller mod package.");
    Contents result;
    result.preview.zip = zip;
    std::map<std::string, size_t> folders;
    std::set<std::pair<std::string, std::string>> seen;
    std::set<std::string> plugins, patches;
    Digest token;
    bool rooted = false;
    uint64_t total = 0;
    for (unsigned i = 0; i < count; ++i) {
        auto member = a.Member(i);
        auto& name = member.name;
        std::replace(name.begin(), name.end(), '\\', '/');
        const unsigned kind = (member.attributes >> 16) & 0170000;
        Check((kind == 0 || kind == 0100000 || kind == 0040000) &&
              !(member.attributes & DosReparsePoint), "Links in a mod archive are unsupported.");
        if (name.ends_with('/')) name.pop_back();
        std::vector<std::string> parts;
        for (size_t start = 0;;) {
            auto end = name.find('/', start);
            auto part = Lower(name.substr(start, end - start));
            Check(SafePart(part), "Unsafe or unsupported archive path: " + name);
            parts.push_back(std::move(part));
            if (end == name.npos) break;
            start = end + 1;
        }
        if (member.directory) continue;
        Check(member.supported &&
              member.size <= (2ull << 30) && member.size <= MaxBytes - total,
              "Unsupported or oversized archive member: " + name);
        total += member.size;
        token.Add(name);
        token.Add(std::to_string(member.crc));
        token.Add(std::to_string(member.size));
        const auto& leaf = parts.back();
        if (leaf.ends_with(".txt") || leaf.ends_with(".md")) continue;
        // Recognize sibling runtime components by layout, even if the archive was renamed.
        // They are never extracted. Keep warnings local to the matching game folder.
        if (parts.size() >= 2) {
            const auto& parent = parts[parts.size() - 2];
            const bool plugin = parent == "plugins" && leaf.ends_with(".dll");
            if (plugin || (parent == "patches" && leaf.ends_with(".toml"))) {
                std::string prefix;
                for (size_t n = 0; n + 2 < parts.size(); ++n) prefix += parts[n] + "/";
                (plugin ? plugins : patches).insert(prefix);
                ++result.preview.skipped;
                continue;
            }
        }
        // Prefer an explicit dvdroot_ps4 tree over incidental asset-like paths
        // inside a patcher's source, staging data or examples.
        const auto root = std::find(parts.begin(), parts.end(), "dvdroot_ps4");
        const bool explicit_root = root != parts.end();
        size_t first = explicit_root ? size_t(root - parts.begin()) + 1 : 0;
        if (!explicit_root)
            while (first + 1 < parts.size() && !AssetDir(parts[first])) ++first;
        if (first + 1 >= parts.size() || !AssetDir(parts[first])) {
            ++result.preview.skipped;
            continue;
        }
        std::string prefix, rel = "dvdroot_ps4";
        for (size_t n = 0; n < first; ++n) prefix += parts[n] + "/";
        for (size_t n = first; n < parts.size(); ++n) rel += "/" + parts[n];
        if (!AssetFile(rel)) {
            ++result.preview.skipped;
            continue;
        }
        rooted |= explicit_root;
        Check(seen.emplace(prefix, rel).second, "Duplicate archive destination: " + rel);
        const auto [where, added] = folders.emplace(prefix, result.groups.size());
        if (added) result.groups.push_back({prefix, explicit_root, {}});
        result.groups[where->second].entries.push_back({i, std::move(rel), member.size, member.crc});
    }
    if (rooted) {
        std::erase_if(result.groups, [&](const Group& group) {
            if (group.explicit_root) return false;
            result.preview.skipped += group.entries.size();
            return true;
        });
    }
    // A collision or texture index addresses its exact data file (PairPartner). Do not supply
    // half a pair from another option, another mod, or the original game.
    for (auto& group : result.groups) {
        result.preview.skipped += std::erase_if(group.entries, [&](const Entry& entry) {
            const auto partner = PairPartner(entry.dest);
            return !partner.empty() && !seen.contains({group.prefix, partner});
        });
    }
    std::erase_if(result.groups, [](const Group& group) { return group.entries.empty(); });
    Check(!result.groups.empty(), "No supported loose Bloodborne files found. Choose an archive with game assets.");
    Check(result.groups.size() <= 128, "Too many game folders. Choose a smaller archive.");
    std::stable_sort(result.groups.begin(), result.groups.end(), [](const auto& a, const auto& b) {
        return a.entries.size() > b.entries.size();
    });
    for (auto& group : result.groups) {
        auto title = group.prefix;
        if (group.explicit_root) title.resize(title.size() - std::string_view("dvdroot_ps4/").size());
        if (plugins.contains(title) && patches.contains(title))
            result.preview.bbhost_folders.push_back(result.preview.folders.size());
        if (!title.empty()) title.pop_back();
        if (title.empty()) title = "Game files";
        group.option = title.substr(title.find_last_of('/') + 1);
        const auto count = group.entries.size();
        result.preview.folders.push_back(title + " (" + std::to_string(count) +
                                         (count == 1 ? " file)" : " files)"));
    }
    result.preview.token = token.Finish();
    return result;
}

// Names in this list are lookup keys only. All filesystem paths come from the directory walk.
using FileSizes = std::map<std::string, uint64_t>;
std::optional<FileSizes> ReadFileList(const fs::path& package) {
    const auto metadata = package / ImportMetadata;
    const auto status = fs::symlink_status(metadata);
    if (!fs::exists(status)) return std::nullopt; // older packages have no versioned metadata folder
    const auto damaged = "The imported file list for " + PathText(package.stem()) +
                         " is damaged. Disable the mod if enabled, remove the imported copy, then import its archive again.";
    Check(fs::is_directory(status) && !Reparse(metadata), damaged);
    const auto path = metadata / FileList;
    Check(fs::is_regular_file(fs::symlink_status(path)) && !Reparse(path), damaged);
    std::ifstream in(path, std::ios::binary);
    FileSizes files;
    // Archive names are at most 239 bytes plus our dvdroot_ps4 prefix, size and separator.
    char line[280];
    while (in.getline(line, sizeof(line))) {
        if (in.eof()) break; // every record, including the terminator, ends in a newline
        const std::string_view row(line, static_cast<size_t>(in.gcount() - 1));
        if (row.starts_with("end\t")) {
            Check(!files.empty() && row.substr(4) == std::to_string(files.size()) &&
                  in.peek() == std::char_traits<char>::eof() && !in.bad(), damaged);
            return files;
        }
        const auto sep = row.find('\t');
        Check(sep != row.npos && sep + 1 < row.size() && files.size() < MaxEntries, damaged);
        uint64_t size{};
        const auto [ptr, ec] = std::from_chars(row.data(), row.data() + sep, size);
        Check(ec == std::errc{} && ptr == row.data() + sep && size <= (2ull << 30) &&
              files.emplace(std::string(row.substr(sep + 1)), size).second, damaged);
    }
    throw std::runtime_error(damaged);
}
bool Present(const fs::path& path) { return fs::exists(path); }
// A crash can interrupt writing the very first marker. No assets have been extracted then.
// Permit only a nonrecursive cleanup of the empty folder or its lone partial marker.
bool EmptyStage(const Package& p) {
    if (!p.Interrupted()) return false;
    std::error_code ec;
    auto it = fs::directory_iterator(p.path, ec);
    if (ec) return false;
    if (it == fs::directory_iterator{}) return true;
    const auto marker = it->path();
    if (p.path.extension() != ".importing" || marker.filename() != "bbvr-package" ||
        !fs::is_regular_file(it->symlink_status(ec))) return false;
    const auto size = it->file_size(ec);
    if (ec || size >= GameMods::Owner.size() || it.increment(ec) != fs::directory_iterator{} || ec) return false;
    char prefix[GameMods::Owner.size()]{};
    std::ifstream in(marker, std::ios::binary);
    return in.read(prefix, static_cast<std::streamsize>(size)) &&
           GameMods::Owner.starts_with(std::string_view(prefix, static_cast<size_t>(size)));
}
}

fs::path GameRoot(const fs::path& exe) {
    auto p = fs::absolute(exe).parent_path();
    auto name = p.filename().native();
    for (const fs::path suffix : {"-mods", "-patch", "-UPDATE"}) {
        if (name.ends_with(suffix.native())) {
            auto base = p.parent_path() / name.substr(0, name.size() - suffix.native().size());
            auto archive = base;
            archive += ".zar";
            if (fs::is_directory(base) || fs::is_regular_file(archive)) return base;
        }
    }
    return p;
}

std::vector<Package> List(const fs::path& game) {
    std::vector<Package> out;
    const auto lib = GameMods::Library(game);
    PlainLibrary(lib);
    if (Present(lib)) {
        for (const auto& entry : fs::directory_iterator(lib)) {
            const auto& p = entry.path();
            Package item{p, p.extension() == ".on"};
            if (!item.enabled && p.extension() != ".off" && !item.Interrupted()) continue;
            if (!GameMods::PlainDirectory(p)) continue;
            if (!GameMods::Owned(p) && !EmptyStage(item)) continue;
            out.push_back(item);
        }
        GameMods::ReadPlan(lib).Sort(out, [](const Package& p) -> const fs::path& { return p.path; });
    }
    return out;
}

// For Play only. Listing the library reads package metadata, never the assets.
// A damaged library must not make a valid game folder appear invalid.
int EnabledCount(const fs::path& game) {
    try {
        const auto packages = List(game);
        return static_cast<int>(std::count_if(packages.begin(), packages.end(),
                                              [](const auto& p) { return p.enabled; }));
    } catch (const std::exception&) {
        return -1;
    }
}

ZipPreview PreviewZip(const fs::path& zip) {
    Archive archive(zip);
    return Entries(archive, zip).preview;
}

Package Import(const fs::path& game, const fs::path& zip, const std::string& token, size_t folder) {
    Archive archive(zip);
    const auto contents = Entries(archive, zip);
    Check(!contents.preview.NeedsChoice() || !token.empty(),
          "Review the game folder and skipped files before importing this archive.");
    Check(folder < contents.groups.size() && (token.empty() || token == contents.preview.token),
          "The archive changed. Review it again before importing.");
    const auto& entries = contents.groups[folder].entries;
    const auto root = GameMods::Library(game);
    PlainLibrary(root);
    fs::create_directories(root);
    auto label = zip.stem();
    if (contents.groups.size() > 1) {
        label += " - " + std::to_string(folder + 1);
        const auto& option = contents.groups[folder].option;
        if (option.size() <= 48 && label.native().size() + 1 + option.size() <= 160)
            label += " " + option;
    }
    Check(!label.empty() && label.native().size() <= 160, "Please shorten the mod archive name.");
    auto dest = root / label; dest += ".off";
    auto active = root / label; active += ".on";
    auto stage = dest; stage.replace_extension(".importing");
    auto deleting = dest; deleting.replace_extension(".removing");
    for (const auto& path : {stage, deleting}) {
        if (!Present(path)) continue;
        Package unfinished{path};
        Check(fs::is_directory(path) && !Reparse(path) && (GameMods::Owned(path) || EmptyStage(unfinished)),
              "This archive name is already used by an unrecognized file or folder. Rename your archive or move this location aside: " + PathText(path));
        throw std::runtime_error("An earlier operation on this mod was interrupted. On Mods, select Rescan, review the unfinished entry and remove it before importing again.");
    }
    for (const auto& existing : {dest, active}) {
        if (!Present(existing)) continue;
        Check(GameMods::Owned(existing), "A folder already uses this mod name, but the launcher cannot identify its owner. Rename your archive or move this folder aside: " + PathText(existing));
        throw std::runtime_error("A mod with this archive name is already installed. To replace it, disable and remove its imported copy first.");
    }
    Check(fs::create_directory(stage), "This archive is already being imported. Wait for it to finish.");
    try {
        // Write the ownership marker before extracting the first asset so an interrupted import is recoverable.
        File marker(OpenFile(stage / "bbvr-package", true), fclose);
        const auto owner = GameMods::Owner;
        Check(marker && fwrite(owner.data(), 1, owner.size(), marker.get()) == owner.size() &&
              fclose(marker.release()) == 0, "Cannot start the import. Check the free space and write access beside the game folder.");
        const auto metadata = stage / ImportMetadata;
        fs::create_directory(metadata);
        if (contents.preview.HasBbhostExtras(folder)) Write(metadata / BbhostMarker, "1");
        std::ofstream file_list(metadata / FileList, std::ios::binary);
        Check(file_list.is_open(), "Could not create the imported file list. Check free space and write access, then try again.");
        Digest content;
        for (const auto& e : entries) {
            content.Add(e.dest);
            content.Add(std::to_string(e.size));
            content.Add(std::to_string(e.crc));
            const auto path = stage / "content" / e.dest;
            std::error_code ec;
            fs::create_directories(path.parent_path(), ec);
            Check(!ec, "Could not create the folder for " + e.dest +
                  ". Check free space, write access, and whether the archive uses the same path for a file and a folder.");
            File file(OpenFile(path, true), fclose);
            Check(file && archive.Extract(e.index, file.get()) &&
                  fclose(file.release()) == 0, "Could not extract " + e.dest + ". Check free disk space and try a fresh copy of the archive.");
            file_list << e.size << '\t' << e.dest << '\n';
        }
        file_list << "end\t" << entries.size() << '\n';
        file_list.close();
        Write(metadata / "content.id", content.Finish());
        Check(file_list.good(), "Could not save the imported file list. Check free disk space and try again.");
        std::error_code ec;
        fs::rename(stage, dest, ec);
        Check(!ec, "Could not finish importing " + PathText(label) + ". Close programs using the mod folder, select Rescan and try again.");
    } catch (...) {
        // Use the same marker-last cleanup as manual removal. A locked file during rollback
        // must leave an identifiable, inactive copy even if some siblings were already removed.
        try { Remove(game, {stage}); }
        catch (const std::exception&) {
            throw std::runtime_error("Import did not finish. Close programs using the imported files, select Rescan and remove the unfinished copy before trying again.");
        }
        throw;
    }
    return {dest, false};
}

static void RequireListed(const std::vector<Package>& packages, const Package& pkg) {
    Check(std::ranges::any_of(packages, [&](const auto& p) {
        return p.path == pkg.path && p.enabled == pkg.enabled;
    }), "The installed mods changed. Select Rescan, then review the mod again.");
}
namespace {
struct Asset {
    fs::path path;
    std::string mod;
    std::string hash;
};
using Index = std::map<std::string, std::vector<Asset>>;
Report Inspect(const Package& pkg, const fs::path& legacy, Index& files, bool preview) {
    bool animations{}, events{}, menus{}, params{};
    Report report;
    const auto content = pkg.path / "content";
    Check(fs::is_directory(content) && !Reparse(content) && fs::is_directory(content / "dvdroot_ps4") &&
          !Reparse(content / "dvdroot_ps4"), "The game files for " + PathText(pkg.path.stem()) +
          " are missing or linked elsewhere. Disable the mod if enabled, remove the imported copy, then import its archive again.");
    auto expected = ReadFileList(pkg.path);
    report.has_file_list = expected.has_value();
    if (preview && expected)
        report.bbhost_extras = Present(pkg.path / ImportMetadata / BbhostMarker);
    const auto label = GameMods::Label(pkg.path);
    const auto repair = " in " + label +
                        ". Disable the mod if enabled, remove its imported copy, then import its archive again.";
    // The runtime mounts all of content. Validate that exact tree, including its root,
    // so a file added alongside dvdroot_ps4 cannot silently become a game override.
    for (fs::recursive_directory_iterator it(content), end; it != end; ++it) {
        const auto& entry = *it;
        Check(!Reparse(entry.path()), "Package contains a link: " + PathText(entry.path()));
        if (it.depth() == 0) {
            Check(entry.path().filename() == "dvdroot_ps4" && entry.is_directory(),
                  "Unexpected entry " + PathText(entry.path().filename()) + repair);
            continue;
        }
        if (entry.is_directory()) {
            files[entry.path().lexically_relative(content).generic_string()].push_back({});
            continue;
        }
        Check(entry.is_regular_file(), "Unsupported entry in mod: " + PathText(entry.path()));
        Check(++report.files <= MaxEntries, "Too many files" + repair);
        const auto rel = entry.path().lexically_relative(content);
        const auto bytes = rel.generic_u8string();
        const std::string text(bytes.begin(), bytes.end());
        Check(text == Lower(text) && AssetFile(text), "Unexpected file in mod: " + text);
        if (expected) {
            const auto found = expected->find(text);
            if (found == expected->end())
                throw std::runtime_error("Unlisted file " + text + repair);
            if (entry.file_size() != found->second)
                throw std::runtime_error("Wrong size for " + text + repair);
            expected->erase(found);
        }
        if (text.ends_with("gameparam.parambnd.dcx") || text.ends_with("item.msgbnd.dcx"))
            report.shared.push_back(text);
        if (preview) {
            animations |= text.ends_with(".anibnd.dcx") || text.ends_with(".hkx");
            events |= text.starts_with("dvdroot_ps4/event/") || text.starts_with("dvdroot_ps4/script/");
            menus |= text.starts_with("dvdroot_ps4/menu/") || text.starts_with("dvdroot_ps4/msg/");
            params |= text.ends_with("gameparam.parambnd.dcx");
        }
        files[text].push_back({entry.path(), label, {}});
        if (!legacy.empty()) {
            auto parent = (legacy / rel).parent_path();
            while (parent != legacy && !Present(parent)) parent = parent.parent_path();
            if (!fs::is_directory(parent) || fs::is_directory(legacy / rel))
                report.conflicts.push_back(text + " is a file in one installation and a folder in the other.");
            else if (Present(legacy / rel)) report.overrides.push_back(text);
        }
    }
    if (expected && !expected->empty())
        throw std::runtime_error("Missing " + expected->begin()->first + repair);
    if (animations) report.cautions.emplace_back("Animations may affect tracked hands and attack timing.");
    if (events) report.cautions.emplace_back("Event or script changes may affect progression. Back up your save first.");
    if (menus) report.cautions.emplace_back("Menus and text may affect VR prompts and readability.");
    if (params) report.cautions.emplace_back("Gameplay parameters can change balance and item behavior. Check the mod's requirements.");
    std::sort(report.overrides.begin(), report.overrides.end());
    Check(report.files != 0, PathText(pkg.path.stem()) + " contains no game files. Disable it if enabled, remove the imported copy, then import its archive again.");
    return report;
}
void CheckExternal(const Package& active, const Report& r) {
    if (r.overrides.empty()) return;
    const auto ack_path = active.path / "overrides.json";
    const auto review = "The saved file choices for " + PathText(active.path.stem()) + " need another review. In Mods, disable it, review the listed files, then enable it again.";
    std::error_code ec;
    Check(fs::is_regular_file(fs::symlink_status(ack_path, ec)) && fs::file_size(ack_path, ec) <= 4 * 1024 * 1024, review);
    const auto ack = Json::parse(Read(ack_path), nullptr, false);
    // Overlaps are saved sorted. Walk both lists once, even when thousands of files overlap.
    Check(ack.is_array() && std::all_of(ack.begin(), ack.end(), [](const Json& item) { return item.is_string(); }), review);
    auto accepted = ack.begin();
    for (const auto& file : r.overrides) {
        while (accepted != ack.end() && accepted->get_ref<const std::string&>() < file) ++accepted;
        Check(accepted != ack.end() && accepted->get_ref<const std::string&>() == file, review);
        ++accepted;
    }
}

#include "mod_resolution.inl"
} // namespace

Report Scan(const fs::path& game, const Package& pkg, const Options& options) {
    return Analyze(game, &pkg, options, Phase::Preview).report;
}

void Apply(const fs::path& game, const Package& pkg, const Report& reviewed) {
    Check(pkg.enabled, "Enable this mod before applying its order.");
    Publish(game, pkg, reviewed);
}

Package Toggle(const fs::path& game, const Package& p, const Report& reviewed) {
    Check(!p.Interrupted(), "Remove the unfinished copy before importing the archive again.");
    RequireListed(List(game), p);
    auto dest = p.path;
    dest.replace_extension(p.enabled ? ".off" : ".on");
    Check(!Present(dest), "Another file or folder already uses the destination. Check this location and select Rescan: " + PathText(dest));
    if (!p.enabled) {
        Publish(game, p, reviewed);
        return {dest, true};
    }
    std::error_code ec;
    fs::rename(p.path, dest, ec);
    Check(!ec, "Could not switch " + PathText(p.path.filename()) + ". Close any program using its files, check that the game folder is writable and try again.");
    // The mods still on: their plan again, in the saved mode and order, so Play is not refused
    // until another mod is applied (2026-12-13 review). A conflict only a choice can settle
    // (Strict mode) leaves it to the review, as before.
    try {
        for (const auto& next : List(game)) {
            if (!next.enabled || next.Interrupted())
                continue;
            const auto review = Scan(game, next, {});
            if (review.conflicts.empty())
                Publish(game, next, review);
            break;
        }
    } catch (const std::exception&) {
        // (Left for the review: Play says which mod to apply again.)
    }
    return {dest, !p.enabled};
}
void Remove(const fs::path& game, const Package& p) {
    Check(!p.enabled, "Disable an imported mod before removing it.");
    const auto lib = GameMods::Library(game);
    PlainLibrary(lib);
    const auto root = fs::canonical(lib);
    const auto target = fs::canonical(p.path);
    Check(target.parent_path() == root && (target.extension() == ".off" || target.extension() == ".removing" ||
          target.extension() == ".importing") &&
          !Reparse(p.path),
          "Only an imported package in this game's mod library can be removed.");
    // A power loss can land between deleting the ownership marker and deleting its empty folder.
    if (EmptyStage(p)) {
        fs::remove(target / "bbvr-package");
        fs::remove(target); // Nonrecursive, fails if anything appeared in it.
        return;
    }
    Check(GameMods::Owned(target) && !Reparse(target / "bbvr-package"), "The launcher could not verify ownership of this folder. No files were removed.");
    // Keep the ownership marker until all payload files are gone. A sharing violation leaves
    // an inactive, identifiable entry whose removal the user can retry.
    for (const auto& e : fs::recursive_directory_iterator(target))
        Check(!Reparse(e.path()), "Remove this link from the imported copy, then retry removal: " + PathText(e.path()));
    auto deleting = target;
    deleting.replace_extension(".removing");
    if (target != deleting) {
        Check(!Present(deleting), "Finish the earlier removal first.");
        std::error_code ec;
        fs::rename(target, deleting, ec);
        Check(!ec, "Could not start removing " + PathText(target.stem()) + ". Close any program using its files, then try Remove mod again.");
    }
    try {
        for (const auto& e : fs::directory_iterator(deleting))
            if (e.path().filename() != "bbvr-package") fs::remove_all(e.path());
        fs::remove(deleting / "bbvr-package");
        fs::remove(deleting);
    } catch (const fs::filesystem_error&) {
        throw std::runtime_error("Removal is unfinished. Close programs using the mod's files, then select Review and Retry removal.");
    }
}
void CheckForLaunch(const fs::path& game, const fs::path& runtime, bool bypass) {
    if (!bypass) {
        if (!Present(GameMods::Library(game))) return;
        const auto packages = List(game);
        if (std::none_of(packages.begin(), packages.end(), [](const auto& p) { return p.enabled; })) return;
    }
    // Inspect the executable's export table without starting it or invoking any code in it.
#ifdef _WIN32
    const auto image = LoadLibraryExW(runtime.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    const bool supported = image && GetProcAddress(image, "BldbrneVRManagedModsV1");
    const bool layered = image && GetProcAddress(image, "BldbrneVRManagedModsV2");
    const bool can_bypass = image && GetProcAddress(image, "BldbrneVRManagedModsV3");
    if (image) FreeLibrary(image);
    Check(!bypass || can_bypass, "Play without imported mods needs the updated Bldbrne-VR runtime.");
    Check(supported, "This emulator does not support launcher-managed mods. Select the updated Bldbrne-VR runtime or disable imported mods.");
#else
    // The native launcher ships with and starts only its sibling runtime.
    (void)runtime;
#endif
    if (bypass) return;
    const auto checked = Analyze(game, nullptr, {}, Phase::Launch);
#ifdef _WIN32
    Check(layered || checked.plan.inputs.empty(),
          "This mod combination needs the updated Bldbrne-VR runtime. Select the included runtime.");
#endif
}
} // namespace Launcher::Mods
