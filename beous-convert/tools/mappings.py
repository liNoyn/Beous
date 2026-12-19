"""Generate the embedded protocol table. No network or third-party modules needed."""

from pathlib import Path
import gzip
import hashlib
import json
import struct
import sys

import repairs


def load(path, digest):
    data = Path(path).read_bytes()
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"unexpected data revision: {path}")
    return data


def string(text):
    b = text.encode()
    return struct.pack("<H", len(b)) + b


def network_id(name, states):
    # FNV-1a over the little-endian named compound without the version field.
    b = bytearray(
        b"\x0a\0\0\x08" + string("name") + string(name) + b"\x0a" + string("states")
    )
    for key, prop in sorted(states.items()):
        kind, value = prop["type"], prop["value"]
        b.append({"byte": 1, "int": 3, "string": 8}[kind])
        b.extend(string(key))
        b.extend(
            string(value)
            if kind == "string"
            else struct.pack("<i" if kind == "int" else "b", value)
        )
    h = 2166136261
    for byte in b + b"\0\0":
        h = ((h ^ byte) * 16777619) & 0xFFFFFFFF
    return h


def key(name, props):
    return name, tuple(sorted(props.items()))


def is_chest(name):
    return name.endswith("chest") and name != "minecraft:ender_chest"


def redstone(rows):
    """What dust looks at in its neighbours, two bytes per state: see src/dust.rs."""
    out = bytearray(2 * 65536)
    wires = []
    for i, state, conductor, signal, sturdy in (r.split("\t") for r in rows.splitlines()):
        i = int(i)
        name, props = parse(state)
        props = dict(props)
        kind = 0
        if name == "minecraft:redstone_wire":
            kind = 1
            wires.append((i, props))
        elif name == "minecraft:repeater":
            kind = 2 if props["facing"] in ("north", "south") else 3
        elif name == "minecraft:observer":
            kind = ["north", "east", "south", "west", "up", "down"].index(props["facing"]) + 4
        elif signal == "1":
            kind = 10
        # Dust can lie on top.
        top = int(sturdy) & 2 or name.endswith("_trapdoor") or name == "minecraft:hopper"
        out[2 * i] = kind | (conductor == "1") << 4 | bool(top) << 5
        out[2 * i + 1] = int(sturdy) >> 2 & 15  # Full faces: north, south, west, east.
    values = ["up", "side", "none"]
    for n, (i, props) in enumerate(wires):
        east, rest = divmod(n, 432)
        north, rest = divmod(rest, 144)
        power, rest = divmod(rest, 9)
        south, west = divmod(rest, 3)
        sides = dict(east=east, north=north, south=south, west=west)
        assert i == 5567 + n and int(props["power"]) == power
        assert all(props[side] == values[v] for side, v in sides.items())
    return out


def parse(text):
    name, _, props = text.replace("Block{", "").replace("}", "").partition("[")
    return key(name, dict(p.split("=", 1) for p in props.rstrip("]").split(",") if p))


