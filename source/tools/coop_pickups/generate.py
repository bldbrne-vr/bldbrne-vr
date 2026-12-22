# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: GPL-2.0-or-later
"""Audit fixed overworld supplies in an extracted Bloodborne CUSA03173 v1.09 dvdroot_ps4.

Run python tools/coop_pickups/generate.py PATH_TO_DVDROOT_PS4 [--check].
Reads gameparam.parambnd.dcx, all MapStudio MSBs and all EMEVD scripts. No network,
emulator, save data or third-party Python packages are used.
"""
import argparse
from collections import Counter, defaultdict
from pathlib import Path
import math
import re
from struct import iter_unpack, unpack_from
import zlib

HEADER = Path(__file__).resolve().parents[2] / "src/core/vr/coop_pickup_catalog.h"
# Only reviewed consumables and the three common stackable Blood Stone grades.
# Explicitly omit vials, bullets (variable caps), Blood Rocks and ritual materials.
GOODS = {
    1100, 1101, 1110, 1120, 1200, 1201, 1210, 1220, 1230, 1240, 1260, 1270,
    1300, 1320, 1330, 1400, 1410, 1500, 1501, *range(1510, 1520), 1590, 2030,
    2090, 3000, 3010, 3020,
}
MAPS = {220, 230, 240, 241, 242, 250, 260, 270, 280, 320, 340, 350, 360}


def dcx(path):
    data = path.read_bytes()
    if data[:4] != b"DCX\0" or data[40:44] != b"DFLT":
        raise ValueError(f"Unsupported DCX: {path}")
    return zlib.decompress(data[data.index(b"DCA\0") + 8:])


def wide(data, offset):
    end = offset
    while end < len(data) and data[end:end + 2] != b"\0\0":
        end += 2
    if end >= len(data):
        raise ValueError("Unterminated name")
    return data[offset:end].decode("utf-16-le")


def param(archive, name, signature, stride, count_expected):
    if archive[:4] != b"BND4":
        raise ValueError("Expected a BND4 game parameter archive")
    count, step = unpack_from("<I16xQ", archive, 12)
    for i in range(count):
        size, offset, label = unpack_from("<Q8xI4xI", archive, 72 + i * step)
        if wide(archive, label).replace("\\", "/").split("/")[-1] != name + ".param":
            continue
        data = memoryview(archive)[offset:offset + size]
        count_rows = unpack_from("<H", data, 10)[0]
        if count_rows != count_expected or bytes(data[12:44]).rstrip(b"\0") != signature:
            raise ValueError(f"Unexpected {name} definition")
        rows = []
        for j in range(count_rows):
            key, pos = unpack_from("<i4xQ", data, 64 + j * 24)
            if pos + stride > size:
                raise ValueError(f"Unexpected {name} layout")
            rows.append((key, data[pos:pos + stride]))
        return rows
    raise ValueError(f"Missing {name}")


def placements(data):
    """Keep *all* lot references, including invalid placements, for alias rejection."""
    tables = {}
    base = 16
    while base:
        count, name = unpack_from("<IQ", data, base + 4)
        offsets = unpack_from(f"<{count}Q", data, base + 16)
        tables[wide(data, name)] = offsets[:-1]
        base = offsets[-1]
    parts = tables["PARTS_PARAM_ST"]
    entries = []
    for event in tables["EVENT_PARAM_ST"]:
        if unpack_from("<i", data, event + 12)[0] != 4:  # Treasure
            continue
        common, specific = unpack_from("<QQ", data, event + 24)
        attached, region, entity, options = unpack_from("<4i", data, event + common)
        fields = unpack_from("<20i", data, event + specific)
        slot, lot = fields[2], fields[4]
        # One lot on an unhidden, unflagged object. Reject chests, additional lots,
        # event entities and attachments other than map pieces or collision.
        # The four common event bytes must all be 0 or all be 1.
        valid = (fields == (0, 0, slot, 0, lot) + (-1,) * 11 + (0, -1, -1, 0)
                 and (region, entity) == (-1, -1) and options in (0, 0x01010101)
                 and 0 <= slot < len(parts)
                 and (attached == -1 or (0 <= attached < len(parts)
                      and unpack_from("<i", data, parts[attached] + 20)[0] in (0, 5))))
        placement = None
        if valid:
            obj = parts[slot]
            name = wide(data, obj + unpack_from("<Q", data, obj + 8)[0])
            xyz = unpack_from("<3f", data, obj + 40)
            attrs = unpack_from("<Q", data, obj + 176)[0]
            if (unpack_from("<i", data, obj + 20)[0] == 1
                    and unpack_from("<i", data, obj + attrs)[0] == -1
                    and re.fullmatch(r"o0006(?:1[0-3]|3[0-5])_[0-9]{4}", name)
                    and all(math.isfinite(v) for v in xyz)):
                anchor = None
                if attached >= 0:
                    part = parts[attached]
                    anchor = wide(data, part + unpack_from("<Q", data, part + 8)[0])
                placement = name, xyz, anchor, options
        entries.append((slot, fields[4:16], placement))
    counts = Counter(slot for slot, _, _ in entries)
    for slot, values, placement in entries:
        for value in values:
            if value > 0:
                yield value, placement if counts[slot] == 1 else None


