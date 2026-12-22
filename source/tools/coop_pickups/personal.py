# SPDX-License-Identifier: GPL-2.0-or-later
"""Generate the personal treasure lookup from MSB placements and real ItemLot flags."""
import argparse
from collections import defaultdict
from pathlib import Path
from struct import unpack_from

from generate import HEADER, dcx, param, placements

OUTPUT = HEADER.with_name("coop_personal_catalog.h")

# Some quest items are ordinary consumables in EquipParamGoods. Never
# authorize a guest copy just because the game does not classify it as a key.
HOST_ONLY_GOODS = {4001, 4306, 4320, 4321, 4322, 4323}  # pendant, brooch, cords


def verify_boss_rows(root):
    """Check native reward identity, including exclusions. This never authorizes a grant."""
    archive = dcx(root / "param/gameparam/gameparam.parambnd.dcx")
    lots = dict(param(archive, "ItemLotParam", b"ITEMLOT_PARAM_ST", 148, 9720))
    goods = dict(param(archive, "EquipParamGoods", b"EQUIP_PARAM_GOODS_ST", 108, 296))
    for event, lot, item in [(12101800, 15000, 4113), (12301700, 50800000, 4118),
                             (12301800, 80000000, 6109), (12401800, 50000001, 4001),
                             (12411700, 50000010, 4114), (12411800, 31000, 4000),
                             (13501850, 3501850, 4020)]:
        area, block = event // 100000 % 100, event // 10000 % 10
        data = dcx(root / "event" / f"m{area:02}_{block:02}_00_00.emevd.dcx")
        n, events, _, instructions, *rest = unpack_from("<16Q", data, 16)
        ops = []
        for i in range(n):
            number, count, offset = unpack_from("<3Q", data, events + 48*i)
            if number != event:
                continue
            for j in range(count):
                bank, op, size, start = unpack_from("<IIQQ", data, instructions + offset + 32*j)
                if bank == 2003 and op in (4, 12) and size >= 4:
                    ops.append((op, unpack_from("<i", data, rest[9] + start)[0]))
        row, params = lots[lot], goods[item]
        outcomes = [(unpack_from("<i", row, 4*i)[0], unpack_from("<i", row, 32+4*i)[0],
                     row[138+i]) for i, weight in enumerate(unpack_from("<8H", row, 64)) if weight]
        # The pendant and chalice aren't classified as keys by the game.
        expected = {4001: (0, 1, 1), 6109: (6, 1, 99)}.get(item, (1, 1, 0))
        limits = (params[58], unpack_from("<h", params, 54)[0], unpack_from("<h", params, 72)[0])
        if (not any(op == 12 for op, _ in ops) or (4, lot) not in ops
                or outcomes != [(item, 4, 1)] or lot + 1 in lots or limits != expected):
            raise ValueError(f"Unverified boss reward {event}: {ops}, {outcomes}")


def collect(root):
    locations = defaultdict(set)
    for path in (root / "map/MapStudio").rglob("*.msb.dcx"):
        area, block, _, _ = map(int, path.name[1:12].split("_"))
        if area == 29 or block > 9:
            continue
        for lot, _ in placements(dcx(path)):
            locations[lot].add(area * 10 + block)
    archive = dcx(root / "param/gameparam/gameparam.parambnd.dcx")
    records = param(archive, "ItemLotParam", b"ITEMLOT_PARAM_ST", 148, 9720)
    result = {}
    for lot, row in records:
        flag = unpack_from("<i", row, 128)[0]
        if not locations.get(lot) or not 52_100_000 <= flag < 53_700_000:
            continue
        if lot in result or any(row[96:128]) or not row[138] or row[64] != 100:
            raise ValueError(f"Unexpected treasure lot {lot}")
        result[lot] = flag
    if len(result) != 654:
        raise ValueError(f"Expected 654 placed lots, got {len(result)}")
    return sorted(result.items())


def rewards(root):
    """Only deterministic rows with the same pickup bit can share a guest roll."""
    archive = dcx(root / "param/gameparam/gameparam.parambnd.dcx")
    records = param(archive, "ItemLotParam", b"ITEMLOT_PARAM_ST", 148, 9720)
    lots = dict(records)
    goods = dict(param(archive, "EquipParamGoods", b"EQUIP_PARAM_GOODS_ST", 108, 296))
    for lot, flag in collect(root):
        items = []
        current = lot
        while current in lots:
            row = lots[current]
            item, kind = unpack_from("<i28xi", row)
            if (kind not in (0, 1, 4, 8) or not 0 < item < 0x0fffffff
                    or any(row[4:32]) or any(row[36:64]) or row[64] != 100 or any(row[65:128])
                    or unpack_from("<iiB", row, 128) != (flag, -1, 0)
                    or not row[138] or any(row[139:146]) or (kind != 4 and row[138] != 1)):
                raise ValueError(f"Unreviewed outcome in treasure lot {current}")
            # The summoned key section is temporary. Refuse keys, missing goods
            # rows and mixed sets before even asking the game to build a reward.
            if kind == 4 and (item not in goods or item in HOST_ONLY_GOODS or goods[item][58] == 1):
                break
            items.append((kind << 28) | item)
            current += 1
        else:
            if len(items) > 1 and any(item >> 28 != 1 for item in items):
                continue
            if not 1 <= len(items) <= 6 or len(items) != len(set(items)):
                raise ValueError(f"Invalid treasure set {lot}")
            single = kind == 4 and unpack_from("<h", goods[item], 54)[0] == 1
            yield lot, flag, lots[lot][138], items, single


def render(rows):
    lines = ["// SPDX-License-Identifier: GPL-2.0-or-later",
             "// Generated by tools/coop_pickups/personal.py. Do not infer flags from lot IDs.",
             "#pragma once", "", "namespace VR::CoopPickup::Personal {",
             "struct Placement { u32 lot, flag; s32 quantity; std::array<u32, 6> items; };",
             "inline constexpr Placement Placements[] = {"]
    singles = set()
    for lot, flag, quantity, items, single in rows:
        if single:
            singles.add(items[0])
        payload = ", ".join(f"0x{i:08x}" for i in items)
        lines.append(f"    {{{lot}, {flag}, {quantity}, {{{payload}}}}},")
    lines.extend(["};", "inline constexpr u32 SingleGoods[] = {"])
    lines.extend(f"    0x{item:08x}," for item in sorted(singles))
    return "\n".join(lines + ["};", "} // namespace VR::CoopPickup::Personal", ""])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    verify_boss_rows(args.root)
    generated = render(rewards(args.root))
    if args.check:
        if OUTPUT.read_text() != generated:
            raise SystemExit("Personal treasure lookup differs from local game data")
    else:
        OUTPUT.write_text(generated)
