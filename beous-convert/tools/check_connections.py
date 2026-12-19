"""Exercise real BREC1 -> Flashback output with protocol 2225 block fixtures."""

import json, struct, subprocess, sys, tempfile, zipfile, os
from pathlib import Path
from mappings import network_id

if len(sys.argv) != 4:
    raise SystemExit("check_connections.py EXE blockStates.json BrecConverter")
exe, states, reference = map(Path, sys.argv[1:])
sys.path.insert(0, str(reference / "tools"))
from inspect_blocks import world, describe
from block_fixups import R


def u(v):
    v &= 0xFFFFFFFF
    return bytes([v]) if v < 128 else bytes([128 | v & 127]) + u(v >> 7)


def s(v):
    return u((v << 1) ^ (-1 if v < 0 else 0))


def string(b):
    return u(len(b)) + b


def nbt(p, kind, **props):
    tag = b"\x0a\0\x08\x02id" + string(kind.encode())
    for k, v in {**dict(zip("xyz", p)), **props}.items():
        tag += (
            (b"\1" if k == "facing" else b"\3")
            + string(k.encode())
            + (bytes([v]) if k == "facing" else s(v))
        )
    return tag + b"\0"


def record(t, body, kind=1):
    return struct.pack(">BII", kind, t, len(body)) + body


def pos(p):
    return b"".join(map(s, p))


def update(t, p, b):
    return record(t, u(21) + pos(p) + u(b) + b"\3\0")


def meta(t, p, tag):
    return record(t, u(56) + pos(p) + tag)


def subchunk(cx, blocks, entities, inline=False):
    palette = [air]
    indices = [0] * 4096
    for (x, y, z), bid in blocks.items():
        if x >> 4 != cx:
            continue
        palette.append(bid)
        indices[(x & 15) * 256 + z * 16 + y] = len(palette) - 1
    raw = b"\x09\x01\0\x21" + struct.pack("<4096H", *indices) + s(len(palette))
    raw += b"".join(s(i if i < 2**31 else i - 2**32) for i in palette)
    if inline:
        raw += b"\1\2" + b"\xff" * 23 + b"\0"
    raw += b"".join(tag for (x, y, z), tag in entities.items() if x >> 4 == cx)
    if inline:
        # Four empty overworld sections below Y=0.
        raw = bytes([9, 0, 252, 9, 0, 253, 9, 0, 254, 9, 0, 255]) + raw
        return record(
            0, u(58) + s(cx) + s(0) + s(0) + u(5) + bytes(3) + string(raw) + b"\0"
        )
    return record(
        0,
        u(174)
        + b"\0\0"
        + struct.pack("<iii", cx, 0, 0)
        + b"\1\0\0\0\1\1"
        + string(raw)
        + bytes(5),
    )


def key(n, props):
    return n, tuple(sorted(props.items()))


ids = {}
boxes = []
wires = []
for item in json.loads(states.read_bytes()):
    n = item["name"]
    st = item["states"]
    bid = network_id("minecraft:" + n, st)
    props = {k: v["value"] for k, v in st.items()}
    ids[key(n, props)] = bid
    if n.endswith("_shulker_box"):
        boxes.append((n, bid))
    if n == "redstone_wire":
        wires.append(
            (
                bid,
                dict(
                    power=str(props["redstone_signal"]),
                    **{
                        d: props["redstone_" + d]
                        for d in ("north", "south", "east", "west")
                    },
                ),
            )
        )
