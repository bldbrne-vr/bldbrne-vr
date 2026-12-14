// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Included in mods.cpp's private namespace. Review and publication use the same
// resolver. Launch verifies only overlapping inputs and cached outputs, never repacks.
constexpr auto GameParam = "dvdroot_ps4/param/gameparam/gameparam.parambnd.dcx";
enum class Phase { Preview, Publish, Launch };
constexpr auto ReviewAgain =
    "Mod files or priorities changed. Review an enabled mod and apply the new choices.";
std::string ContentKey(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    Check(in.is_open(), "Cannot compare " + PathText(path));
    Digest hash;
    char chunk[65536];
    while (in.read(chunk, sizeof(chunk)) || in.gcount())
        hash.Add({chunk, static_cast<size_t>(in.gcount())});
    Check(in.eof() && !in.bad(), "Cannot finish comparing " + PathText(path));
    return hash.Finish();
}

// Use exactly one update layer, then the base game. Never guess the original
// when a packed update could mask the loose file, or fold in a third-party -mods.
fs::path Original(const fs::path& game, const std::string& rel) {
    for (const char* suffix : {"-UPDATE", "-patch"}) {
        auto root = game;
        root += suffix;
        if (!fs::is_directory(root)) {
            if (fs::is_regular_file(root += ".zar"))
                return {};
            continue;
        }
        if (fs::is_regular_file(root / rel))
            return root / rel;
        break;
    }
    return fs::is_regular_file(game / rel) ? game / rel : fs::path{};
}

struct Resolution {
    Report report;
    GameMods::Plan plan;
    std::map<std::string, Asset> copies;
    Params::Bytes merged;
    bool generate{};
};

Params::Bytes ReadParams(const fs::path& path) {
    auto size = fs::file_size(path);
    if (!size || size > Params::MaxPacked)
        return {};
    Params::Bytes bytes(static_cast<size_t>(size));
    std::ifstream in(path, std::ios::binary);
    Check(bool(in.read(reinterpret_cast<char*>(bytes.data()), bytes.size())),
          "Cannot read " + PathText(path));
    return bytes;
}

void Resolve(Resolution& result, const std::string& rel, const std::vector<Asset>& sources,
             const fs::path& original, const std::string& base, Phase phase) {
    auto& report = result.report;
    std::vector<const Asset*> variants;
    std::set<std::string> distinct;
    for (const auto& asset : sources) {
        if (asset.hash != base && distinct.insert(asset.hash).second)
            variants.push_back(&asset);
    }
    if (std::ranges::all_of(sources,
                            [&](const auto& a) { return a.hash == sources.front().hash; })) {
        report.resolved.push_back(rel + " - identical copies");
        return;
    }
    const auto& winner = *variants.front();
    if (!base.empty() &&
        std::ranges::any_of(sources, [&](const auto& a) { return a.hash == base; }))
        report.resolved.push_back(rel + " - skipped unchanged game data" +
                                  (variants.size() == 1 ? ", using " + winner.mod : ""));
    if (variants.size() > 1 && rel == GameParam && !original.empty()) {
        Params::Merge merge;
        if (merge.Start(ReadParams(original))) {
            for (const auto* source : variants) {
                if (!merge.Add(ReadParams(source->path), source->mod)) {
                    report.conflicts.push_back(source->mod +
                                               " has an incompatible parameter archive. Review the "
                                               "version or use Priority to select a whole file.");
                    return;
                }
            }
        }
        // A table two mods change in ways rows cannot combine: tables of one mod beside another
        // mod's could point at rows that are not there (an item lot at goods the winner lacks).
        // The winner's whole gameplay file then, as Priority (2026-12-13 review).
        if (!merge.unsafe.empty()) {
            report.warnings.push_back(
                "Gameplay data - " + merge.unsafe.front() +
                (merge.unsafe.size() > 1
                     ? " and " + std::to_string(merge.unsafe.size() - 1) + " more tables"
                     : "") +
                " changed by more than one mod in ways that cannot be combined: using " +
                winner.mod + "'s whole gameplay file so its tables stay consistent");
        } else if (merge.Started()) {
            result.plan.merged = merge.changed;
            report.resolved.push_back(
                "Gameplay data - " + std::to_string(merge.changed) +
                (merge.changed == 1 ? " changed table across " : " changed tables across ") +
                std::to_string(variants.size()) + " mods");
            if (merge.combined_rows)
                report.resolved.push_back("Kept " + std::to_string(merge.combined_rows) +
                                          (merge.combined_rows == 1
                                               ? " additional row in a shared gameplay table"
                                               : " additional rows in shared gameplay tables"));
            report.warnings.insert(report.warnings.end(), merge.conflicts.begin(),
                                   merge.conflicts.end());
            result.generate = true;
            if (phase == Phase::Publish) {
                result.merged = merge.Pack();
                Check(!result.merged.empty(),
                      "Could not verify the merged gameplay archive. No changes applied.");
            }
            return;
        }
    }
    if (&winner != &sources.front()) {
        result.copies.emplace(rel, winner);
        result.generate = true;
    }
    for (size_t i = 1; i < variants.size(); ++i)
        report.warnings.push_back(rel + " - using " + winner.mod + " over " + variants[i]->mod +
                                  (rel == GameParam ? " (whole archive, no table merge)" : ""));
}

