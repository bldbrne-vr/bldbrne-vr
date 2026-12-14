// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <iterator>
#include <random>
#include <string>

// A co-op password made for you (the launcher's "Make one", the in-game keyboard's): four words of
// 128 and four digits, easy to read to a friend ("raven chapel salt moth 4821"): 2^28 x 9000,
// about 2.4 x 10^12 (three of 64 were about 2^31, which one graphics card could try in hours
// against the notes on the public relays: re-review 12-12). Header-only: the launcher and the
// emulator share it.
namespace Libraries::Np::Friends {

inline std::string MakePassword() {
    static constexpr const char* Words[] = {
        "ash",    "bell",   "blood",  "bone",   "candle", "cinder", "coffin", "crow",
        "dusk",   "ember",  "fang",   "fog",    "grave",  "hollow", "hound",  "iron",
        "lamp",   "moon",   "moth",   "oak",    "pale",   "raven",  "rust",   "salt",
        "scythe", "shroud", "silver", "smoke",  "spire",  "stone",  "thorn",  "tomb",
        "vial",   "wolf",   "wick",   "wisp",   "willow", "chapel", "cellar", "gutter",
        "lane",   "bridge", "clock",  "chain",  "cloak",  "cask",   "torch",  "ladder",
        "gate",   "well",   "crypt",  "altar",  "lantern","hymn",   "ghoul",  "mist",
        "night",  "harbor", "tower",  "beacon", "sabre",  "rope",   "veil",   "ink",
        "abbey",  "anvil",  "ashen",  "barrow", "beast",  "bramble","brine",  "briar",
        "carriage","chalice","choir", "cleric", "cobble", "copper", "dagger", "dirge",
        "dreg",   "eclipse","effigy", "elder",  "fable",  "feral",  "flint",  "gaol",
        "gargoyle","gilded","gloom",  "hearse", "hemlock","hunter", "icon",   "ivory",
        "keeper", "kettle", "lancet", "larder", "lichen", "loft",   "lunar",  "marrow",
        "mire",   "nave",   "oath",   "omen",   "pewter", "pyre",   "quill",  "relic",
        "rook",   "rosary", "sable",  "saw",    "sepia",  "sexton", "steeple","tallow",
        "tithe",  "vesper", "vigil",  "wake",   "warden", "wraith", "yew",    "zealot"};
    std::random_device rd;
    std::uniform_int_distribution<size_t> word(0, std::size(Words) - 1);
    std::uniform_int_distribution<int> digits(1000, 9999);
    return std::string(Words[word(rd)]) + " " + Words[word(rd)] + " " + Words[word(rd)] + " " +
           Words[word(rd)] + " " + std::to_string(digits(rd));
}

} // namespace Libraries::Np::Friends
