"""Rules for states that the published name table lacks or has wrong.

They follow from the state names of both editions: no other converter's table is used.
"""

SIDES = {"2": "north", "3": "south", "4": "west", "5": "east"}
# Java's rotation is clockwise from south, in sixteenths of a turn.
TURN = {"2": "8", "3": "0", "4": "4", "5": "12"}
# What each growth of Bedrock looks like, as the first growth with the same look.
GROWTH = {
    "minecraft:beetroot": "00334447",
    "minecraft:pitcher_crop": "01335577",
    "minecraft:torchflower_crop": "00004444",
}
# Education Edition and leftovers: the nearest thing that Java can draw.
STAND_IN = {
    "allow": "smooth_stone",
    "camera": "air",
    "chemical_heat": "magma_block",
    "client_request_placeholder_block": "barrier",
    "compound_creator": "cartography_table",
    "deny": "polished_andesite",
    "element_constructor": "cartography_table",
    "glowingobsidian": "crying_obsidian",
    "info_update": "dirt",
    "info_update2": "dirt",
    "invisible_bedrock": "barrier",
    "lab_table": "cartography_table",
    "material_reducer": "cartography_table",
    "netherreactor": "chiseled_stone_bricks",
    "reserved6": "dirt",
    "soul_fire": "soul_fire",
    "underwater_tnt": "tnt",
    "frame": "air",  # An entity in Java: see src/frames.rs.
    "glow_frame": "air",
}


def normal(name, base):
    """A state that looks the same and is in the table. Changes base; returns the name."""
    short = name.removeprefix("minecraft:")
    if "poplar" in short:
        name = "minecraft:cherry_leaves" if short.endswith("_leaves") else name.replace("poplar", "cherry")
    if short.startswith("hard_"):
        name = name.replace("hard_", "")
    if "double" in short and "minecraft:vertical_half" in base:
        base["minecraft:vertical_half"] = "bottom"
    if short.endswith("_pressure_plate") and "weighted" not in short:
        base["redstone_signal"] = "0" if base["redstone_signal"] == "0" else "15"
    facing = base.get("facing_direction")
    if facing in ("0", "1") and (
        short.endswith(("wall_sign", "glazed_terracotta")) or short in ("ladder", "wall_banner")
    ):
        base["facing_direction"] = "2"
    if short.endswith(("_skull", "_head")) and facing == "0":
        base["facing_direction"] = "1"
    if short == "hopper" and facing == "1":
        base["facing_direction"] = "0"
    if short in ("pink_petals", "wildflowers", "leaf_litter"):
        base["growth"] = str(min(int(base["growth"]), 3))
    if name in GROWTH:
        base["growth"] = GROWTH[name][int(base["growth"])]
    if short in ("melon_stem", "pumpkin_stem") and (base["growth"] != "7" or facing == "1"):
        base["facing_direction"] = "0"
    if short == "bamboo" or short.endswith("_sapling"):
        base["age_bit"] = "0"
    if short == "trip_wire":
        base["suspended_bit"] = "1"
    if short.endswith("powered_comparator"):
        lit = base["output_lit_bit"] == "1"
        name = "minecraft:powered_comparator" if lit else "minecraft:unpowered_comparator"
    if short == "scaffolding":
        base["stability_check"] = "1"
    if short == "big_dripleaf" and base["big_dripleaf_head"] == "0":
        base["big_dripleaf_tilt"] = "none"
    if short == "grindstone" and base["attachment"] == "multiple":
        base["attachment"] = "standing"
    if short == "cauldron":
        base["fill_level"] = "0333446"[int(base["fill_level"])]
        if base["fill_level"] == "0":
            base["cauldron_liquid"] = "water"
        elif base["cauldron_liquid"] == "lava":
            base["fill_level"] = "6"
    if base.get("deprecated", "0") != "0":
        base["deprecated"] = "0"
    if short in ("purpur_block", "quartz_block", "smooth_quartz", "chiseled_quartz_block"):
        base["pillar_axis"] = "y"
    if base.get("torch_facing_direction") == "unknown":
        base["torch_facing_direction"] = "top"
    if short.startswith("colored_torch_") or short == "underwater_torch":
        name = "minecraft:torch"
    if short == "portal" and base["portal_axis"] == "unknown":
        base["portal_axis"] = "x"
    if short == "structure_block":
        kind = base["structure_block_type"]
        base["structure_block_type"] = {"invalid": "data", "export": "save"}.get(kind, kind)
    if short == "azalea_leaves_flowered":
        base["update_bit"] = "0"
    if short in ("deprecated_anvil", "disc_press"):
        name = "minecraft:anvil" if "anvil" in short else "minecraft:stonecutter_block"
    return name


