use crate::{
    brec::{Cursor, Result, invalid},
    flashback::long,
    java::var,
};
use std::{collections::HashMap, sync::OnceLock};

// Network little-endian NBT uses VarInts for strings and signed lengths.
pub(crate) fn skip(c: &mut Cursor, tag: u8, depth: u8) -> Result<()> {
    if depth > 64 {
        return Err(invalid("item NBT depth"));
    }
    match tag {
        1 | 2 | 5 | 6 => {
            c.take(match tag {
                1 => 1,
                2 => 2,
                5 => 4,
                _ => 8,
            })?;
        }
        3 => {
            c.uv()?;
        }
        4 => {
            long(c)?;
        }
        8 => {
            c.blob()?;
        }
        7 | 9 | 11 | 12 => {
            let inner = match tag {
                7 => 1,
                9 => c.byte()?,
                11 => 3,
                _ => 4,
            };
            let n = c.sv()?;
            if n < 0 || n as usize > c.0.len() {
                return Err(invalid("item NBT length"));
            }
            if inner == 1 {
                c.take(n as usize)?;
            } else {
                for _ in 0..n {
                    skip(c, inner, depth + 1)?;
                }
            }
        }
        10 => loop {
            let child = c.byte()?;
            if child == 0 {
                break;
            }
            c.blob()?;
            skip(c, child, depth + 1)?;
        },
        _ => return Err(invalid("item NBT tag")),
    }
    Ok(())
}
// Colours in the order of wool and beds; banners count the other way round.
const COLORS: [&str; 16] = [
    "white",
    "orange",
    "magenta",
    "light_blue",
    "yellow",
    "lime",
    "pink",
    "gray",
    "light_gray",
    "cyan",
    "purple",
    "blue",
    "brown",
    "green",
    "red",
    "black",
];
fn java(name: &str) -> Option<u32> {
    static IDS: OnceLock<HashMap<&str, u32>> = OnceLock::new();
    IDS.get_or_init(|| {
        include_str!("../data/items.txt")
            .lines()
            .filter_map(|row| {
                let (id, name) = row.split_once(' ')?;
                Some((name.strip_prefix("minecraft:")?, id.parse().ok()?))
            })
            .collect()
    })
    .get(name)
    .copied()
}
/// The Java item for a Bedrock name and, where the two editions differ, its data value.
fn translate(name: &str, data: u32) -> Option<u32> {
    static NAMES: OnceLock<HashMap<&str, &str>> = OnceLock::new();
    let names = NAMES.get_or_init(|| {
        include_str!("../data/item_names.txt")
            .lines()
            .filter_map(|row| row.split_once(' '))
            .collect()
    });
    let name = name.strip_prefix("minecraft:")?;
    match name {
        "bed" => java(&format!("{}_bed", COLORS[data as usize & 15])),
        "banner" => java(&format!("{}_banner", COLORS[15 - (data as usize & 15)])),
        "arrow" if data > 0 => java("tipped_arrow"),
        _ => java(names.get(name).copied().unwrap_or(name)),
    }
}
fn encode(id: u32, count: u32) -> Vec<u8> {
    let mut p = vec![];
    var(count, &mut p);
    var(id, &mut p);
    p.extend([0, 0]);
    p
}
/// An item as block entities hold it: its name is there, not its number.
pub fn saved(c: &mut Cursor) -> Result<Vec<u8>> {
    let (mut name, mut count, mut data) = (None, 1, 0);
    loop {
        let tag = c.byte()?;
        if tag == 0 {
            break;
        }
        match (tag, c.blob()?) {
            (8, b"Name") => name = std::str::from_utf8(c.blob()?).ok(),
            (1, b"Count") => count = c.byte()?,
            (2, b"Damage") => data = u16::from_le_bytes(c.take(2)?.try_into().unwrap()),
            _ => skip(c, tag, 1)?,
        }
    }
    Ok(name
        .filter(|_| count > 0)
        .and_then(|name| translate(name, data.into()))
        .map_or(vec![0], |id| encode(id, 1)))
}
#[derive(Default)]
pub struct Items {
    ids: HashMap<i16, String>,
    pub unknown: u64,
}
impl Items {
    pub fn registry(&mut self, c: &mut Cursor) -> Result<()> {
        let n = c.uv()?;
        if n > 65536 {
            return Err(invalid("item registry too large"));
        }
        self.ids.clear();
        for _ in 0..n {
            let name = std::str::from_utf8(c.blob()?).map_err(|_| invalid("item name"))?;
            let key = i16::from_le_bytes(c.take(2)?.try_into().unwrap());
            c.flag()?;
            c.sv()?;
            let tag = c.byte()?;
            if tag != 0 {
                c.blob()?;
                skip(c, tag, 0)?;
            }
            self.ids.insert(key, name.to_owned());
        }
        Ok(())
    }
    pub fn stack(&mut self, c: &mut Cursor) -> Result<Vec<u8>> {
        let key = i16::from_le_bytes(c.take(2)?.try_into().unwrap());
        let count = u16::from_le_bytes(c.take(2)?.try_into().unwrap());
        let data = c.uv()?;
        if c.flag()? {
            c.sv()?;
        }
        c.uv()?;
        c.blob()?;
        if count == 0 || key == 0 {
            return Ok(vec![0]);
        }
        let Some(id) = self.ids.get(&key).and_then(|name| translate(name, data)) else {
            self.unknown += 1;
            return Ok(vec![0]);
        };
        Ok(encode(id, count.min(99).into()))
    }
}
#[test]
fn stack_count() {
    let mut items = Items::default();
    items.ids.insert(7, "minecraft:noteblock".into());
    assert_eq!(
        items.stack(&mut Cursor(&[7, 0, 1, 0, 0, 0, 0, 0])).unwrap(),
        encode(java("note_block").unwrap(), 1)
    );
    assert!(items.stack(&mut Cursor(&[7, 0, 1, 0, 0, 0, 0, 1])).is_err())
}
#[test]
fn names_and_colours() {
    let same = |from, data, to| {
        let id = java(to);
        assert!(id.is_some(), "{to}");
        assert_eq!(translate(from, data), id, "{from}");
    };
    same("minecraft:brick_block", 0, "bricks");
    same("minecraft:nether_brick", 0, "nether_bricks");
    same("minecraft:netherbrick", 0, "nether_brick");
    same("minecraft:snow", 0, "snow_block");
    same("minecraft:snow_layer", 0, "snow");
    same("minecraft:stone_stairs", 0, "cobblestone_stairs");
    same("minecraft:bed", 2, "magenta_bed");
    same("minecraft:banner", 2, "green_banner");
    same("minecraft:frame", 0, "item_frame");
    same("minecraft:reeds", 0, "sugar_cane");
    same("minecraft:grass", 0, "grass_block");
    same("minecraft:totem", 0, "totem_of_undying");
    same("minecraft:undyed_shulker_box", 0, "shulker_box");
    same("minecraft:hardened_clay", 0, "terracotta");
    same("minecraft:fireworks", 0, "firework_rocket");
    same("minecraft:wooden_door", 0, "oak_door");
    same("minecraft:diamond_sword", 0, "diamond_sword");
}
