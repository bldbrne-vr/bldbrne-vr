// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include "core/vr/bloodborne_kos_lights.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <cmrc/cmrc.hpp>
#include <miniz.h>

#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/emulator_settings.h"
#include "core/file_sys/file_override.h"
#include "core/file_sys/fs.h"
#include "core/libraries/np/friends/community_glyphs.h"
#include "core/vr/beast_breath.h"
#include "core/vr/bloodborne_cold_one.h"
#include "core/vr/bloodborne_held.h"
#include "core/vr/cold_one.h"
#include "core/vr/chikage_wave_data.h"
#include "core/vr/flame_spray.h"
#include "core/vr/vr_session.h"
#include "core/vr/kos_lights_data.h"
#include "core/vr/kos_lights_icon.h"
#include "core/vr/tonitrus_charge.h"
#include "core/vr/tpf_patch.h"

// Kos Lights and the Great Cold One (core/vr/cold_one.h, goods 9001: the same kind of row, with
// the Sedative's bottle for its menu icon) in the game's parameter archive and item texts, before
// the game opens them (an eboot-loaded hook); in the same archive, the Tonitrus' idle crackle blanked
// (core/vr/tonitrus_charge.h). A -mods copy of the archive hid the item that
// an earlier patch of the files added (2026-11-04: "no goods 9000 in the game"); built here
// from whichever file the game loads, it never can. Nothing is written to disk. The reads and
// checks take a few ms at boot; the packing runs on the file override's worker, which an early
// open waits for.
CMRC_DECLARE(res);