// Large asset copies are verified byte-for-byte at publication. Play checks their
// metadata, while gameplay parameters and small files still get a content check.
bool UseFileStamp(const fs::path& file, uintmax_t size) {
    return size > 4 * 1024 * 1024 && file.filename() != "gameparam.parambnd.dcx";
}

// Only the launcher's two dedicated cache slots are writable. Never clean an
// unrecognised directory or follow a link, including a junction on Windows.
std::string CacheKey(const fs::path& cache, bool validate_only = false) {
    Check(GameMods::PlainDirectory(cache) && GameMods::Owned(cache, GameMods::CacheMarker) &&
              !Reparse(cache / GameMods::CacheMarker),
          "Unrecognised compatibility folder. Move it aside and review the mods again: " +
              PathText(cache));
    std::map<std::string, std::string> keys;
    for (const auto& e : fs::recursive_directory_iterator(cache)) {
        Check(!Reparse(e.path()), "Unexpected link in the compatibility folder.");
        if (e.is_directory() || e.path() == cache / GameMods::CacheMarker)
            continue;
        const auto key = e.path().lexically_relative(cache).generic_string();
        Check(e.is_regular_file() && key.starts_with("content/dvdroot_ps4/") &&
                  AssetFile(std::string_view(key).substr(std::string_view("content/").size())),
              "Unexpected file in the compatibility folder. Move it aside and try again.");
        if (!validate_only) {
            const auto size = e.file_size();
            if (UseFileStamp(e.path(), size)) {
                const auto stamp = static_cast<int64_t>(e.last_write_time().time_since_epoch().count());
                keys.emplace(key, "stamp:" + std::to_string(size) + ":" + std::to_string(stamp));
            } else {
                keys.emplace(key, ContentKey(e.path()));
            }
        }
    }
    Digest hash;
    for (const auto& [rel, key] : keys) {
        hash.Add(rel);
        hash.Add(key);
    }
    return hash.Finish();
}

