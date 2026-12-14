// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Standalone, no game or headset required. Optional input: a local gameparam archive.
#include <chrono>
#include <iostream>
#include <stdexcept>
#include "core/file_sys/mod_layers.h"
#include "mod_params.h"
#include "mods.h"
#include "core/vr/vr_ini.h"

#ifdef _WIN32
extern "C" __declspec(dllexport) void BldbrneVRManagedModsV1() {}
extern "C" __declspec(dllexport) void BldbrneVRManagedModsV2() {}
extern "C" __declspec(dllexport) void BldbrneVRManagedModsV3() {}
#endif
namespace fs = std::filesystem;
namespace M = Launcher::Mods;
namespace P = M::Params;
using P::Bytes;

static void Require(bool passed, const char* why) {
    if (!passed)
        throw std::runtime_error(why);
}
template <class F>
static void Refused(F fn) {
    try {
        fn();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("expected a rejected change");
}
static void Save(const fs::path& path, const Bytes& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    out.close();
    Require(bool(out), "save fixture");
}
static Bytes Load(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
static Bytes Wrap(const Bytes& data, const Bytes& header) {
    mz_ulong size = mz_compressBound(static_cast<mz_ulong>(data.size()));
    Bytes stream(size);
    Require(mz_compress2(stream.data(), &size, data.data(), static_cast<mz_ulong>(data.size()),
                         1) == MZ_OK,
            "compress fixture");
    stream.resize(size);
    P::T::Dcx dcx{};
    dcx.dcs = 24;
    dcx.stream = 76;
    return P::T::RebuildDcx(header, dcx, stream, static_cast<uint32_t>(data.size()));
}
static Bytes Fixture() {
    Bytes bnd(480), header(76);
    std::memcpy(header.data(), "DCX", 3);
    std::memcpy(header.data() + 24, "DCS", 3);
    std::memcpy(header.data() + 36, "DCP\0DFLT", 8);
    std::memcpy(header.data() + 68, "DCA", 3);
    std::memcpy(bnd.data(), "BND4", 4);
    bnd[12] = 2;
    bnd[32] = 36;
    bnd[40] = 224;
    bnd[48] = 1;
    bnd[49] = 0x74;
    header[75] = 8;
    for (int i = 0; i < 2; ++i) {
        size_t at = 64 + 36 * i, offset = 224 + 128 * i, name = 136 + 32 * i;
        bnd[at] = 0x40;
        bnd[at + 8] = bnd[at + 16] = 128;
        P::K::PutAt<uint32_t>(bnd, at + 24, static_cast<uint32_t>(offset));
        bnd[at + 28] = uint8_t(i);
        bnd[at + 32] = uint8_t(name);
        std::memcpy(bnd.data() + name, i ? u"B.param" : u"A.param", 16);
        bnd[offset + 45] = 4;
        bnd[offset + 10] = 1;
        bnd[offset + 72] = 88;
    }
    return Wrap(bnd, header);
}
// Three independently authored rows. Header, row directory and names are immutable.
static void TestRows() {
    const auto packed = Fixture();
    P::Archive archive;
    Require(archive.Decode(packed), "row fixture");
    auto& b = archive.data;
    b.resize(544);
    std::fill(b.begin() + 224, b.end(), 0);
    for (size_t table = 0; table < 2; ++table) {
        size_t at = 64 + 36 * table, offset = 224 + 160 * table;
        b[at + 8] = b[at + 16] = 160;
        P::K::PutAt<uint32_t>(b, at + 24, static_cast<uint32_t>(offset));
        b[offset + 45] = 4;
        b[offset + 10] = 3;
        b[offset + 48] = 136;
        b[offset] = 148;
        for (size_t i = 0; i < 3; ++i) {
            b[offset + 64 + 24 * i] = uint8_t(100 + i);
            b[offset + 72 + 24 * i] = uint8_t(136 + 4 * i);
            b[offset + 80 + 24 * i] = uint8_t(148 + 4 * i);
        }
    }
    const auto edit = [&](std::initializer_list<std::pair<size_t, uint8_t>> changes) {
        auto copy = b;
        for (const auto& [at, value] : changes)
            copy.at(224 + at) = value;
        return Wrap(copy, packed);
    };
    const auto a = edit({{136, 1}}), d = edit({{140, 2}});
    P::Merge merge;
    Require(merge.Start(edit({})) && merge.Add(a, "A") && merge.Add(d, "B") &&
                merge.Add(edit({{136, 1}, {141, 9}, {144, 3}}), "C"),
            "row merge failed");
    Require(merge.combined_rows == 2 && merge.conflicts.size() == 1 &&
                merge.conflicts.front().find("row 101 uses B over C") != std::string::npos,
            "row owner");
    P::Archive out;
    Require(out.Decode(merge.Pack()), "row merge reread");
    auto expected = b;
    expected[224 + 136] = 1;
    expected[224 + 140] = 2;
    expected[224 + 144] = 3;
    Require(out.data == expected, "row merge changed other bytes");
    for (size_t field : {0, 48, 64, 96, 148}) {
        P::Merge fallback;
        Require(fallback.Start(edit({})) && fallback.Add(a, "A") &&
                    fallback.Add(edit({{140, 2}, {field, 33}}), "B") == (field != 96),
                "layout validation");
        if (field != 96)
            Require(fallback.conflicts.size() == 1 && fallback.Selected(0)[140] == 0,
                    "layout fallback");
    }
    for (const auto& [field, value] :
         std::vector<std::pair<size_t, uint8_t>>{{88, 100}, {96, 141}, {0, 149}, {80, 139}}) {
        const auto before = b[224 + field];
        b[224 + field] = value;
        P::Merge fallback;
        Require(fallback.Start(edit({})) && fallback.Add(edit({{136, 1}}), "A") &&
                    fallback.Add(edit({{140, 2}}), "B") && fallback.conflicts.size() == 1 &&
                    fallback.Selected(0)[140] == 0,
                "ambiguous layout merged");
        b[224 + field] = before;
    }
}

static void TestSevenZip(const fs::path& root, const fs::path& exe) {
    // One LZMA solid block made with bsdtar --format=7zip. Two game files
    // (a.dcx = "a", b.dcx = "bc") and setup.exe = "ignored".
    const Bytes original{
        0x37, 0x7a, 0xbc, 0xaf, 0x27, 0x1c, 0x00, 0x03, 0x46, 0x04, 0xe2, 0xe1, 0xb0, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x22, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x96, 0x21, 0x65, 0x2c, 0x00, 0x30, 0x98, 0x88, 0x98, 0xb6, 0xc6, 0xb8, 0xc0, 0x6d,
        0xad, 0x88, 0xc3, 0x1d, 0x31, 0xff, 0xfe, 0x2d, 0x40, 0x00, 0x00, 0x00, 0x81, 0x33,
        0x07, 0xae, 0x0f, 0xcf, 0x39, 0xb0, 0x0c, 0x07, 0xc8, 0x43, 0x80, 0x83, 0x81, 0x5b,
        0xff, 0xac, 0x76, 0xcf, 0x78, 0x3f, 0x0e, 0x67, 0xa4, 0xba, 0x35, 0xd5, 0x43, 0x14,
        0xf0, 0xb7, 0x76, 0x3c, 0x2e, 0x39, 0x80, 0x5e, 0xfc, 0xd1, 0x16, 0x09, 0x8c, 0xa6,
        0x9a, 0x10, 0x01, 0x2f, 0x3a, 0x0c, 0xc7, 0x37, 0x3b, 0x65, 0xec, 0x0d, 0x20, 0x9c,
        0xa0, 0xbe, 0xf6, 0x11, 0x08, 0x52, 0x54, 0x31, 0x4b, 0x59, 0x32, 0xc3, 0xfe, 0xbb,
        0xbd, 0x44, 0x87, 0xbb, 0x9e, 0xd5, 0xd3, 0x3c, 0x76, 0x26, 0x7e, 0xa3, 0x14, 0x34,
        0xe9, 0x68, 0xcd, 0xe1, 0x57, 0x6b, 0x9e, 0x53, 0x37, 0xf2, 0xa1, 0xb9, 0x7a, 0xaa,
        0x75, 0x71, 0xbb, 0xec, 0x9e, 0x54, 0x0e, 0xa1, 0x96, 0x15, 0x4b, 0x17, 0x7a, 0x56,
        0x7f, 0x85, 0x79, 0x9c, 0xa8, 0xe7, 0x67, 0x16, 0x8a, 0x5e, 0x2e, 0xc7, 0x58, 0x63,
        0x5f, 0x71, 0x28, 0xed, 0x5e, 0x34, 0x90, 0xa6, 0x0e, 0x32, 0xea, 0x40, 0x55, 0x1e,
        0x09, 0x38, 0xc8, 0x64, 0x1c, 0xfe, 0xb6, 0xff, 0xfb, 0xb1, 0x58, 0x00, 0x17, 0x06,
        0x14, 0x01, 0x09, 0x80, 0x9c, 0x00, 0x07, 0x0b, 0x01, 0x00, 0x01, 0x23, 0x03, 0x01,
        0x01, 0x05, 0x5d, 0x00, 0x00, 0x80, 0x00, 0x0c, 0x81, 0x07, 0x0a, 0x01, 0x20, 0x67,
        0x2a, 0x63, 0x00, 0x00,
    };
    const auto archive = root / "Solid.7Z", game = root / "Seven";
    fs::create_directory(game);
    Save(archive, original);
    const auto preview = M::PreviewZip(archive);
    Require(preview.skipped == 1 && preview.folders.size() == 1, "7z preview");
    Refused([&] { M::Import(game, archive); });
    Refused([&] { M::Import(game, archive, "stale", 0); });
    auto damaged = original;
    damaged[33] ^= 1; // Keep the directory intact, damage only the compressed payload.
    Save(archive, damaged);
    Require(M::PreviewZip(archive).token == preview.token, "7z fixture directory");
    Refused([&] { M::Import(game, archive, preview.token, 0); });
    Require(M::List(game).empty(), "partial 7z import");
    Save(archive, Bytes(original.begin(), original.begin() + 20));
    Refused([&] { M::PreviewZip(archive); });
    Save(archive, original);
    auto pkg = M::Import(game, archive, preview.token, 0);
    const auto report = M::Scan(game, pkg);
    const auto dir = pkg.path / "content/dvdroot_ps4/chr";
    Require(!pkg.enabled && report.files == 2 && Load(dir / "a.dcx") == Bytes{'a'} &&
                Load(dir / "b.dcx") == Bytes{'b', 'c'} && !fs::exists(pkg.path / "content/setup.exe"),
            "solid 7z content");
    pkg = M::Toggle(game, pkg, report);
    M::CheckForLaunch(game, exe);
    M::Remove(game, M::Toggle(game, pkg, {}));
    Require(Load(archive) == original, "changed 7z");
}

static void TestZip(const fs::path& root, const fs::path& exe) {
    const auto zip = root / "Options.zip", game = root / "Options";
    fs::create_directory(game);
    const auto make_zip = [&](std::initializer_list<const char*> paths) {
        mz_zip_archive writer{};
        Require(mz_zip_writer_init_heap(&writer, 0, 0), "zip writer");
        for (const auto* path : paths)
            Require(mz_zip_writer_add_mem(&writer, path, path, std::strlen(path), 0), "zip entry");
        void* data{};
        size_t size{};
        Require(mz_zip_writer_finalize_heap_archive(&writer, &data, &size), "zip finish");
        mz_zip_writer_end(&writer);
        const auto* bytes = static_cast<const uint8_t*>(data);
        Save(zip, Bytes(bytes, bytes + size));
        mz_free(data);
    };
    const auto create = [&](const char* extra) {
        make_zip(
            {"main/dvdroot_ps4/chr/a.dcx", "gems/dvdroot_ps4/chr/a.dcx", "_data/chr/a.dcx", extra});
    };
    create("setup.exe");
    const auto preview = M::PreviewZip(zip);
    Require(preview.NeedsChoice() && preview.skipped == 2 && preview.folders.size() == 2,
            "zip choices");
    Refused([&] { M::Import(game, zip); });
    Refused([&] { M::Import(game, zip, preview.token, 2); });
    create("other.exe");
    Refused([&] { M::Import(game, zip, preview.token, 1); });
    Require(M::List(game).empty(), "stale selection imported");
    auto original = Load(zip);
    auto pkg = M::Import(game, zip, M::PreviewZip(zip).token, 1);
    const auto bytes = Load(pkg.path / "content/dvdroot_ps4/chr/a.dcx");
    Require(!pkg.enabled && M::Scan(game, pkg).files == 1 &&
                std::string(bytes.begin(), bytes.end()) == "gems/dvdroot_ps4/chr/a.dcx",
            "wrong ZIP choice");
    const auto review = M::Scan(game, pkg);
    const auto extra = pkg.path / "content/dvdroot_ps4/chr/unlisted.dcx";
    Save(extra, {1});
    Refused([&] { M::Toggle(game, pkg, review); });
    fs::remove(extra);
    pkg = M::Toggle(game, pkg, review);
    M::CheckForLaunch(game, exe);
    for (const auto* asset : {"unreviewed.bin", "dvdroot_ps4/chr/unlisted.dcx"}) {
        const auto path = pkg.path / "content" / asset;
        Save(path, {1});
        Refused([&] { M::CheckForLaunch(game, exe); });
        M::CheckForLaunch(game, exe, true);
        fs::remove(path);
    }
    M::CheckForLaunch(game, exe);
    M::Remove(game, M::Toggle(game, pkg, {}));
    Require(Load(zip) == original, "changed ZIP");
    // Sort the runtime-specific option ahead of the plain one. An incomplete
    // collision pair split between options must never be reassembled.
    make_zip({"plain/dvdroot_ps4/chr/plain.dcx", "plain/dvdroot_ps4/map/split.hkxbhd",
              "other/dvdroot_ps4/map/split.hkxbdt", "other/dvdroot_ps4/map/m32/H32.HKXBHD",
              "other/dvdroot_ps4/map/m32/H32.HKXBDT",
              "other/dvdroot_ps4/param/drawparam/m29.gparam",
              "other/dvdroot_ps4/chr/ignored.gparam", "other/plugins/weather.dll",
              "other/patches/weather.toml"});
    const auto choices = M::PreviewZip(zip);
    Require(choices.folders.size() == 2 && choices.skipped == 5 && choices.HasBbhostExtras(0) &&
                !choices.HasBbhostExtras(1),
            "wrong folder warnings or split collision pair");
    auto variant = M::Import(game, zip, choices.token, 0);
    auto plain = M::Import(game, zip, choices.token, 1);
    auto assets = M::Scan(game, variant);
    Require(assets.files == 3 && assets.bbhost_extras && !M::Scan(game, plain).bbhost_extras,
            "wrong dependency warning after import");
    variant = M::Toggle(game, variant, assets);
    M::CheckForLaunch(game, exe);
    Require(M::Scan(game, variant).bbhost_extras, "warning lost after enabling");
    M::Remove(game, M::Toggle(game, variant, {}));
    M::Remove(game, plain);
    create("chr/CON.dcx");
    Refused([&] { M::PreviewZip(zip); });
}

static M::Package Mod(const fs::path& game, const char* name, const fs::path& rel,
                      const Bytes& data) {
    const auto path = GameMods::Library(game) / (std::string(name) + ".off");
    Save(path / "content" / rel, data);
    std::ofstream(path / "bbvr-package", std::ios::binary) << GameMods::Owner;
    return {path, false};
}

static void TestCollisionPriority(const fs::path& game, const fs::path& exe) {
    const fs::path index = "dvdroot_ps4/map/m32/h32.hkxbhd",
                   data = "dvdroot_ps4/map/m32/h32.hkxbdt";
    Save(game / index, {1});
    Save(game / data, {2});
    auto first = Mod(game, "First", index, {1});
    Save(first.path / "content" / data, {3});
    auto second = Mod(game, "Second", index, {4});
    Save(second.path / "content" / data, {2});
    first = M::Toggle(game, first, M::Scan(game, first));
    second = M::Toggle(game, second, M::Scan(game, second));
    M::CheckForLaunch(game, exe);
    Require(GameMods::Active(game) == std::vector<fs::path>{first.path, second.path},
            "mixed collision pair");
    M::Apply(game, second, M::Scan(game, second, {"smart", 0}));
    M::CheckForLaunch(game, exe);
    Require(GameMods::Active(game) == std::vector<fs::path>{second.path, first.path},
            "mixed reordered pair");
}

static void Test(const fs::path& game, const fs::path& exe, const Bytes& original) {
    const auto lib = GameMods::Library(game);
    const fs::path rel = "dvdroot_ps4/param/gameparam/gameparam.parambnd.dcx";
    const fs::path chr = "dvdroot_ps4/chr/c0000.dcx";
    Save(game / rel, original);
    P::Archive base;
    Require(base.Decode(original), "fixture not recognised");
    const auto offset = [&](size_t i) { return base.tables.at(i).entry.offset + 88; };
    auto edit = [&](size_t i, uint8_t delta) {
        auto data = base.data;
        data.at(offset(i)) ^= delta;
        return Wrap(data, original);
    };
    const auto one = edit(0, 1), two = edit(1, 2);
    auto a = Mod(game, "Alpha", rel, one);
    a = M::Toggle(game, a, M::Scan(game, a));
    auto b = Mod(game, "Beta", rel, two);
    auto blocked = M::Scan(game, b, {"strict"});
    Require(!blocked.conflicts.empty(), "strict conflict");
    Refused([&] { M::Toggle(game, b, blocked); });
    const auto preview = M::Scan(game, b);
    Require(preview.warnings.empty() && preview.resolved.size() == 1, "disjoint merge");
    Require(GameMods::Active(game).size() == 1, "preview must not activate");
    Save(b.path / "content" / chr, {1});
    Refused([&] { M::Toggle(game, b, preview); });
    fs::remove(b.path / "content" / chr);
    fs::remove((b.path / "content" / chr).parent_path());
    b = M::Toggle(game, b, preview);
    M::CheckForLaunch(game, exe);
    auto active = GameMods::Active(game);
    Require(active.size() == 3, "missing compatibility layer");
    Require(!preview.cautions.empty(), "missing gameplay advisory");
    GameMods::Plan plan;
    auto layers = GameMods::Active(game, false, &plan);
    auto summary = GameMods::Summary(plan, layers, false);
    Require(summary.find("Alpha > Beta") != std::string::npos &&
                summary.find("merged_tables=2") != std::string::npos &&
                summary.find("bbvr-cache") == std::string::npos,
            "incorrect mod diagnostic");
    Save(a.path / "bbvr-import-v1" / "content.id", {1, 2, 3});
    Require(summary != GameMods::Summary(plan, layers, false), "import identity ignored");
    fs::remove(a.path / "bbvr-import-v1" / "content.id");
    fs::remove(a.path / "bbvr-import-v1");
    Require(GameMods::Summary(plan, {}, true).find("skipped") != std::string::npos,
            "bypass diagnostic");
    P::Archive merged;
    Require(merged.Decode(Load(active[0] / "content" / rel)), "reread merge");
    for (size_t i = 0; i < base.tables.size(); ++i) {
        auto view = base.Payload(i);
        Bytes expected(view.begin(), view.end());
        if (i < 2)
            expected[88] ^= uint8_t(i + 1);
        Require(std::ranges::equal(expected, merged.Payload(i)), "incorrect merged table");
    }
    Require(Load(game / rel) == original && Load(a.path / "content" / rel) == one &&
                Load(b.path / "content" / rel) == two,
            "source file changed");
    const auto other = GameMods::Cache(lib, 1);
    Save(other / "unrelated.txt", {9});
    Refused([&] { M::Apply(game, a, M::Scan(game, a)); });
    Require(Load(other / "unrelated.txt") == Bytes{9}, "overwrote an unowned directory");
    fs::rename(other, game / "unrelated");
    M::CheckForLaunch(game, exe);
    Save(active[0] / "content" / rel, {1, 2});
    Refused([&] { M::CheckForLaunch(game, exe); });
    M::CheckForLaunch(game, exe, true);
    Require(GameMods::Active(game, true).empty() && GameMods::Active(game) == active,
            "one-session bypass changed the load order");
    M::Apply(game, a, M::Scan(game, a));
    M::CheckForLaunch(game, exe);
    // Gamma and Alpha change table 0 in ways rows cannot combine: Smart takes the winner's whole
    // gameplay file (2026-12-13 review: one mod's tables beside another's could point at rows
    // that are not there), so Beta's table 1 is not mixed in, and says why.
    auto c = Mod(game, "Gamma", rel, edit(0, 4));
    Require(M::EnabledCount(game) == 2, "disabled mod counted on Play");
    Require(M::Scan(game, c, {"strict"}).priority_changed, "mode-only preview lost");
    auto review = M::Scan(game, c, {"smart", 0});
    Require(review.priority_changed && review.pending && M::EnabledCount(game) == 2,
            "preview changed the active mod count");
    Require(std::ranges::any_of(review.warnings,
                                [](const std::string& w) {
                                    return w.find("cannot be combined") != std::string::npos &&
                                           w.find("Gamma's whole gameplay file") !=
                                               std::string::npos;
                                }),
            "table conflict preview");
    c = M::Toggle(game, c, review);
    Require(!M::Scan(game, c).priority_changed && M::EnabledCount(game) == 3,
            "applied order still shown as a preview");
    M::CheckForLaunch(game, exe);
    Require(M::List(game).front().path == c.path, "saved priority");
    P::Archive three;
    Require(three.Decode(Load(GameMods::Active(game).front() / "content" / rel)) &&
                three.Payload(0)[88] == (base.Payload(0)[88] ^ 4) &&
                three.Payload(1)[88] == base.Payload(1)[88],
            "an unsafe table conflict mixed in another mod's table");

    // Disabling a mod applies the others' plan again: Play is never refused for it (2026-12-13
    // review), and Alpha and Beta are merged again.
    c = M::Toggle(game, c, {});
    Require(!M::Scan(game, b).priority_changed && M::EnabledCount(game) == 2,
            "disable left a preview or counted the generated compatibility package");
    M::CheckForLaunch(game, exe);
    Require(GameMods::Active(game).size() == 3, "the remaining mods' merge after a disable");
    M::Apply(game, b, M::Scan(game, b, {"priority", 0}));
    Require(GameMods::Active(game).front() == b.path, "priority winner");
    M::CheckForLaunch(game, exe);
    b = M::Toggle(game, b, {});
    M::CheckForLaunch(game, exe);
    Require(GameMods::Active(game) == std::vector<fs::path>{a.path}, "disabled cache leaked");
    M::Apply(game, a, M::Scan(game, a, {"smart"}));
    Save(b.path / "content" / rel, one);
    auto same = M::Scan(game, b);
    Require(same.resolved.size() == 1 && same.warnings.empty(), "identical files");
    Save(b.path / "content" / rel, two);
    Refused([&] { M::Toggle(game, b, same); });
    Save(b.path / "content" / rel, {1, 2, 3});
    Require(!M::Scan(game, b).conflicts.empty(), "malformed archive");
    Save(b.path / "content" / rel, one);
    Save(game / chr, {0});
    auto patch = game;
    patch += "-patch";
    Save(patch / chr, {1});
    Save(a.path / "content" / chr, {2});
    Save(b.path / "content" / chr, {1});
    b = M::Toggle(game, b, M::Scan(game, b, {"smart", 0}));
    M::CheckForLaunch(game, exe);
    Require(Load(GameMods::Active(game).front() / "content" / chr) == Bytes{2},
            "ignored updated original");
    Save(b.path / "content" / chr, {3});
    Refused([&] { M::CheckForLaunch(game, exe); });
    auto replace = M::Scan(game, b);
    Require(replace.warnings.size() == 1, "file priority warning");
    M::Apply(game, b, replace);
    M::CheckForLaunch(game, exe);
    Require(GameMods::Active(game).front() == b.path, "priority after rebuild");
    auto d = Mod(game, "Nested", chr / "name.dcx", {9});
    Require(!M::Scan(game, d).conflicts.empty(), "file vs folder");
    auto corrupt = base.data;
    P::K::PutAt<uint32_t>(corrupt, 64 + 24, 0xfffffff0u);
    Require(!P::Archive{}.Decode(Wrap(corrupt, original)), "out-of-bounds entry");
    const auto large = fs::path("dvdroot_ps4/parts/set.dcx");
    Save(a.path / "content" / large, Bytes(5 << 20, 1));
    Save(b.path / "content" / large, Bytes(5 << 20, 2));
    auto pending = M::Scan(game, b);
    Require(pending.pending && !pending.priority_changed,
            "stale compatibility cache mistaken for an unsaved edit");
    const auto stamp = fs::last_write_time(a.path / "content" / large);
    Save(a.path / "content" / large, Bytes(5 << 20, 3));
    fs::last_write_time(a.path / "content" / large, stamp);
    Refused([&] { M::Apply(game, b, pending); });
    M::Apply(game, b, M::Scan(game, b));
    M::CheckForLaunch(game, exe);
    fs::last_write_time(a.path / "content" / large, stamp + std::chrono::seconds(20));
    Refused([&] { M::CheckForLaunch(game, exe); });
    // Force Smart to cache the lower priority provider: the first matches the base.
    Save(game / large, Load(b.path / "content" / large));
    M::Apply(game, b, M::Scan(game, b));
    const auto cached = GameMods::Active(game).front() / "content" / large;
    Require(Load(cached) == Load(a.path / "content" / large), "large verified copy");
    const auto cached_stamp = fs::last_write_time(cached);
    Save(cached, Bytes(5 << 20, 7));
    fs::last_write_time(cached, cached_stamp);
    M::CheckForLaunch(game, exe); // unchanged size/time deliberately skips reading the payload
    fs::last_write_time(cached, cached_stamp + std::chrono::seconds(20));
    Refused([&] { M::CheckForLaunch(game, exe); });
    Save(lib / GameMods::PlanName, {1, 2, 3});
    Refused([&] { M::CheckForLaunch(game, exe); });
    M::Apply(game, b, M::Scan(game, b));
    M::CheckForLaunch(game, exe);
}
int main(int argc, char** argv) {
    const auto root = fs::temp_directory_path() /
                      ("bbvr-mod-test-" +
                       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(root))
        return 1;
    int status = 0;
    try {
        for (const auto value : {"0", "off", "False", " NO ", "", "bad"})
            Require(!VR::Ini::FriendsCoopOn(value), "explicit Friends opt-out");
        for (const auto value : {"1", "TRUE", " On ", "yes"})
            Require(VR::Ini::FriendsCoopOn(value), "explicit Friends opt-in");
        Require(VR::Ini::FriendsCoopOn(VR::Ini::ValueOf("", "friends_coop").value_or("1")),
                "missing Friends setting defaults on");
        TestSevenZip(root, fs::absolute(argv[0]));
        TestZip(root, fs::absolute(argv[0]));
        TestCollisionPriority(root / "Collision", fs::absolute(argv[0]));
        TestRows();
        Test(root / "Game", fs::absolute(argv[0]), argc > 1 ? Load(argv[1]) : Fixture());
        std::cout << "Mod compatibility tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        status = 1;
    }
    fs::remove_all(root);
    return status;
}
