// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// Makes the two tables of src/core/vr/sever_parts.h (what each enemy keeps) from the game's own
// models, with the game's own cut: every struck body of every enemy, in its bind pose, in every
// look its NpcParam rows give it. Run by hand after a cut rule changes; nothing in the build uses
// it.
//   sever_parts <dvdroot_ps4/chr> <gameparam.parambnd.dcx> [why]
// Prints the tables; with `why`, a line for each part kept instead. Sources: this file,
// src/core/vr/sever_model.cpp and src/core/vr/sever_mesh.cpp, with zlib.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/vr/sever_enemy.h"
#include "core/vr/sever_model.h"
#include "core/vr/sever_parts.h"
#include "core/vr/sever_policy.h"

using namespace VR::Sever;
namespace fs = std::filesystem;

namespace {
// Left whole by choice (all of them looked at, one by one): no part of them reads as one. Tangles:
// the heaps of bodies that crawl (the user, 2026-12-27: "it's a tangled mess"), a pillar of
// corpses, a plant of arms, the One Reborn, the brain of Mensis; the balls of snakes of the
// Forbidden Woods, whose ragdoll has one body for them all (whichever was struck, the same one
// fell). A hearse, bundles of props, a tree of spikes 17 m high; the snakes too thick or with
// another skeleton's names (c5032: its spine is not in it); heads that lie or stand there alone.
constexpr std::array<std::int32_t, 19> LeftWhole{1150, 1180, 1190, 1250, 1260, 2530, 2531,
                                                 3100, 4021, 4150, 5030, 5032, 5070, 5160,
                                                 5420, 5501, 5502, 5521, 5522};
// ... and what else some keep: the last metre of the Amygdalas' tails, and the bigger one's hands
// (one pair of four is thin enough); wings of which one bone alone may be cut.
constexpr std::array<KeptParts, 3> AlsoKept{
    {{5120, Parts::Tail}, {5140, Parts::Hand | Parts::Tail}, {5500, Parts::Limb}}};
std::vector<std::uint8_t> File(const fs::path& path) {
    std::ifstream f(path, std::ios::binary);
    return {(std::istreambuf_iterator<char>(f)), {}};
}

// The bodies its ragdoll names: what a hit can say.
std::vector<std::string> Bodies(const fs::path& path) {
    std::vector<std::uint8_t> bnd;
    std::vector<std::string> out;
    if (InflateDcx(File(path), bnd) != ModelError::None) {
        return out;
    }
    std::set<std::string> seen;
    std::string cur;
    for (std::size_t i = 0; i <= bnd.size(); ++i) {
        const char c = i < bnd.size() ? static_cast<char>(bnd[i]) : '\0';
        if (c >= 32 && c < 127) {
            cur += c;
            continue;
        }
        if (cur.size() > 8 && cur.rfind("Ragdoll_", 0) == 0 && !cur.ends_with("_autoTerminal") &&
            seen.insert(cur).second) {
            out.push_back(cur);
        }
        cur.clear();
    }
    return out;
}

enum class Can { Absent, Yes, No, TooBig }; // Absent: nothing of the model is there

struct Enemy {
    const Model& model;
    std::vector<BoneRef> bones;
    std::vector<Vec3> joints;
};

Can Try(const Enemy& e, const Site& site, const Chain& chain, std::optional<std::uint32_t> look) {
    std::vector<std::uint8_t> mask(e.bones.size());
    if (!chain.Valid() || !DetachedMask(site, e.bones, chain, mask)) {
        return Can::Absent;
    }
    std::size_t skinned = 0;
    for (const ModelMesh& mesh : e.model.meshes) {
        if (mesh.simulated || !Drawn(mesh, look)) {
            continue;
        }
        for (const Vertex& v : mesh.vertices) {
            float w = 0.0f;
            for (const Influence& i : v.skin) {
                w += i.weight > 0.0f && mask[i.bone] ? i.weight : 0.0f;
            }
            skinned += w >= 0.5f;
        }
    }
    if (skinned < 12) {
        return Can::Absent;
    }
    const Vec3 a = e.joints[static_cast<std::size_t>(chain.cut)];
    const Vec3 b = e.joints[static_cast<std::size_t>(chain.child)];
    const Plane plane =
        CutPlane(a, b, {(a.x + b.x) / 2, (a.y + b.y) / 2, (a.z + b.z) / 2}, site, {});
    if (!plane.ok) {
        return Can::No;
    }
    const std::int32_t root = PieceRoot(site, chain);
    Snapshot s;
    s.detached_bones = mask;
    s.cut.origin = plane.origin;
    s.cut.normal = plane.normal;
    s.cut.bone_from = a;
    s.cut.bone_to = b;
    s.cut.skin_tilt = SkinTiltPerM;
    const std::int32_t body = BodyBone(e.bones, e.joints, mask, root);
    if (body < 0) {
        return Can::No;
    }
    s.cut.body_cap_bone = static_cast<std::uint16_t>(body);
    s.cut.piece_cap_bone = static_cast<std::uint16_t>(chain.child);
    for (std::size_t i = 0; i < e.model.meshes.size(); ++i) {
        const ModelMesh& mesh = e.model.meshes[i];
        if (mesh.simulated || mesh.vertices.empty() || !Drawn(mesh, look) ||
            Classify(mesh.vertices, mask) != Side::Mixed) {
            continue;
        }
        if (s.parts.size() == MaxParts || mesh.vertices.size() > EnemyLimits.input_vertices) {
            return Can::No;
        }
        s.parts.push_back({static_cast<std::uint16_t>(i), ClothMaterial(mesh.material),
                           mesh.vertices, mesh.triangles, CutLayer(mesh.group, mesh.material)});
    }
    if (s.parts.empty()) {
        return Can::No;
    }
    const EnemyCut cut = CutEnemy(s);
    // (A hand of its own shell opens nothing at the wrist: the forearm's cut does.)
    if (!cut || (site.end && cut.loops == 0 && cut.filled == 0)) {
        return Can::No;
    }
    const Vec3 at = e.joints[static_cast<std::size_t>(root)];
    const float thick = WoundThicknessM(cut, SkinThicknessM(s, at, plane.normal));
    const std::uint16_t part = PartOf(site);
    // A hand, a foot: by its thickness alone (a giant loses all of its hands, or none).
    const float long_m = ReachM(e.bones, e.joints, mask, at);
    if (site.limb != Limb::Head && OwnNamed(site, e.bones, chain) && long_m < MinPieceM) {
        return Can::No; // (a crumb)
    }
    const float reach = part == Parts::Hand || part == Parts::Foot ? 0.0f : long_m;
    return TooBig(site.limb, WormLike(e.bones), thick, reach) ? Can::TooBig : Can::Yes;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "sever_parts <chr folder> <gameparam.parambnd.dcx> [why]\n");
        return 1;
    }
    const bool why = argc > 3;
    std::unordered_map<std::int32_t, std::uint32_t> masks;
    if (LoadNpcDispMasks(File(argv[2]), masks) != ModelError::None) {
        std::fprintf(stderr, "NpcParam not read\n");
        return 1;
    }
    constexpr std::array<const char*, 10> Names{"head", "half", "arm",  "forearm", "hand",
                                                "leg",  "shin", "foot", "tail",    "limb"};
    std::vector<fs::path> files;
    for (const auto& f : fs::directory_iterator(argv[1])) {
        if (f.path().string().ends_with(".chrbnd.dcx")) {
            files.push_back(f.path());
        }
    }
    std::sort(files.begin(), files.end());
    std::vector<KeptParts> kept_parts;
    std::vector<std::pair<std::int32_t, std::string>> cut_places;
    for (const fs::path& path : files) {
        const std::int32_t chr = std::atoi(path.filename().string().substr(1, 4).c_str());
        Model model;
        if (chr == 0 || Ghost(chr) || KeptWhole(chr) ||
            ReadModel(path, model) != ModelError::None || model.meshes.empty()) {
            continue;
        }
        if (std::find(LeftWhole.begin(), LeftWhole.end(), chr) != LeftWhole.end()) {
            kept_parts.push_back({chr, Parts::Every});
            continue;
        }
        Enemy e{model, {}, {}};
        for (const ModelBone& b : model.bones) {
            e.bones.push_back({b.name, b.parent});
            e.joints.push_back(b.joint);
        }
        std::set<std::uint32_t> looks;
        for (const auto& [row, mask] : masks) {
            if (row / 100 == chr) {
                looks.insert(mask);
            }
        }
        std::vector<std::optional<std::uint32_t>> all(looks.begin(), looks.end());
        if (all.empty()) {
            all.push_back(std::nullopt);
        }
        const std::vector<std::string> bodies = Bodies(path);
        const auto middle = [&](const Chain& c) {
            const Vec3 a = e.joints[static_cast<std::size_t>(c.cut)];
            const Vec3 b = e.joints[static_cast<std::size_t>(c.child)];
            return Vec3{(a.x + b.x) / 2, (a.y + b.y) / 2, (a.z + b.z) / 2};
        };
        const bool worm = WormLike(e.bones);
        // First its own-named bones a blow could cut: which of them give a clean piece.
        struct Place {
            Site site;
            Chain chain;
            bool can{false};
        };
        std::map<std::int32_t, Place> places; // by the bone cut
        for (const std::string& body : bodies) {
            const Site struck = SiteOf(body);
            const Chain chain = struck.limb == Limb::None ? Chain{} : FindChain(struck, e.bones);
            if (!chain.Valid() || !OwnNamed(struck, e.bones, chain)) {
                continue;
            }
            const Site site = Settle(struck, e.bones, chain);
            if (ByContact(struck, e.bones) && worm) {
                for (std::size_t i = 0; i < e.bones.size(); ++i) {
                    const Chain c = NearestChain(struck, e.bones, chain, e.joints, e.joints[i]);
                    if (c.Valid()) {
                        places.try_emplace(c.cut, Place{site, c});
                    }
                }
            } else if (struck.limb == Limb::Tail) {
                for (Chain c = chain;
                     c.Valid() && places.try_emplace(c.cut, Place{site, c}).second;) {
                    c = Detail::ChildOf(e.bones, c.child, 0, true);
                }
            } else {
                places.try_emplace(chain.cut, Place{site, chain});
            }
        }
        for (auto& [bone, place] : places) {
            for (const auto& look : all) {
                place.can = place.can || Try(e, place.site, place.chain, look) == Can::Yes;
            }
        }
        // Then one of them on each limb, tail and neck (sever_parts.h): along its main line, the
        // longest way out from each bone (past the ones between that no body is named for).
        std::map<std::int32_t, std::int32_t> above,
            below;                           // the place a place hangs on; its next one
        std::map<std::int32_t, float> reach; // how far out it goes
        for (const auto& [bone, place] : places) {
            std::vector<std::uint8_t> mask(e.bones.size());
            const std::int32_t at = PieceRoot(place.site, place.chain);
            reach[bone] =
                DetachedMask(place.site, e.bones, place.chain, mask)
                    ? ReachM(e.bones, e.joints, mask, e.joints[static_cast<std::size_t>(at)])
                    : 0.0f;
            std::int32_t up = e.bones[static_cast<std::size_t>(bone)].parent;
            for (std::size_t steps = 0; up >= 0 && !places.contains(up) && steps < e.bones.size();
                 ++steps) {
                const ModelBone& b = model.bones[static_cast<std::size_t>(up)];
                up = Detail::Own(b.name) && PartOf(SiteOf(b.name)) == PartOf(place.site) ? b.parent
                                                                                         : -1;
            }
            const auto hung = places.find(up);
            if (hung != places.end() && hung->second.site.limb == place.site.limb) {
                above[bone] = up;
            }
        }
        for (const auto& [bone, up] : above) {
            const auto it = below.try_emplace(up, bone).first;
            if (reach[bone] > reach[it->second]) {
                it->second = bone;
            }
        }
        std::set<std::int32_t> chosen;
        for (const auto& [root, first] : places) {
            const auto next = [&](std::int32_t b) -> std::int32_t {
                const auto it = below.find(b);
                return it == below.end() ? -1 : it->second;
            };
            if (above.contains(root) && first.site.limb != Limb::Head) {
                continue; // (further down it, or a side shoot, a tail's fork)
            }
            if (const auto hung = above.find(root);
                hung != above.end() && next(hung->second) == root) {
                continue;
            }
            // The ones on it that cut clean. One of them: the nearest to the body; a neck's, half
            // way up. (A worm parts wherever it is struck.)
            std::vector<std::int32_t> line;
            std::set<std::int32_t> seen;
            for (std::int32_t b = root; b >= 0 && seen.insert(b).second; b = next(b)) {
                if (places.at(b).can) {
                    line.push_back(b);
                }
            }
            if (worm) {
                chosen.insert(line.begin(), line.end());
            } else if (!line.empty()) {
                chosen.insert(line[first.site.limb == Limb::Head ? line.size() / 2 : 0]);
            }
        }
        const bool listed = chosen.size() < places.size();
        std::vector<std::uint8_t> keeps;
        if (listed) {
            keeps.assign(e.bones.size(), 1);
            for (const std::int32_t b : chosen) {
                keeps[static_cast<std::size_t>(b)] = 0;
            }
        }
        // Then each part, as the game would answer each struck body: by look, what its left and its
        // right (or any of it) can do.
        struct Seen {
            int yes{0}, no{0};
            bool big{false}, own{true};
        };
        std::map<std::int32_t, std::uint16_t> cut_for; // the parts each chosen bone was cut for
        std::map<std::uint16_t, int> refused;          // looks in which a part cannot come off
        std::map<std::uint16_t, int> present;          // looks in which it is there at all
        std::uint16_t named = 0; // parts its ragdoll has and no look shows (c2560's shins)
        bool giant = false;
        for (const auto& look : all) {
            std::map<std::pair<std::uint16_t, int>, Seen> seen; // (part, side)
            const auto answer = [&](const Site& site, Vec3 contact) {
                const Chain found = FindChain(site, e.bones);
                if (!found.Valid()) {
                    return;
                }
                const bool own = OwnNamed(site, e.bones, found);
                const Chain chain = CutChain(site, e.bones, e.joints, contact, keeps);
                const Can can =
                    chain.Valid() ? Try(e, Settle(site, e.bones, chain), chain, look) : Can::No;
                if (can == Can::Absent) {
                    named = static_cast<std::uint16_t>(named | PartOf(site));
                    return;
                }
                if (can == Can::Yes) {
                    cut_for[chain.cut] |= PartOf(site);
                }
                Seen& s = seen[{PartOf(site), own ? 0 : Detail::SideOf(site.limb)}];
                (can == Can::Yes ? s.yes : s.no) += 1;
                s.big |= can == Can::TooBig;
                s.own &= own;
            };
            for (const std::string& body : bodies) {
                const Site struck = SiteOf(body);
                const Chain chain =
                    struck.limb == Limb::None ? Chain{} : FindChain(struck, e.bones);
                if (!chain.Valid()) {
                    continue;
                }
                answer(struck, middle(chain));
                if ((struck.bone == Bone::Forearm || struck.bone == Bone::Calf) && !struck.end &&
                    !OwnNamed(struck, e.bones, chain)) {
                    answer(AtEnd(struck), middle(chain));
                }
            }
            for (std::uint16_t bit = 1; bit < Parts::Every;
                 bit = static_cast<std::uint16_t>(bit << 1)) {
                bool there = false, off = true, giants = false;
                for (const int side : {-1, 0, 1}) {
                    const auto it = seen.find({bit, side});
                    if (it == seen.end()) {
                        continue;
                    }
                    const Seen& s = it->second;
                    // A pair: each of them, or neither. A head, a tail, one of many legs: any.
                    const bool fails = s.yes == 0 || (!s.own && bit >= Parts::Arm && s.no > 0);
                    off = there ? (s.own ? off && fails : off || fails) : fails;
                    there = true;
                    giants |= (bit == Parts::Arm || bit == Parts::Leg) && s.big;
                }
                if (there) {
                    ++present[bit];
                    refused[bit] += off;
                    giant |= giants;
                }
            }
        }
        std::uint16_t parts = 0;
        for (std::uint16_t bit = 1; bit < Parts::Every;
             bit = static_cast<std::uint16_t>(bit << 1)) {
            // In every look it has; or its ragdoll names it and no look shows it.
            if (present[bit] > 0 ? refused[bit] == present[bit] : (named & bit) != 0) {
                parts = static_cast<std::uint16_t>(parts | bit);
            }
        }
        if (giant) {
            parts |= Parts::Giant;
        }
        for (const KeptParts& k : AlsoKept) {
            if (k.chr == chr) {
                parts |= k.parts;
            }
        }
        if (parts != 0) {
            kept_parts.push_back({chr, parts});
        }
        std::string names; // (none of a part it keeps anyway)
        for (const std::int32_t b : chosen) {
            if (((PartOf(places.at(b).site) | cut_for[b]) & ~parts) != 0) {
                names += (names.empty() ? "" : "|") + model.bones[static_cast<std::size_t>(b)].name;
            }
        }
        if (listed && !names.empty()) {
            cut_places.push_back({chr, names});
        }
        if (why && parts != 0) {
            std::string line;
            for (std::size_t i = 0; i < Names.size(); ++i) {
                if (parts & (1u << i)) {
                    line += std::string(" ") + Names[i];
                }
            }
            std::printf("c%04d keeps%s%s\n", chr, giant ? " (a giant)" : "", line.c_str());
        }
    }
    if (why) {
        return 0;
    }
    std::printf("inline constexpr std::array<KeptParts, %zu> KeptPartsTable{{\n",
                kept_parts.size());
    for (std::size_t i = 0; i < kept_parts.size(); ++i) {
        std::printf("%s{%d, 0x%03X},%s", i % 6 == 0 ? "    " : " ", kept_parts[i].chr,
                    static_cast<unsigned>(kept_parts[i].parts),
                    i % 6 == 5 || i + 1 == kept_parts.size() ? "\n" : "");
    }
    std::printf("}};\ninline constexpr std::array<CutPlaces, %zu> CutPlacesTable{{\n",
                cut_places.size());
    for (const auto& [chr, names] : cut_places) {
        std::printf("    {%d,", chr);
        // (Lines of a hundred: string literals one after the other are one.)
        for (std::size_t at = 0; at < names.size();) {
            std::size_t end = names.size();
            if (end - at > 84) {
                end = names.rfind('|', at + 84) + 1;
            }
            std::printf("%s\"%s\"", at == 0 ? " " : "\n           ",
                        names.substr(at, end - at).c_str());
            at = end;
        }
        std::printf("},\n");
    }
    std::printf("}};\n");
    return 0;
}
