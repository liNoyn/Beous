//! Which Java sound a Bedrock sound event is, how loud and how high.
use crate::{
    brec::{Cursor, Result, invalid},
    effects::{block_pos, position},
    flashback::action,
    java::var,
    mapping,
};
use std::{collections::HashMap, io::Write, sync::OnceLock};

/// data/moving.txt: first and last state, block, the sounds of opening and closing or 0 0,
/// 1 for a door.
pub fn moving(state: u16) -> Option<[u16; 6]> {
    static ROWS: OnceLock<Vec<[u16; 6]>> = OnceLock::new();
    let rows = ROWS.get_or_init(|| {
        include_str!("../data/moving.txt")
            .lines()
            .map(|row| {
                let mut v = row.split(' ').map(|n| n.parse().unwrap());
                [(); 6].map(|_| v.next().unwrap())
            })
            .collect()
    });
    let row = rows[..rows.partition_point(|r| r[0] <= state)].last()?;
    (state <= row[1]).then_some(*row)
}
const RECORDS: u8 = 2;
const WEATHER: u8 = 3;
pub const BLOCKS: u8 = 4;
const NEUTRAL: u8 = 6;
const PLAYERS: u8 = 7;
#[derive(Debug, PartialEq)]
pub struct Sound {
    pub id: u32,
    pub source: u8,
    pub volume: f32,
    pub pitch: f32,
}
impl Sound {
    pub fn send(&self, w: &mut impl Write, xyz: [f32; 3], ms: u32) -> Result<()> {
        let mut packet = vec![119];
        var(self.id + 1, &mut packet);
        packet.push(self.source);
        for v in xyz {
            packet.extend(((v * 8.) as i32).to_be_bytes())
        }
        packet.extend(self.volume.to_be_bytes());
        packet.extend(self.pitch.to_be_bytes());
        packet.extend(u64::from(ms).to_be_bytes());
        action(w, 1, &packet)
    }
}
pub fn sound_id(name: &str) -> Option<u32> {
    static IDS: OnceLock<HashMap<&str, u32>> = OnceLock::new();
    let ids = IDS.get_or_init(|| {
        include_str!("../data/sounds.txt")
            .lines()
            .filter_map(|row| {
                let (id, name) = row.split_once(' ')?;
                Some((name, id.parse().ok()?))
            })
            .collect()
    });
    ids.get(name).copied()
}
/// The sound of an event, from tools/sound_events.py or under the mob's own name.
fn named(event: &str, mob: &str) -> Option<u32> {
    static EVENTS: OnceLock<HashMap<&str, &str>> = OnceLock::new();
    let events = EVENTS.get_or_init(|| {
        include_str!("../data/sound_events.txt")
            .lines()
            .filter_map(|row| row.split_once(' '))
            .collect()
    });
    if !mob.is_empty() {
        if let Some(name) = events.get(format!("{event}@{mob}").as_str()) {
            return sound_id(name);
        }
        // "ambient.in.water" may have a sound of its own, or that of "ambient".
        let mut part = event;
        loop {
            let name = format!(
                "entity.{mob}.{}",
                part.replace(".in.", ".").replace('.', "_")
            );
            if let Some(id) = sound_id(&name) {
                return Some(id);
            }
            let Some((rest, _)) = part.rsplit_once('.') else {
                break;
            };
            part = rest;
        }
    }
    sound_id(events.get(event)?)
}
const NOTES: [&str; 16] = [
    "harp",
    "basedrum",
    "snare",
    "hat",
    "bass",
    "bell",
    "flute",
    "chime",
    "guitar",
    "xylophone",
    "iron_xylophone",
    "cow_bell",
    "didgeridoo",
    "bit",
    "banjo",
    "pling",
];
// `here` is the block where the sound comes from, for events that do not say which one it was.
fn find(event: &str, data: i32, entity: &str, here: u16) -> Option<Sound> {
    let state = mapping::lookup(data).map(|pair| pair.0);
    let column = match event {
        "hit" => Some(0),
        "place" => Some(1),
        "land" | "fall" => Some(2),
        "step" => Some(3),
        _ => None,
    };
    let moves = match event {
        "chest.open"
        | "door.open"
        | "trapdoor.open"
        | "fence_gate.open"
        | "button.click_on"
        | "pressure_plate.click_on"
        | "power.on" => Some(3),
        "chest.closed"
        | "door.close"
        | "trapdoor.close"
        | "fence_gate.close"
        | "button.click_off"
        | "pressure_plate.click_off"
        | "power.off" => Some(4),
        _ => None,
    };
    let mob = match entity {
        "" => String::new(),
        _ => crate::actors::java_name(entity, 0),
    };
    let id = if let Some(column) = column {
        let offset = state? as usize * 8 + column * 2;
        let b = include_bytes!("../data/sounds.bin").get(offset..offset + 2)?;
        let id = u16::from_be_bytes([b[0], b[1]]);
        (id != u16::MAX).then_some(u32::from(id))
    } else if event == "note" {
        let instrument = NOTES.get((data >> 8) as usize)?;
        sound_id(&format!("block.note_block.{instrument}"))
    } else {
        moves
            .and_then(|column| {
                [state, Some(here)]
                    .into_iter()
                    .flatten()
                    .filter_map(moving)
                    .map(|row| u32::from(row[column]))
                    .find(|&id| id != 0)
            })
            .or_else(|| named(event, &mob))
    }?;
    // As loud and as high as Java plays them.
    let starts = |names: &[&str]| names.iter().any(|name| event.starts_with(name));
    let (volume, pitch) = match event {
        "hit" => (0.25, 0.5),
        "place" => (1., 0.8),
        "land" | "fall" => (0.5, 0.75),
        "step" => (0.15, 1.),
        "note" => (3., 2f32.powf(((data & 255) as f32 - 12.) / 12.)),
        "explode" if mob == "lightning_bolt" => (2., 0.6),
        "explode" => (4., 0.7),
        "thunder" => (10000., 0.9),
        "pop" | "drop.slot" => (0.2, 1.4),
        "fizz" | "item.fizz" | "extinguish.fire" => (0.5, 2.4),
        "power.on" => (0.3, 0.6),
        "power.off" => (0.3, 0.5),
        "flap" if mob == "ender_dragon" => (5., 0.9),
        "mad" if mob == "ender_dragon" => (2.5, 0.9),
        "raid.horn" => (64., 1.),
        _ if starts(&["horn_call"]) => (16., 1.),
        _ if starts(&["record."]) => (4., 1.),
        _ if starts(&["button.", "pressure_plate."]) => (0.3, 1.),
        _ if starts(&[
            "chest.",
            "enderchest.",
            "shulkerbox.",
            "block.barrel.",
            "piston.",
        ]) =>
        {
            (0.5, 1.)
        }
        _ => (1., 1.),
    };
    let source = match mob.as_str() {
        _ if event == "note" || starts(&["record."]) => RECORDS,
        "lightning_bolt" => WEATHER,
        "player" => PLAYERS,
        "" => BLOCKS,
        _ => NEUTRAL,
    };
    Some(Sound {
        id,
        source,
        volume,
        pitch,
    })
}
pub fn event(
    w: &mut impl Write,
    c: &mut Cursor,
    ms: u32,
    mut at: impl FnMut([i32; 3]) -> Result<u16>,
) -> Result<()> {
    let name = std::str::from_utf8(c.blob()?).map_err(|_| invalid("sound name"))?;
    let xyz = position(c)?;
    let data = c.sv()?;
    let entity = std::str::from_utf8(c.blob()?).map_err(|_| invalid("sound source"))?;
    if name == "record.null" {
        return action(w, 1, &[121, 1, RECORDS]); // The disc was taken out.
    }
    let here = at(block_pos(xyz))?;
    match find(name, data, entity, here) {
        Some(sound) => sound.send(w, xyz, ms),
        None => Ok(()),
    }
}
/// Level events that are only a sound.
pub fn of_level(event: i32) -> Option<Sound> {
    let name = match event {
        1000 => "block.dispenser.dispense",
        1001 => "block.dispenser.fail",
        1002 => "block.dispenser.launch",
        1003 => "block.wooden_door.open",
        1004 => "block.fire.extinguish",
        1005 => "entity.tnt.primed",
        1007 => "entity.ghast.warn",
        1008 => "entity.ghast.shoot",
        1009 => "entity.blaze.shoot",
        1010 => "entity.zombie.attack_wooden_door",
        1012 => "entity.zombie.break_wooden_door",
        1016 => "entity.zombie.infect",
        1017 => "entity.zombie_villager.converted",
        1018 => "entity.enderman.teleport",
        1020 => "block.anvil.destroy",
        1021 => "block.anvil.use",
        1022 => "block.anvil.land",
        1030 => "entity.item.pickup",
        1032 => "entity.player.teleport",
        1040 => "entity.item_frame.add_item",
        1041 => "entity.item_frame.break",
        1042 => "entity.item_frame.place",
        1043 => "entity.item_frame.remove_item",
        1044 => "entity.item_frame.rotate_item",
        1051 => "entity.experience_orb.pickup",
        1052 => "item.totem.use",
        1060 => "entity.armor_stand.break",
        1061 => "entity.armor_stand.hit",
        1062 => "entity.armor_stand.fall",
        1063 => "entity.armor_stand.place",
        1064 => "block.pointed_dripstone.land",
        1065 => "item.dye.use",
        1066 => "item.ink_sac.use",
        1067 => "block.amethyst_block.resonate",
        _ => return None,
    };
    let volume = match event {
        1030 => 0.2,
        1051 => 0.1,
        _ => 1.,
    };
    Some(Sound {
        id: sound_id(name)?,
        source: BLOCKS,
        volume,
        pitch: 1.,
    })
}

