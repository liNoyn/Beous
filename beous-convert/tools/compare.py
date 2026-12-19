"""Offline development comparison. Supply a checkout of kurumin-server/BrecConverter."""

import collections, json, sys, struct, zipfile
from pathlib import Path

if len(sys.argv) < 4:
    raise SystemExit("usage: compare.py BrecConverter NATIVE_DIR REFERENCE.zip [...]")
sys.path.insert(0, str(Path(sys.argv[1]) / "tools"))
from inspect_blocks import actions, describe
from block_fixups import R, Chunk, Fixups, DIMENSIONS, block_pos, section_pos
from flashback_export import login_info, respawn_info
from brec import Cursor
from upstream import uv64


def read(path):
    fx = Fixups()
    stats = collections.Counter()
    cache = {}
    tick = 0
    camera = {}
    active = {}
    entities = collections.Counter()
    with zipfile.ZipFile(path) as z:
        meta = json.loads(z.read("metadata.json"))
        for name in z.namelist():
            if name.startswith("level_chunk_caches/") and not name.endswith("/"):
                base = int(name.split("/")[-1]) * 10000
                r = R(z.read(name))
                while r.i < len(r.b):
                    cache[base] = bytes(r.take(int.from_bytes(r.take(4), "big")))
                    base += 1
        for i, name in enumerate(meta["chunks"]):
            for kind, p, snap in actions(z.read(name)):
                if i and snap:
                    continue
                if kind == "next_tick":
                    tick += 1
                if kind == "create_local_player":
                    camera[tick] = struct.unpack(">3d", p[16:40])
                if kind == "move_entities":
                    r = R(p)
                    for _ in range(r.varint()):
                        r.take(r.varint())
                        for _ in range(r.varint()):
                            rid = r.varint()
                            pos = struct.unpack(">3d", r.take(24))
                            r.take(13)
                            if rid == player:
                                camera[tick] = pos
                    continue
                if kind == "level_chunk_cached":
                    p = cache[R(p).varint()]
                elif kind != "game_packet":
                    continue
                r = R(p)
                pid = r.varint()
                body = p[r.i :]
                r = R(body)
                stats[pid] += 1
                if pid == 50:
                    player, dim, _ = login_info(body)
                if pid == 84:
                    dim = respawn_info(body)[0]
                    active.clear()
                if pid == 78:
                    for _ in range(r.varint()):
                        active.pop(r.varint(), None)
                if pid == 1:
                    rid = r.varint()
                    r.take(16)
                    active[rid] = r.varint()
                    entities[active[rid]] += 1
                if pid == 46:
                    c = Chunk(body, DIMENSIONS[dim][1])
                    fx.chunks[dim, c.x, c.z] = c
                if pid == 8:
                    x, y, z1 = block_pos(struct.unpack(">q", r.take(8))[0])
                    fx._set(x, y, z1, r.varint(), dim)
                if pid == 86:
                    x, y, z1 = section_pos(struct.unpack(">q", r.take(8))[0])
                    count = r.varint()
                    cur = Cursor(body[r.i :])
                    for _ in range(count):
                        n = uv64(cur)
                        fx._set(
                            x * 16 + (n >> 8 & 15),
                            y * 16 + (n & 15),
                            z1 * 16 + (n >> 4 & 15),
                            n >> 12,
                            dim,
                        )
    assert tick == meta["total_ticks"], (tick, meta["total_ticks"])
    return (
        fx,
        dict(
            ticks=tick,
            columns=len(fx.chunks),
            spawns=stats[1],
            updates=stats[8],
            camera_ticks=len(camera),
            entities=dict(entities),
            active=dict(collections.Counter(active.values())),
        ),
        camera,
    )


def compare(a, b):
    left, x, ca = read(a)
    right, y, cb = read(b)
    common = left.chunks.keys() & right.chunks.keys()
    diff = collections.Counter()
    total = 0
    # Compare expanded Java state IDs even when palette ordering differs.
    for k in sorted(common):
        for l, r in zip(left.chunks[k].sections, right.chunks[k].sections, strict=True):
            total += 4096
            if (
                l.values is None
                and r.values is None
                and l.bits == r.bits
                and l.palette == r.palette
                and l.words == r.words
            ):
                continue
            lv, rv = l.values, r.values
            one, two = l.decode(), r.decode()
            if one != two:
                diff.update((u, v) for u, v in zip(one, two) if u != v)
            l.values, r.values = lv, rv
    import math

    distances = []
    # Hold the last camera position across ticks without a move.
    for t in sorted(ca.keys() | cb.keys()):
        if t in ca:
            pos1 = ca[t]
        if t in cb:
            pos2 = cb[t]
        distances.append(math.dist(pos1, pos2))
    return dict(
        file=a.name,
        reference=x,
        native=y,
        common=len(common),
        cells=total,
        differences=diff.total(),
        camera_start=round(distances[0], 4),
        camera_max=round(max(distances), 4),
        camera_end=round(distances[-1], 4),
        top=[
            [describe(left, u), describe(left, v), n]
            for (u, v), n in diff.most_common(12)
        ],
    )


if __name__ == "__main__":
    for src in sys.argv[3:]:
        print(
            json.dumps(compare(Path(src), Path(sys.argv[2]) / Path(src).name)),
            flush=True,
        )