def supply(row, goods, flag):
    item = unpack_from("<i", row)[0]
    quantity = row[138]
    # One goods slot, 100 base points, no other outcomes, cumulative awards
    # or slot flags. Exactly one fixed get-item flag on the complete lot.
    if (item not in GOODS or any(row[4:32]) or unpack_from("<8i", row, 32) != (4,) + (0,) * 7
            or row[64] != 100 or any(row[65:128]) or unpack_from("<iiB", row, 128) != (flag, -1, 0)
            or any(row[139:146]) or bytes(row[146:148]) != b"\xff\0"):
        return None
    g = goods[item]
    trophy, sequence, cap = unpack_from("<3h", g, 50)
    if (not 0 < quantity <= cap <= 99 or cap <= 1 or (trophy, sequence) != (-1, -1)
            or g[58] != (2 if item >= 3000 else 0) or not g[68] & 0x80
            or g[69] & 4 or g[70] & 0xc0  # unique, bullet or HP-cure limit
            or any(unpack_from("<i", g, offset)[0] != -1 for offset in (24, 100))):
        return None
    return item, quantity, cap


def collect(root):
    archive = dcx(root / "param/gameparam/gameparam.parambnd.dcx")
    lot_rows = param(archive, "ItemLotParam", b"ITEMLOT_PARAM_ST", 148, 9720)
    lots = dict(lot_rows)
    lot_counts = Counter(k for k, _ in lot_rows)
    goods_rows = param(archive, "EquipParamGoods", b"EQUIP_PARAM_GOODS_ST", 108, 296)
    goods = dict(goods_rows)
    if len(goods) != len(goods_rows) or not GOODS.issubset(goods):
        raise ValueError("Missing or duplicate goods definitions")
    # All six NPC item lots and the additional humanity lot are direct aliases.
    npcs = param(archive, "NpcParam", b"NPC_PARAM_ST", 388, 6064)
    drops = {lot for _, npc in npcs for lot in unpack_from("<7i", npc, 44)}
    # Count every row, including duplicate IDs outside the overworld range.
    flags = Counter(f for _, r in lot_rows for f in unpack_from("<10i", r, 96) if f > 0)
    maps = sorted((root / "map/MapStudio").rglob("*.msb.dcx"))
    events = sorted((root / "event").rglob("*.emevd.dcx"))
    if (len(maps), len(events)) != (2709, 2668):
        raise ValueError("Need the complete CUSA03173 v1.09 maps and events, including dungeons")
    variants = defaultdict(set)
    uses = defaultdict(list)
    for path in maps:
        area, block, _, _ = map(int, path.name[1:12].split("_"))
        # Keep area and block separate: e.g. dungeon m29_50 is not m34_00.
        variants[area, block].add(path)
        for lot, placement in placements(dcx(path)):
            if lot // 10000 in MAPS:
                uses[lot].append((path, placement))
    # Literal event arguments are little-endian 32-bit words. Check the common
    # scripts and other areas too, not just the map containing each treasure.
    watched = set(uses) | {50_000_000 + lot for lot in uses}
    scripted = set()
    for path in events:
        data = dcx(path)
        if data[:4] != b"EVD\0":
            raise ValueError(f"Unexpected event script: {path}")
        scripted.update(v for v, in iter_unpack("<I", data[:len(data) // 4 * 4]) if v in watched)
    result = {}
    for lot, refs in sorted(uses.items()):
        group, flag = lot // 10000, 50_000_000 + lot
        if (lot_counts[lot] != 1 or lot in drops or lot % 10
                or any(lot + i in lots for i in (-1, *range(1, 10)))
                or flags[flag] != 1 or lot in scripted or flag in scripted):
            continue
        expected = variants[divmod(group, 10)]
        placement = refs[0][1]
        if (not placement or len(refs) != len(expected)
                or {path for path, _ in refs} != expected
                or any(p != placement for _, p in refs)):
            continue
        item = supply(lots[lot], goods, flag)
        if item:
            result[lot] = (*item, *placement[:2])
    return result


def render(rows):
    lines = [
        "// SPDX-FileCopyrightText: 2026 BB-VR contributors",
        "// SPDX-License-Identifier: GPL-2.0-or-later",
        "#pragma once", "", "#include <array>", "", "namespace VR::CoopPickup {", "",
        "// Generated by tools/coop_pickups/generate.py from CUSA03173 v1.09.",
        "// Included after Treasure in coop_pickup.h. Sorted by lot for Find().",
        f"inline constexpr std::array<Treasure, {len(rows)}> Catalog{{{{",
    ]
    previous = None
    for lot, (item, quantity, cap, obj, xyz) in rows.items():
        area, block = divmod(lot // 10000, 10)
        if previous != (area, block):
            lines.append(f"    // m{area:02}_{block:02}")
            previous = area, block
        pos = ", ".join(f"{v:.2f}f" for v in xyz)
        lines.append(f"    {{{lot}, {item}, {quantity}, {cap}, {{{pos}}}, "
                     f"0x{area:02x}{block:02x}0000u}}, // {obj}")
    return "\n".join([*lines, "}};", "", "} // namespace VR::CoopPickup", ""])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dvdroot", type=Path)
    parser.add_argument("--check", action="store_true", help="verify without writing")
    args = parser.parse_args()
    rows = collect(args.dvdroot)
    print(len(rows), "lots by area/block:", sorted(Counter(k // 10000 for k in rows).items()))
    if not {2410160, 2410440}.issubset(rows):
        raise SystemExit("Reference Central Yharnam pickups missing")
    output = render(rows)
    if args.check:
        if HEADER.read_text(encoding="ascii") != output:
            raise SystemExit("Pickup catalog differs")
    else:
        HEADER.write_bytes(output.encode("ascii"))