#[test]
fn names() {
    let id = |event, data, entity, here| find(event, data, entity, here).map(|s| s.id);
    let java = |name| Some(sound_id(name).unwrap());
    assert_eq!(id("hit", -2144268767, "", 0), Some(1604));
    for row in include_str!("../data/sound_events.txt").lines() {
        assert!(sound_id(row.split_once(' ').unwrap().1).is_some(), "{row}");
    }
    assert_eq!((1000..1100).filter_map(of_level).count(), 34);
    let cow = java("entity.cow.ambient");
    assert_eq!(id("ambient", -1, "minecraft:cow", 0), cow);
    assert_eq!(id("ambient.baby", -1, "minecraft:cow", 0), cow);
    assert_eq!(id("ambient", -1, "minecraft:mooshroom", 0), cow);
    assert_eq!(
        id("ambient.in.water", -1, "minecraft:drowned", 0),
        java("entity.drowned.ambient_water")
    );
    assert_eq!(
        id("death", -1, "minecraft:zombie_pigman", 0),
        java("entity.zombified_piglin.death")
    );
    assert_eq!(id("spawn", -1, "minecraft:cow", 0), None);
}

#[test]
fn doors_and_notes() {
    let id = |event, data, here| find(event, data, "", here).map(|s| s.id);
    let java = |name| Some(sound_id(name).unwrap());
    // Which door: from the event, else from the block that stands there.
    assert_eq!(id("door.open", -1, 0), java("block.wooden_door.open"));
    assert_eq!(id("power.on", -1, 7243), Some(1850));
    assert_eq!(id("power.off", -1, 7306), Some(1849));
    assert_eq!(id("power.off", -1, 7307), java("block.lever.click"));
    let note = find("note", 5 << 8 | 24, "", 0).unwrap();
    assert_eq!(Some(note.id), java("block.note_block.bell"));
    assert_eq!((note.source, note.pitch), (RECORDS, 2.));
    assert_eq!(id("note", 99 << 8, 0), None);
}