def main(states_path, mappings_path, java_path):
    states = json.loads(
        load(
            states_path,
            "a6acb5c821e1ba543afa5758b91d8c8c69a40f3f9f4e0d624d03a8765311a0bd",
        )
    )
    mappings = json.loads(
        load(
            mappings_path,
            "775161107b505c025cdc34184b6999d0036630624bcaf4bf5410885ec8336799",
        )
    )
    rows = gzip.decompress(
        load(
            java_path,
            "adb35547869ef010db34f4ea49e0848dedbebb16a9168a090dab95e994a1a392",
        )
    ).decode()
    java = {
        parse(state): int(i)
        for i, state, *_ in (r.split("\t") for r in rows.splitlines())
    }
    translations = {parse(b): parse(j) for b, j in mappings.items()}
    names = {n for n, _ in java}
    table = {}
    lost = []
    blocks = {}
    frames = []
    for block in states:
        name = "minecraft:" + block["name"]
        props = block["states"]
        bid = network_id(name, props)
        source = key(name, {k: str(v["value"]) for k, v in props.items()})
        # New Bedrock shapes are explicit in 2225, absent from the older name table.
        base = dict(source[1])
        corner = base.pop("minecraft:corner", "none")
        edges = {
            k.removeprefix("minecraft:connection_"): base.pop(k)
            for k in list(base)
            if k.startswith("minecraft:connection_")
        }
        if name.endswith("_leaves") and "update_bit" in base:
            base["update_bit"] = "0"
        if name == "minecraft:snow_layer":
            base["covered_bit"] = "0"
        if name in ("minecraft:suspicious_gravel", "minecraft:suspicious_sand"):
            base["hanging"] = "0"
        if name == "minecraft:pumpkin":
            base["minecraft:cardinal_direction"] = "north"
        if name == "minecraft:sweet_berry_bush":
            base["growth"] = str(min(int(base["growth"]), 3))
        if name == "minecraft:bedrock":
            base["infiniburn_bit"] = "0"
        if name.startswith("minecraft:cave_vines_body"):
            base["growing_plant_age"] = "0"
        alias = repairs.normal(name, base)
        target = translations.get(key(alias, base), source)
        if "poplar" in name:
            target = key(
                name
                if name.endswith("_leaves")
                else target[0].replace("cherry", "poplar"),
                dict(target[1]),
            )
        fixed = repairs.direct(name, base)
        if fixed:
            target = key(*fixed)
        if name == "minecraft:straw_bed":
            target = key(
                name,
                dict(
                    facing=base["minecraft:cardinal_direction"],
                    occupied="true" if base["occupied_bit"] == "1" else "false",
                    part="head" if base["head_piece_bit"] == "1" else "foot",
                ),
            )
        if name == "minecraft:redstone_wire":
            target = key(
                name,
                {
                    (
                        "power"
                        if k == "redstone_signal"
                        else k.removeprefix("redstone_")
                    ): v
                    for k, v in base.items()
                },
            )
        if name.endswith("_coral_fan"):
            target = key(name, {"waterlogged": "false"})
        if name.endswith("_stairs") and "weirdo_direction" in base:
            target = key(
                name,
                dict(
                    facing=("east", "west", "south", "north")[
                        int(base["weirdo_direction"])
                    ],
                    half="top" if base["upside_down_bit"] == "1" else "bottom",
                    waterlogged="false",
                ),
            )
            if name not in names or name == "minecraft:stone_stairs":
                target = translations.get(key(name, base), source)
        jname, jprops = target
        values = dict(jprops)
        if name == "minecraft:target":
            values["power"] = "0"
        if jname.endswith("_button") and values.get("face") in ("floor", "ceiling"):
            values["facing"] = "north"
        if name == "minecraft:flower_pot":
            jname, values = name, {}
        if is_chest(jname):  # The source table has every copper chest as a right half.
            values["type"] = "single"  # Pairing requires block entity data.
        if name == "minecraft:kelp":
            jname, values = name, dict(age=base["kelp_age"])
        if name == "minecraft:mushroom_stem" and base["huge_mushroom_bits"] in (
            "10",
            "15",
        ):
            values.update(dict.fromkeys(("north", "east", "south", "west"), "true"))
            values["up"] = values["down"] = (
                "true" if base["huge_mushroom_bits"] == "15" else "false"
            )
        if name == "minecraft:cave_vines":
            jname = name
            values = dict(age=base["growing_plant_age"], berries="false")
        if (
            name.endswith("sculk_sensor")
            and "power" in values
            and values.get("sculk_sensor_phase") != "active"
        ):
            values["power"] = "0"
        if (
            name in ("minecraft:red_mushroom_block", "minecraft:brown_mushroom_block")
            and 1 <= int(base["huge_mushroom_bits"]) <= 9
        ):
            values["up"] = "true"
        if jname.endswith("_stairs"):
            values["shape"] = "straight" if corner == "none" else corner
        repairs.finish(name, base, values)
        for side, flag in edges.items():
            if side in values:
                values[side] = "true" if flag == "1" else "false"
        jid = java.get(key(jname, values))
        if jid is None:
            lost.append(f"{name} {dict(source[1])} -> {jname} {values}")
            continue
        wet = jid
        if "waterlogged" in values:
            wet = java.get(key(jname, dict(values, waterlogged="true")), jid)
        if bid in table:
            raise ValueError(f"hash collision: {name}")
        table[bid] = (jid, wet)
        blocks.setdefault(block["name"], jname.removeprefix("minecraft:"))
        if block["name"] in ("frame", "glow_frame"):
            frames.append(
                f"{bid} {int(block['name'] == 'glow_frame')} {base['facing_direction']}"
            )
    fluids = [
        i
        for (n, props), i in java.items()
        if n in ("minecraft:water", "minecraft:lava")
        or ("waterlogged", "true") in props
        or n
        in (
            "minecraft:kelp",
            "minecraft:kelp_plant",
            "minecraft:seagrass",
            "minecraft:tall_seagrass",
            "minecraft:bubble_column",
        )
    ]
    flags = bytearray(65536 // 8)
    for i in fluids:
        flags[i // 8] |= 1 << (i % 8)
    (Path(__file__).resolve().parents[1] / "data" / "fluid.bin").write_bytes(flags)
    assert table[(-604749536) & 0xFFFFFFFF][0] == 0
    assert table[(-2144268767) & 0xFFFFFFFF][0] == 1
    out = Path(__file__).resolve().parents[1] / "data" / "blocks.bin"
    out.write_bytes(
        b"".join(struct.pack("<IHH", bid, *pair) for bid, pair in sorted(table.items()))
    )
    variants = []
    colors = "white orange magenta light_blue yellow lime pink gray light_gray cyan purple blue brown green red black".split()
    for (name, ps), state in java.items():
        props = dict(ps)

        def variant(label, block=name, **changes):
            other = java.get(key(block, dict(props, **changes)))
            if other is not None:
                variants.append(f"{state} {label} {other}")

        if name in ("minecraft:black_banner", "minecraft:black_wall_banner"):
            for i, color in enumerate(reversed(colors)):
                variant(f"banner{i}", name.replace("black_", color + "_"))
        if name == "minecraft:black_bed":
            for i, color in enumerate(colors):
                variant(f"bed{i}", f"minecraft:{color}_bed")
        if name.endswith("copper_golem_statue"):
            for i, pose in enumerate(("standing", "sitting", "running", "star")):
                variant(f"pose{i}", copper_golem_pose=pose)
        if name.endswith("shulker_box"):
            for i, side in enumerate("down up north south west east".split()):
                variant(f"box{i}", facing=side)
        if is_chest(name):
            if "copper" in name:
                variants.append(f"{state} copper {state}")
            variant("single", type="single")
            variant("dry", waterlogged="false")
            variant("wet", waterlogged="true")
            sides = ["north", "east", "south", "west"]
            for offset, part in [(1, "left"), (-1, "right")]:
                variant(sides[(sides.index(props["facing"]) + offset) % 4], type=part)
        if name.endswith(("_skull", "_head")) and "rotation" in props:
            for i in range(16):
                variant(f"rot{i}", rotation=str(i))
        if name.startswith("minecraft:potted_"):
            pot = java[key("minecraft:flower_pot", {})]
            plant = name.removeprefix("minecraft:potted_").replace(
                "dead_bush", "deadbush"
            )
            variants.append(f"{pot} minecraft:{plant} {state}")
    out.with_name("frames.txt").write_text(
        "\n".join(frames) + "\n", encoding="utf-8", newline="\n"
    )
    rows_items = out.with_name("items.txt").read_text(encoding="utf-8").split()[1::2]
    aliases = repairs.items(blocks, {n.removeprefix("minecraft:") for n in rows_items})
    out.with_name("item_names.txt").write_text(
        "".join(f"{a} {b}\n" for a, b in aliases.items()), encoding="utf-8", newline="\n"
    )
    out.with_name("redstone.bin").write_bytes(redstone(rows))
    out.with_name("variants.txt").write_text(
        "\n".join(variants) + "\n", encoding="utf-8", newline="\n"
    )
    print("\n".join(lost))
    print(f"Mapped {len(table)} of {len(states)} states")


if __name__ == "__main__":
    main(*sys.argv[1:])