Resolution Analyze(const fs::path& game, const Package* selected, const Options& options,
                   Phase phase) {
    const bool launch = phase == Phase::Launch;
    auto packages = List(game);
    Resolution result;
    auto& report = result.report;
    auto& plan = result.plan;
    const auto lib = GameMods::Library(game);
    const auto saved = GameMods::ReadPlan(lib);
    if (selected) {
        RequireListed(packages, *selected);
        if (selected->Interrupted())
            return result;
    }
    std::erase_if(packages, [](const Package& p) { return p.Interrupted(); });
    plan.mode = options.mode.empty() ? saved.mode : options.mode;
    Check(plan.mode == "smart" || plan.mode == "priority" || plan.mode == "strict",
          "Unknown mod mode.");
    report.options.mode = plan.mode;
    report.positions = packages.size();
    if (selected) {
        auto it = std::find_if(packages.begin(), packages.end(),
                               [&](const auto& p) { return p.path == selected->path; });
        const int pos =
            options.position < 0 ? static_cast<int>(it - packages.begin()) : options.position;
        Check(pos >= 0 && size_t(pos) < packages.size(), ReviewAgain);
        report.priority_changed = pos != it - packages.begin() || plan.mode != saved.mode;
        report.pending = report.priority_changed;
        packages.erase(it);
        packages.insert(packages.begin() + pos, *selected);
        report.options.position = pos;
    }

    auto legacy = Legacy(game);
    if (!fs::is_directory(legacy)) {
        if (fs::is_regular_file(legacy += ".zar"))
            report.conflicts.emplace_back(
                "Existing shadPS4 mods are in a .zar archive and cannot be checked.");
        legacy.clear();
    }
    Index files;
    for (const auto& p : packages) {
        plan.order.push_back(GameMods::Label(p.path));
        const bool chosen = selected && selected->path == p.path;
        if (!p.enabled && !chosen)
            continue;
        plan.active.push_back(plan.order.back());
        auto details = Inspect(p, legacy, files, chosen);
        plan.overrides += details.overrides.size();
        report.conflicts.insert(report.conflicts.end(), details.conflicts.begin(),
                                details.conflicts.end());
        if (launch)
            CheckExternal(p, details);
        if (chosen) {
            report.files = details.files;
            report.overrides = std::move(details.overrides);
            report.cautions = std::move(details.cautions);
            report.bbhost_extras = details.bbhost_extras;
            report.shared = std::move(details.shared);
            report.has_file_list = details.has_file_list;
        }
    }
    Digest digest, review;
    digest.Add(plan.mode);
    // Review and Apply always compare contents. At launch, verify gameplay archives
    // and small overlaps by content, but avoid rereading multi-GB texture packs.
    const auto fingerprint = [&](const fs::path& file) {
        const auto size = fs::file_size(file);
        const bool large = UseFileStamp(file, size);
        std::string hash;
        if (!launch || !large)
            hash = ContentKey(file);
        if (large) {
            digest.Add(std::to_string(size));
            digest.Add(std::to_string(
                static_cast<int64_t>(fs::last_write_time(file).time_since_epoch().count())));
        } else
            digest.Add(hash);
        if (!launch)
            review.Add(hash);
        return hash;
    };
    bool overlaps = false;
    for (auto& [rel, sources] : files) {
        // Legacy imports have no original file list. Bind the preview to which
        // mod supplies each file, even for paths with no conflicts.
        if (!launch) {
            review.Add(rel);
            review.Add(std::to_string(sources.size()));
            for (const auto& source : sources)
                review.Add(source.mod);
        }
        if (sources.size() < 2)
            continue;
        // Empty paths are directory entries, including empty directories.
        const auto dirs =
            std::ranges::count_if(sources, [](const auto& a) { return a.path.empty(); });
        if (dirs) {
            if (static_cast<size_t>(dirs) != sources.size())
                report.conflicts.push_back(rel + " is a file in one mod and a folder in another.");
            continue;
        }
        overlaps = true;
        if (plan.mode == "strict") {
            report.conflicts.push_back(rel + " supplied by " + sources.front().mod + " and " +
                                       sources[1].mod + ". Choose Smart or disable one mod.");
            continue;
        }
        digest.Add(rel);
        // (v2: a table two mods change in ways that cannot be combined takes the whole file.)
        if (plan.mode == "smart" && rel == GameParam)
            digest.Add("fixed-rows-v2");
        for (auto& source : sources) {
            digest.Add(source.mod);
            source.hash = fingerprint(source.path);
        }
        // Pick both halves of a collision or texture archive by priority, even if just one
        // half happens to match the game. Mixing providers can invalidate offsets.
        const auto original =
            plan.mode == "smart" && !PairedArchive(rel) ? Original(game, rel) : fs::path{};
        digest.Add(original.empty() ? "no-base" : "base");
        const std::string base = original.empty() ? "" : fingerprint(original);
        if (!launch)
            Resolve(result, rel, sources, original, base, phase);
    }
    plan.overrides += report.warnings.size();
    if (overlaps)
        plan.inputs = digest.Finish();
    const bool stale = !saved.valid || saved.inputs != plan.inputs ||
                       (saved.slot >= 0 && saved.active != plan.active);
    if (launch) {
        if (!report.conflicts.empty())
            throw std::runtime_error(report.conflicts.front());
        // A disabled provider can leave a dormant cache. The runtime also requires
        // the exact active set. Nothing can mask a remaining single provider.
        Check(!overlaps || (!stale && plan.mode != "strict"), ReviewAgain);
        if (saved.slot >= 0 && saved.active == plan.active) {
            Check(overlaps && !saved.output.empty() &&
                      CacheKey(GameMods::Cache(lib, saved.slot)) == saved.output,
                  ReviewAgain);
        }
    } else {
        report.pending |= stale || (result.generate != (saved.slot >= 0));
        review.Add(GameMods::Label(selected->path));
        review.Add(saved.inputs);
        review.Add(plan.inputs);
        review.Add(plan.mode);
        for (const auto& label : plan.order)
            review.Add(label);
        review.Add("active");
        for (const auto& label : plan.active)
            review.Add(label);
        report.reviewed = review.Finish();
    }
    return result;
}