assert len(boxes) == 17 and len(wires) == 1296
air = ids[key("air", {})]
blocks = {}
entities = {}
expected = {}
for i, (bid, props) in enumerate(wires):
    p = (i // 256, i % 16, i // 16 % 16)
    blocks[p] = bid
    expected[p] = ("redstone_wire", props)
for j, (name, bid) in enumerate(boxes):
    for facing, side in enumerate(("down", "up", "north", "south", "west", "east")):
        p = (7 + j // 16, facing, j % 16)
        blocks[p] = bid
        entities[p] = nbt(p, "ShulkerBox", facing=facing)
        expected[p] = (name.removeprefix("undyed_"), dict(facing=side))
chests = ["chest", "trapped_chest"] + [
    wax + age + "copper_chest"
    for wax in ("", "waxed_")
    for age in ("", "exposed_", "weathered_", "oxidized_")
]
# North-facing left half is west of its partner. Both halves span a chunk boundary.
for j, (facing, offset) in enumerate(
    [("north", (1, 0)), ("east", (0, 1)), ("south", (-1, 0)), ("west", (0, -1))]
):
    for idx, name in enumerate(chests):
        p = (15, 1 + j + 5 * (idx % 3), (7, 11, 3, 13)[idx // 3])
        q = (15 + offset[0], p[1], p[2] + offset[1])
        for a, b, half in [(p, q, "left"), (q, p, "right")]:
            blocks[a] = ids[key(name, {"minecraft:cardinal_direction": facing})]
            entities[a] = nbt(a, "Chest", pairx=b[0], pairz=b[2])
            expected[a] = (name, dict(facing=facing, type=half))
for p, name in [((11, 0, 0), "chest"), ((12, 0, 0), "chest"), ((13, 0, 0), "copper_chest")]:
    blocks[p] = ids[key(name, {"minecraft:cardinal_direction": "north"})]
    entities[p] = nbt(p, "Chest")
    expected[p] = (name, dict(type="single"))
header = b'{"format":1,"bedrockProtocol":2225}'
start = (
    b"BREC1\n"
    + struct.pack(">I", len(header))
    + header
    + record(0, bytes([11, 2, 1, 2]) + bytes(32))
)
header_only = start
start += subchunk(0, blocks, entities) + subchunk(1, blocks, entities)
errors = []


def check(fx, checks, title):
    for p, (name, props) in checks.items():
        state = fx.get(*p, "minecraft:overworld")
        if name == "redstone_wire" and all(
            props[d] == "none" for d in ("north", "south", "east", "west")
        ):
            # Recorded without connections: they come from the neighbours.
            fx.dimension = "minecraft:overworld"
            want = fx.wire_state(*p, state)
            if state != want or fx.s.props[state]["power"] != props["power"]:
                errors.append((title, p, describe(fx, want), describe(fx, state)))
            continue
        if (
            fx.s.name.get(state) != "minecraft:" + name
            or not props.items() <= fx.s.props.get(state, {}).items()
        ):
            errors.append((title, p, name, props, describe(fx, state)))


def convert(label, changes, checks, verify_tags=False):
    src = tmp / (label + ".brec")
    out = tmp / (label + ".zip")
    src.write_bytes(start + changes + record(2200, b"{}", 4))
    subprocess.run(
        [exe, src, out],
        env={**os.environ, "BEOUS_SEEK_SECONDS": "1", "BEOUS_CACHE_CHUNKS": "1"},
        check=True,
        capture_output=True,
    )
    with zipfile.ZipFile(out) as z:
        assert z.testzip() is None
    fx = world(out)
    check(fx, checks, label)
    if verify_tags:
        for (_, x, z), chunk in fx.chunks.items():
            r = R(chunk.suffix)
            tags = {}
            for _ in range(r.varint()):
                local, y = struct.unpack(">Bh", r.take(3))
                tags[x * 16 + (local >> 4), y, z * 16 + (local & 15)] = r.varint()
                assert bytes(r.take(2)) == b"\x0a\x00"
            for p, (name, _) in checks.items():
                if p[0] >> 4 != x or name == "redstone_wire":
                    continue
                kind = 2 if name == "trapped_chest" else 1 if name.endswith("chest") else 24
                if tags.get(p) != kind:
                    errors.append(("missing Java block entity", p, kind))
    if changes:
        check(world(out, only=1), checks, label + " seek")


with tempfile.TemporaryDirectory() as root:
    tmp = Path(root)
    convert("initial", b"", expected, True)
    original = start
    start = (
        header_only
        + subchunk(0, blocks, entities, True)
        + subchunk(1, blocks, entities, True)
    )
    convert("inline", b"", expected, True)
    start = original
    up = (7, 1, 0)
    down = (7, 0, 0)
    left = (15, 1, 7)
    right = (16, 1, 7)
    changes = meta(100, up, nbt(up, "ShulkerBox", facing=0)) + meta(
        150, down, nbt(down, "ShulkerBox", facing=1)
    )
    changes += (
        update(200, down, blocks[down])
        + update(300, right, air)
        + meta(310, left, nbt(left, "Chest"))
    )
    changes += update(1100, (12, 12, 12), air)
    dyn = {
        up: (expected[up][0], dict(facing="down")),
        down: (expected[down][0], dict(facing="up")),
        left: ("chest", dict(type="single")),
        right: ("air", {}),
    }
    convert("change", changes, dyn)
    early = (10, 10, 10)
    convert(
        "early",
        meta(100, early, nbt(early, "ShulkerBox", facing=1))
        + update(150, early, blocks[up])
        + update(1100, (12, 12, 12), air),
        {early: (expected[up][0], dict(facing="up"))},
    )
    convert(
        "break",
        update(100, right, air) + update(1100, (12, 12, 12), air),
        {left: ("chest", dict(type="single"))},
    )
    # Pair two single chests using only one BlockEntityData packet.
    a, b = (11, 0, 0), (12, 0, 0)
    changes = (
        meta(100, a, nbt(a, "Chest", pairx=b[0], pairz=b[2]))
        + update(200, b, blocks[b])
        + update(1100, (12, 12, 12), air)
    )
    convert(
        "join",
        changes,
        {a: ("chest", dict(type="left")), b: ("chest", dict(type="right"))},
    )
    # A dispenser puts a box into water: its facing arrives before the block.
    water = ids[key("water", {"liquid_depth": 0})]
    p = (13, 13, 5)
    changes = update(100, p, water) + meta(400, p, nbt(p, "ShulkerBox", facing=1))
    convert(
        "underwater",
        changes + update(400, p, boxes[0][1]) + update(1100, (12, 12, 12), air),
        {p: (boxes[0][0].removeprefix("undyed_"), dict(facing="up"))},
    )
    # One half of a copper chest ages before the other: they stay joined.
    p, q = (15, 11, 7), (16, 11, 7)
    old = chests.index("copper_chest")
    assert old == 2 and blocks[p] == ids[key("copper_chest", {"minecraft:cardinal_direction": "north"})]
    aged = ids[key("exposed_copper_chest", {"minecraft:cardinal_direction": "north"})]
    convert(
        "aging",
        update(100, p, aged) + update(400, q, aged) + update(1100, (12, 12, 12), air),
        {
            p: ("exposed_copper_chest", dict(type="left")),
            q: ("exposed_copper_chest", dict(type="right")),
        },
    )
    for power in [0, 15]:
        changes_parts = []
        checks = {}
        for x, z, sides in [
            (9, 5, "ew"),
            (10, 5, "ws"),
            (10, 6, "nse"),
            (10, 7, "n"),
            (11, 6, "ew"),
            (12, 6, "w"),
        ]:
            props = {
                side: ("side" if side[0] in sides else "none")
                for side in ["north", "south", "east", "west"]
            }
            if x == 11:
                props["east"] = "up"
            p = (x, 9 + int(x == 12), z)
            for time, level in [(100, 15 - power), (400, power)]:
                values = {"redstone_" + k: v for k, v in props.items()}
                values["redstone_signal"] = level
                changes_parts.append(update(time, p, ids[key("redstone_wire", values)]))
            checks[p] = ("redstone_wire", dict(props, power=str(power)))
        # Keep records in timestamp order.
        changes = b"".join(sorted(changes_parts, key=lambda b: b[1:5])) + update(
            1100, (12, 12, 12), air
        )
        convert("wire" + str(power), changes, checks)
print(
    "102 box states, 40 chest pairs, 3 singles, 1296 wire states; failures",
    len(errors),
)
for e in errors[-10:]:
    print(e)
if errors:
    raise SystemExit(1)