def direct(name, base):
    """The Java name and properties of what the table has not at all, or wrong."""
    short = name.removeprefix("minecraft:")
    dry = {"waterlogged": "false"}
    if short.endswith("_hanging_sign"):
        facing = base["facing_direction"]
        if base["hanging"] == "0":
            return name.replace("_hanging_", "_wall_hanging_"), dict(
                dry, facing=SIDES.get(facing, "north")
            )
        attached = base["attached_bit"] == "1"
        return name, dict(
            dry,
            attached="true" if attached else "false",
            rotation=base["ground_sign_direction"] if attached else TURN.get(facing, "8"),
        )
    if short.endswith(("_concrete_slab", "_wool_slab")):
        return name, dict(dry, type=base["minecraft:vertical_half"])
    if short.endswith(("_concrete_double_slab", "_wool_double_slab")):
        return name.replace("_double", ""), dict(dry, type="double")
    if short == "poplar_fence":
        return name, dict(dry, north="false", east="false", south="false", west="false")
    if short == "shelf_mushroom":
        return name, dict(age=base["growth"], facing=base["minecraft:cardinal_direction"])
    if short == "stonecutter":
        return name, dict(facing="north")
    if short.startswith("deprecated_purpur_block"):
        return "minecraft:purpur_block", {}
    if short.startswith("element_") and short != "element_constructor":
        return "minecraft:white_concrete", {}
    if short == "chalkboard":
        return "minecraft:oak_sign", dict(dry, rotation=base["direction"])
    if short == "noteblock":
        return "minecraft:note_block", dict(instrument="harp", note="0", powered="false")
    if short == "jigsaw" and base["facing_direction"] not in ("0", "1"):
        return name, dict(orientation=SIDES[base["facing_direction"]] + "_up")
    if "huge_mushroom_bits" in base:
        # 10 and 15 are stem, with pores or stem on the ends; 11 to 13 have no look of their own.
        bits = int(base["huge_mushroom_bits"])
        ends = "false" if bits == 10 else "true"
        around = dict.fromkeys(SIDES.values(), "true")
        if short == "mushroom_stem" or bits in (10, 15):
            return "minecraft:mushroom_stem", dict(around, up=ends, down=ends)
        if bits in (11, 12, 13):
            return name, dict(around, up="true", down="true")
    if short == "border_block":
        wall = {"none": "none", "short": "low", "tall": "tall"}
        return "minecraft:red_nether_brick_wall", dict(
            dry,
            up="true" if base["wall_post_bit"] == "1" else "false",
            **{s: wall[base["wall_connection_type_" + s]] for s in SIDES.values()},
        )
    if short == "ice_crystal":
        return "minecraft:amethyst_cluster", dict(dry, facing=base["minecraft:block_face"])
    if short == "icicle":
        thickness = base["dripstone_thickness"]
        return "minecraft:pointed_dripstone", dict(
            dry,
            thickness="tip_merge" if thickness == "merge" else thickness,
            vertical_direction="down" if base["hanging"] == "1" else "up",
        )
    if short in STAND_IN:
        target = STAND_IN[short]
        props = {"barrier": dry, "tnt": {"unstable": "false"}}.get(target, {})
        return "minecraft:" + target, props
    return None


def finish(name, base, values):
    """Properties that the table has with a wrong value. Changes values."""
    short = name.removeprefix("minecraft:")
    if short.endswith("copper_golem_statue"):
        values["copper_golem_pose"] = "standing"  # Others are in the block entity.
    if base.get("huge_mushroom_bits") == "14" and "down" in values:
        values["down"] = "true"
    if short.endswith(("_skull", "_head")) and "rotation" in values:
        values["rotation"] = "0"  # So is the rotation.


# Items whose name is neither a block nor the same in Java.
ITEMS = {
    "bamboo_sapling": "bamboo",
    "agent_spawn_egg": "iron_golem_spawn_egg",
    "banner_pattern": "flower_banner_pattern",
    "boat": "oak_boat",
    "chest_boat": "oak_chest_boat",
    "dye": "white_dye",
    "empty_map": "map",
    "fireworks": "firework_rocket",
    "frame": "item_frame",
    "grass": "grass_block",
    "frostbite_spawn_egg": "stray_spawn_egg",
    "glow_frame": "glow_item_frame",
    "glow_stick": "blaze_rod",
    "ice_bomb": "snowball",
    "lodestone_compass": "compass",
    "netherbrick": "nether_brick",
    "npc_spawn_egg": "villager_spawn_egg",
    "photo_item": "paper",
    "portfolio": "book",
    "spawn_egg": "pig_spawn_egg",
    "totem": "totem_of_undying",
    "wooden_slab": "oak_slab",
    "zombie_pigman_spawn_egg": "zombified_piglin_spawn_egg",
    # Names of blocks that have since been split.
    "carpet": "white_carpet",
    "concrete": "white_concrete",
    "concrete_powder": "white_concrete_powder",
    "coral": "tube_coral",
    "coral_block": "tube_coral_block",
    "coral_fan": "tube_coral_fan",
    "coral_fan_dead": "dead_tube_coral_fan",
    "double_plant": "sunflower",
    "end_brick_stairs": "end_stone_brick_stairs",
    "fence": "oak_fence",
    "leaves": "oak_leaves",
    "leaves2": "acacia_leaves",
    "log": "oak_log",
    "log2": "acacia_log",
    "monster_egg": "infested_stone",
    "planks": "oak_planks",
    "red_flower": "poppy",
    "sapling": "oak_sapling",
    "skull": "skeleton_skull",
    "stained_glass": "white_stained_glass",
    "stained_glass_pane": "white_stained_glass_pane",
    "stained_hardened_clay": "white_terracotta",
    "stone_block_slab": "smooth_stone_slab",
    "stone_block_slab2": "red_sandstone_slab",
    "stone_block_slab3": "end_stone_brick_slab",
    "stone_block_slab4": "mossy_stone_brick_slab",
    "stonebrick": "stone_bricks",
    "tallgrass": "short_grass",
    "wood": "oak_wood",
    "wool": "white_wool",
}


def items(blocks, java):
    """What an item is called in Java: hand-written, else as the block of that name."""
    out = dict(ITEMS)
    for name, target in blocks.items():
        target = target.replace("_wall_", "_", 1)
        target = target.removeprefix("potted_")
        if target in java and target not in ("air", "barrier", "bedrock") and name not in out:
            out[name] = target
        if name.endswith("candle_cake"):
            out[name] = "cake"
    return {k: v for k, v in sorted(out.items()) if k != v and v in java}