void Publish(const fs::path& game, const Package& pkg, const Report& reviewed) {
    auto result = Analyze(game, &pkg, reviewed.options, Phase::Publish);
    auto& plan = result.plan;
    auto& current = result.report;
    if (!current.conflicts.empty())
        throw std::runtime_error(current.conflicts.front());
    Check(!reviewed.has_file_list || current.has_file_list,
          "The original file list disappeared after review. Remove the imported copy and import "
          "the archive again.");
    Check(current.overrides == reviewed.overrides && current.reviewed == reviewed.reviewed,
          ReviewAgain);
    const auto lib = GameMods::Library(game);
    const auto saved = GameMods::ReadPlan(lib);
    if (!pkg.enabled) {
        const auto ack = pkg.path / "overrides.json";
        const auto choices = Json(current.overrides).dump();
        Check(choices.size() <= 4 * 1024 * 1024, "Too many external overrides.");
        if (Present(ack))
            Check(fs::is_regular_file(ack) && !Reparse(ack) &&
                      fs::file_size(ack) <= 4 * 1024 * 1024,
                  "This mod's saved choices are damaged. Remove its disabled copy and import the "
                  "archive again.");
        Write(ack, choices);
    }
    if (result.generate) {
        plan.slot = saved.slot == 0 ? 1 : 0;
        const auto cache = GameMods::Cache(lib, plan.slot);
        if (fs::exists(cache)) {
            CacheKey(cache, true);
            // Marker last so an interrupted cleanup can be retried.
            for (const auto& entry : fs::directory_iterator(cache))
                if (entry.path().filename() != GameMods::CacheMarker)
                    fs::remove_all(entry.path());
            fs::remove(cache / GameMods::CacheMarker);
            fs::remove(cache);
        }
        Check(fs::create_directory(cache), "Cannot create compatibility folder.");
        const auto write = [](const fs::path& path, const void* data, size_t size) {
            File f(OpenFile(path, true), fclose);
            Check(f && fwrite(data, 1, size, f.get()) == size && fclose(f.release()) == 0,
                  "Cannot save compatibility data. Check free disk space and permissions.");
        };
        write(cache / GameMods::CacheMarker, GameMods::Owner.data(), GameMods::Owner.size());
        for (const auto& [rel, source] : result.copies) {
            const auto dest = cache / "content" / rel;
            fs::create_directories(dest.parent_path());
            fs::copy_file(source.path, dest);
            Check(ContentKey(dest) == source.hash, ReviewAgain);
        }
        if (!result.merged.empty()) {
            const auto dest = cache / "content" / GameParam;
            fs::create_directories(dest.parent_path());
            write(dest, result.merged.data(), result.merged.size());
        }
        plan.output = CacheKey(cache);
    }
    const auto path = lib / GameMods::PlanName;
    if (fs::exists(path))
        Check(!Reparse(path) && fs::is_regular_file(path), "Invalid mod priority file.");
    const auto text =
        Json{{"version", 2},          {"mode", plan.mode},     {"order", plan.order},
             {"active", plan.active}, {"inputs", plan.inputs}, {"slot", plan.slot},
             {"output", plan.output}, {"merged", plan.merged}, {"overrides", plan.overrides}}
            .dump();
    Check(text.size() <= 4 * 1024 * 1024, "The mod library is too large.");
    // Publish only after the new content is complete. If the plan cannot be
    // saved, restore the previous active set and leave its cache untouched.
    auto enabled = pkg.path;
    enabled.replace_extension(".on");
    if (!pkg.enabled)
        fs::rename(pkg.path, enabled);
    try {
        Write(path, text);
    } catch (...) {
        if (!pkg.enabled)
            fs::rename(enabled, pkg.path);
        throw;
    }
}