namespace VR::Bloodborne {
namespace {

using namespace VR::KosLights;
using Bytes = std::vector<u8>;

constexpr const char* ParamPath = "/app0/dvdroot_ps4/param/gameparam/gameparam.parambnd.dcx";
constexpr const char* Tag = "Kos Lights";

std::optional<Bytes> Unpack(const Bytes& file, VR::TpfPatch::Dcx& dcx) {
    const auto parsed = VR::TpfPatch::ParseDcx(file);
    if (!parsed) {
        return std::nullopt;
    }
    dcx = *parsed;
    Bytes out(dcx.unpacked);
    mz_ulong length = dcx.unpacked;
    if (mz_uncompress(out.data(), &length, file.data() + dcx.stream, dcx.packed) != MZ_OK ||
        length != dcx.unpacked) {
        return std::nullopt;
    }
    return out;
}

// The original DCX header around a new stream (empty when packing fails: the game's own file).
Bytes Pack(const Bytes& original, const VR::TpfPatch::Dcx& dcx, const Bytes& data) {
    mz_ulong packed = mz_compressBound(static_cast<mz_ulong>(data.size()));
    Bytes stream(packed);
    if (mz_compress2(stream.data(), &packed, data.data(), static_cast<mz_ulong>(data.size()), 6) !=
        MZ_OK) {
        return {};
    }
    stream.resize(packed);
    return VR::TpfPatch::RebuildDcx(original, dcx, stream, static_cast<u32>(data.size()));
}

void Serve(const char* path, Bytes original, VR::TpfPatch::Dcx dcx, Bytes data,
           bool echo_added = false, bool flames = false) {
    Core::FileSys::SetFileOverrideDeferred(
        path,
        [original = std::move(original), dcx, data = std::move(data), echo_added, flames]() {
            Bytes packed;
            try {
                packed = Pack(original, dcx, data);
            } catch (...) {
                if (flames) {
                    VR::FlameSpray::row_pack.Finish(false);
                }
                throw;
            }
            if (flames) {
                VR::FlameSpray::row_pack.Finish(!packed.empty());
            }
            if (echo_added && !packed.empty()) {
                Libraries::Np::Friends::Glyphs::echo_chalice_ready.store(true, std::memory_order_relaxed);
            }
            return packed;
        },
        Tag);
}

// Our goods rows (Kos Lights, then the Great Cold One), each unless the archive has it, into
// `bnd`. Returns for each why it was left as it is ("" when added).
std::array<std::string, 2> AddGoodsRows(Bytes& bnd, bool& echo_added) {
    std::array<std::string, 2> why;
    const auto entry = FindBnd4Named(bnd, u"EquipParamGoods.param");
    if (!entry) {
        why.fill("no EquipParamGoods.param in it");
        return why;
    }
    const auto original = EntryData(bnd, *entry);
    Bytes param(original.begin(), original.end());
    const auto grails = FindBnd4Named(bnd, u"HolygrailExParam.param");
    const bool echo_config = grails && HasEchoConfig(EntryData(bnd, *grails));
    bool changed = false;
    // `icon_from`: a goods row whose menu icon it takes (none: -1), else `icon`.
    const auto add = [&param, &changed, echo_config](s32 goods, s32 icon_from, s32 icon) -> std::string {
        std::string w;
        const auto rows = ParamRows(param, w);
        if (!rows) {
            return w;
        }
        // Check the original table once, before our own appended rows.
        if (goods == Goods) {
            const bool separate = SeparateGoodsRows(param, *rows);
            for (const auto& row : *rows) {
                if (row.id < 6100 || row.id >= 6900 || (row.id == 6809 && !echo_config)) {
                    continue;
                }
                const auto data = separate ? std::span<const u8>(param).subspan(row.data, RowSize)
                                           : CheckedRow(param, *rows, row.id, RowSize);
                if (IsChalice(data)) {
                    Libraries::Np::Friends::Glyphs::RegisterGoods(row.id);
                }
            }
        }
        if (HasRow(*rows, goods)) {
            return fmt::format("it has goods {} already (the patch is installed, or a mod's own "
                               "item)",
                               goods);
        }
        if (icon_from >= 0) {
            icon = IconOfRow(param, *rows, icon_from).value_or(icon);
        }
        const auto row = GoodsRow(param, *rows, icon, w);
        if (!row) {
            return w;
        }
        auto added = AppendRow(param, goods, *row, w);
        if (!added) {
            return w;
        }
        param = std::move(*added);
        changed = true;
        return {};
    };
    why[0] = add(Goods, -1, Icon);
    why[1] = add(VR::ColdOne::Goods, VR::ColdOne::IconFrom, VR::ColdOne::FallbackIcon);
    // The Great Cold One's eye: its picture is the menu icon of the game's own eyeball.
    {
        std::string w;
        if (const auto rows = ParamRows(param, w)) {
            if (const auto icon = IconOfRow(param, *rows, VR::ColdOne::EyeIconFrom)) {
                VR::ColdOne::World().eye_icon = static_cast<s32>(*icon);
            }
            // A saved altar can outlive the catalog setting or a co-op session.
            // Supply its missing item on every boot, even offline and in flat mode.
            echo_added = echo_config && AddEchoChalice(param, *rows);
            changed |= echo_added;
        }
    }
    if (changed) {
        auto rebuilt = ReplaceBnd4(bnd, *entry, param);
        if (!rebuilt) {
            echo_added = false;
            for (auto& w : why) {
                if (w.empty()) {
                    w = "the archive would pass 4 GB";
                }
            }
            return why;
        }
        bnd = std::move(*rebuilt);
    }
    return why;
}

// The Tonitrus' idle crackle (core/vr/tonitrus_charge.h): SpEffectVfxParam row 33's effect
// (midstSfxId, the row's first field) blanked in place, only where it is the game's own 7211, and
// only in VR with the effect sites matched: there every update ends the charge's own crackle with
// the charge (bloodborne_held.cpp), which nothing else would. Returns why it was left as it is (""
// when blanked).
std::string BlankIdleCrackle(Bytes& bnd) {
    namespace T = VR::TonitrusCharge;
    if (!TonitrusEffectsReady()) {
        return "kept (no VR, or the effect sites did not match)";
    }
    if (const char* keep = std::getenv("VR_TONITRUS_IDLE");
        keep != nullptr && std::atoi(keep) != 0) {
        return "kept (VR_TONITRUS_IDLE)";
    }
    const auto entry = FindBnd4Named(bnd, u"SpEffectVfxParam.param");
    if (!entry) {
        return "no SpEffectVfxParam.param in it";
    }
    const auto param = EntryData(bnd, *entry);
    std::string why;
    const auto rows = ParamRows(param, why);
    if (!rows) {
        return why;
    }
    for (const auto& r : *rows) {
        if (r.id != T::IdleCrackleVfxRow) {
            continue;
        }
        s32 ffx{};
        if (!ReadAt(param, r.data, ffx)) {
            return "its row 33 is out of range";
        }
        if (ffx != T::IdleCrackleFfx) {
            return fmt::format("its row 33 plays {}, not {}", ffx, T::IdleCrackleFfx);
        }
        constexpr s32 none = -1;
        std::memcpy(bnd.data() + entry->offset + r.data, &none, sizeof(none));
        return {};
    }
    return "no row 33";
}

// The game's parameter archive with our edits, served from memory when one applied (both go into
// the one archive the game opens). Returns what was done, for the log.
std::string PrepareParams(Core::FileSys::MntPoints& mnt) {
    VR::Chikage::wave_rows_ready.store(false, std::memory_order_release);
    auto file = mnt.ReadFile(ParamPath);
    if (!file) {
        return "not readable";
    }
    VR::TpfPatch::Dcx dcx{};
    auto bnd = Unpack(*file, dcx);
    if (!bnd) {
        return "not a DCX that unpacks";
    }
    bool echo_added = false;
    const auto goods = AddGoodsRows(*bnd, echo_added);
    const std::string crackle = BlankIdleCrackle(*bnd);
    const bool wave = VR::IsEnabled() && VR::Chikage::AddWaveRows(*bnd);
    VR::Chikage::wave_rows_ready.store(wave, std::memory_order_release);
    // The Flamesprayer's flames (core/vr/flame_spray.h), VR or not.
    const bool flames = VR::FlameSpray::AddLookRows(*bnd);
    if (flames) {
        VR::FlameSpray::row_pack.Begin();
    }
    if (echo_added || wave || flames || goods[0].empty() || goods[1].empty() || crackle.empty()) {
        Serve(ParamPath, std::move(*file), dcx, std::move(*bnd), echo_added, flames);
    }
    const auto row = [](const std::string& why) {
        return why.empty() ? std::string{"served"} : "left as it is (" + why + ")";
    };
    return fmt::format("the goods row {}; the Great Cold One's row {}; the Tonitrus' idle crackle {}; Chikage wave rows {}; the Flamesprayer's flames {}",
                       row(goods[0]), row(goods[1]),
                       crackle.empty() ? "hidden" : "left as it is (" + crackle + ")",
                       wave ? "served" : "skipped", flames ? "served" : "skipped");
}

// The beasthood's ringing silenced in the game's sound table (core/vr/beast_breath.h), only where
// our own sound takes its place: with the effect sites matched, as the idle crackle above.
// Returns why it was left as it is ("" when silenced).
std::string SilenceBeasthood(Core::FileSys::MntPoints& mnt) {
    static constexpr const char* Table = "/app0/dvdroot_ps4/sound/sprj_main.fev";
    if (!TonitrusEffectsReady()) {
        return "kept (no VR, or the effect sites did not match)";
    }
    if (const char* keep = std::getenv("VR_BEAST_RINGING"); keep != nullptr && std::atoi(keep) != 0) {
        return "kept (VR_BEAST_RINGING)"; // (tests)
    }
    auto file = mnt.ReadFile(Table);
    if (!file) {
        return "the sound table is not readable";
    }
    if (!VR::BeastBreath::Silence(*file)) {
        return "not in the sound table";
    }
    Core::FileSys::SetFileOverride(Table, std::move(*file), "VR beast breath");
    return {};
}

// The texts, unless they have them (any missing one is added; the rest kept).
std::string PrepareTexts(Core::FileSys::MntPoints& mnt, const std::string& path) {
    auto file = mnt.ReadFile(path);
    if (!file) {
        return "not readable";
    }
    VR::TpfPatch::Dcx dcx{};
    const auto unpacked = Unpack(*file, dcx);
    if (!unpacked) {
        return "not a DCX that unpacks";
    }
    Bytes bnd = std::move(*unpacked);
    namespace Beer = VR::ColdOne;
    // Each text list with Kos Lights' line and the Great Cold One's.
    struct List {
        s32 id;
        std::u16string_view kos, beer;
    };
    int added = 0;
    for (const List& list : {List{NamesFmg, Name, Beer::Name}, List{InfosFmg, Info, Beer::Info},
                             List{CaptionsFmg, Caption, Beer::Caption}}) {
        const s32 id = list.id;
        const auto entry = FindBnd4(bnd, id);
        if (!entry) {
            return "no FMG " + std::to_string(id) + " in it";
        }
        auto texts = ParseFmg(EntryData(bnd, *entry));
        if (!texts) {
            return "FMG " + std::to_string(id) + " not understood";
        }
        bool changed = false;
        for (const auto& [goods, text] :
             {std::pair{Goods, list.kos}, std::pair{Beer::Goods, list.beer}}) {
            if (!texts->contains(goods)) {
                (*texts)[goods] = std::u16string{text};
                changed = true;
            }
        }
        if (!changed) {
            continue;
        }
        auto replaced = ReplaceBnd4(bnd, *entry, PackFmg(*texts));
        if (!replaced) {
            return "the archive would pass 4 GB";
        }
        bnd = std::move(*replaced);
        ++added;
    }
    if (added == 0) {
        return "it has the texts already";
    }
    Serve(path.c_str(), std::move(*file), dcx, std::move(bnd));
    return {};
}

// Our own art as icon file `icon` (only our code reads it: the game's menus show the game's
// icons), in the player's own Monocular icon file: Kos Lights' packet (9000) for its VR card, the
// Great Cold One's label (9001) for its bottle and its card. `packed`: the art, zlib-packed.
std::string PrepareCardIcon(Core::FileSys::MntPoints& mnt, s32 icon, std::span<const u8> packed,
                            std::size_t unpacked) {
    static constexpr const char* Template = "/app0/dvdroot_ps4/menu/menu_knowledge_00012.tpf.dcx";
    const std::string path = fmt::format("/app0/dvdroot_ps4/menu/menu_knowledge_{:05}.tpf.dcx", icon);
    auto file = mnt.ReadFile(Template);
    if (!file) {
        return "no icon template (menu_knowledge_00012) to build it from";
    }
    VR::TpfPatch::Dcx dcx{};
    auto tpf = Unpack(*file, dcx);
    if (!tpf) {
        return "the template is not a DCX that unpacks";
    }
    Bytes payload(unpacked);
    mz_ulong length = static_cast<mz_ulong>(unpacked);
    if (mz_uncompress(payload.data(), &length, packed.data(), static_cast<mz_ulong>(packed.size())) !=
            MZ_OK ||
        length != unpacked) {
        return "our art does not unpack";
    }
    std::string why;
    if (!FillIcon(*tpf, payload, icon, why)) {
        return why;
    }
    Serve(path.c_str(), std::move(*file), dcx, std::move(*tpf));
    return {};
}

// The console language's msg folder, as core/vr/bloodborne_assets.cpp picks it, and the other
// region's folder for the same language: the game picks by its own region (the EU game reads
// enggb with the console set to English, 2026-11-04 mock), so both are served.
const char* RegionTwin(const std::string& folder) {
    return folder == "engus"   ? "enggb"
           : folder == "enggb" ? "engus"
           : folder == "spaes" ? "spaar"
           : folder == "spaar" ? "spaes"
           : folder == "porpt" ? "porbr"
           : folder == "porbr" ? "porpt"
                               : nullptr;
}
const char* LanguageFolder(int language) {
    static constexpr const char* Folders[] = {
        "jpnjp", "engus", "frafr", "spaes", "deude", "itait", "nldnl", "porpt", "rusru", "korkr",
        "zhotw", "zhocn", "finfi", "swese", "dandk", "norno", "polpl", "porbr", "enggb", "turtr",
        "spaar"};
    return language >= 0 && language < static_cast<int>(std::size(Folders)) ? Folders[language]
                                                                            : "engus";
}

} // Anonymous namespace

void KosLightsEbootLoaded() {
    static bool done = false;
    if (done) {
        return;
    }
    done = true;
    const auto started = std::chrono::steady_clock::now();
    auto& mnt = *Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const std::string param = PrepareParams(mnt);
    const std::string ringing = SilenceBeasthood(mnt);
    LOG_INFO(Core, "VR beast breath: the beasthood's ringing {}",
             ringing.empty() ? "silenced, our breathing in its place" : ringing);
    std::string texts;
    // The console language's texts and its other region's.
    std::vector<std::string> folders{LanguageFolder(EmulatorSettings.GetConsoleLanguage())};
    if (const char* twin = RegionTwin(folders.front())) {
        folders.emplace_back(twin);
    }
    for (const auto& folder : folders) {
        const std::string path = "/app0/dvdroot_ps4/msg/" + folder + "/item.msgbnd.dcx";
        const std::string why = PrepareTexts(mnt, path);
        texts += (texts.empty() ? "" : "; ") + folder + ": " + (why.empty() ? "served" : why);
    }
    const std::string card =
        PrepareCardIcon(mnt, VR::Cigarette::CardIcon, IconPacked, IconUnpacked);
    // The Great Cold One's label: its two halves (the emulator's own resources).
    std::string label;
    for (const auto& [icon, file] :
         {std::pair{VR::ColdOne::LabelLeftIcon, VR::ColdOne::LabelLeftFile},
          std::pair{VR::ColdOne::LabelRightIcon, VR::ColdOne::LabelRightFile}}) {
        const auto art = cmrc::res::get_filesystem().open(file);
        const std::string why =
            PrepareCardIcon(mnt, icon, {reinterpret_cast<const u8*>(art.begin()), art.size()},
                            IconPayload);
        if (!why.empty()) {
            label += (label.empty() ? "" : "; ") + why;
        }
    }
    ColdOneEbootLoaded(); // where the Great Cold One hides (its urn's place, from the map file)
    if constexpr (Common::Log::Enabled) {
        LOG_INFO(
            Core,
            "VR Kos Lights: params: {}; texts {}; the card's art {}; the Great Cold One's label "
            "{} ({:.1f} ms at boot; packing on the file override's worker)",
            param, texts, card.empty() ? "served" : "not served (" + card + ")",
            label.empty() ? "served" : "not served (" + label + ")",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
                .count());
    }
}

} // namespace VR::Bloodborne
