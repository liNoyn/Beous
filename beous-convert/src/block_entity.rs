// Apply visual state held outside the Bedrock block palette.
use crate::{
    brec::{Cursor, Result, invalid},
    terrain::Pos,
};
use std::{collections::HashMap, sync::OnceLock};

// Java 777 block entity registry IDs plus one, 0 for none. Java makes the block
// entities of a chunk from the packet alone: one that is missing is not drawn.
// The lookup is also used while scanning light.
const KINDS: &[u8; 65536] = include_bytes!("../data/block_entities.bin");
const SHULKER: u8 = 25;
pub fn kind(state: u16) -> u8 {
    KINDS[state as usize]
}
// Normal, trapped and copper chests, which come in halves. Not ender chests.
pub fn chest(state: u16) -> bool {
    matches!(kind(state), 2 | 3)
}
fn copper(state: u16) -> bool {
    variant(state, "copper").is_some()
}
// Two blocks that can be halves of one chest. Copper halves may differ for a
// moment, while one of them ages or is waxed.
pub fn joins(a: u16, b: u16) -> bool {
    let plain = |id| variant(id, "dry").and_then(|s| variant(s, "single"));
    chest(a) && chest(b) && (plain(a) == plain(b) || (copper(a) && copper(b)))
}
pub fn variant(state: u16, label: &str) -> Option<u16> {
    variants().get(&(state, label)).copied()
}
pub fn partner(state: u16) -> Option<(i32, i32, &'static str)> {
    if !chest(state) || variant(state, "single") == Some(state) {
        return None;
    }
    for (side, dx, dz, opposite) in [
        ("north", 0, -1, "south"),
        ("south", 0, 1, "north"),
        ("west", -1, 0, "east"),
        ("east", 1, 0, "west"),
    ] {
        if variant(state, side) == Some(state) {
            return Some((dx, dz, opposite));
        }
    }
    None
}
// A repeated block update does not carry facing or chest pairing metadata: what
// the block becomes when it keeps them, or nothing when it is another block.
pub fn retain(old: u16, base: u16) -> Option<u16> {
    if kind(old) == SHULKER {
        return (variant(old, "box0") == Some(base)).then_some(old);
    }
    if !joins(old, base) {
        return None;
    }
    if variant(old, "dry").and_then(|dry| variant(dry, "single")) == Some(base) {
        return Some(old);
    }
    let (_, _, opposite) = partner(old)?;
    let side = match opposite {
        "north" => "south",
        "south" => "north",
        "west" => "east",
        _ => "west",
    };
    variant(base, side)
}
fn variants() -> &'static HashMap<(u16, &'static str), u16> {
    static TABLE: OnceLock<HashMap<(u16, &'static str), u16>> = OnceLock::new();
    TABLE.get_or_init(|| {
        include_str!("../data/variants.txt")
            .lines()
            .map(|line| {
                let mut fields = line.split_ascii_whitespace();
                (
                    (
                        fields.next().unwrap().parse().unwrap(),
                        fields.next().unwrap(),
                    ),
                    fields.next().unwrap().parse().unwrap(),
                )
            })
            .collect()
    })
}
fn plant<'a>(c: &mut Cursor<'a>) -> Result<Option<&'a str>> {
    let mut name = None;
    loop {
        let ty = c.byte()?;
        if ty == 0 {
            return Ok(name);
        }
        let key = c.blob()?;
        if ty == 8 && key == b"name" {
            name = std::str::from_utf8(c.blob()?).ok()
        } else {
            crate::items::skip(c, ty, 1)?
        }
    }
}
pub fn apply(pos: Pos, bytes: &[u8], cells: &mut [u16; 4096]) -> Result<()> {
    labels(bytes, |[x, y, z], label| {
        if (x >> 4, y >> 4, z >> 4) == (pos.x, pos.y, pos.z) {
            let cell = &mut cells[(((y & 15) << 8) | ((z & 15) << 4) | (x & 15)) as usize];
            if let Some(new) = variant(*cell, label) {
                *cell = new;
            }
        }
    })
}
/// Every item frame among these block entities: its place, its item and its eighths of a turn.
pub fn frames(
    bytes: &[u8],
    mut visit: impl FnMut([i32; 3], (Vec<u8>, u32)) -> Result<()>,
) -> Result<()> {
    let mut c = Cursor(bytes);
    while !c.0.is_empty() {
        if c.byte()? != 10 {
            return Err(invalid("expected block entity compound"));
        }
        c.blob()?;
        let mut xyz = [None; 3];
        let mut frame = false;
        let mut stack = vec![0];
        let mut turn = 0;
        loop {
            let ty = c.byte()?;
            if ty == 0 {
                break;
            }
            match (ty, c.blob()?) {
                (8, b"id") => frame = matches!(c.blob()?, b"ItemFrame" | b"GlowItemFrame"),
                (3, b"x") => xyz[0] = Some(c.sv()?),
                (3, b"y") => xyz[1] = Some(c.sv()?),
                (3, b"z") => xyz[2] = Some(c.sv()?),
                (10, b"Item") => stack = crate::items::saved(&mut c)?,
                (5, b"ItemRotation") => {
                    let degrees = f32::from_bits(c.le()? as u32);
                    if degrees.is_finite() {
                        turn = ((degrees / 45.).round() as i32).rem_euclid(8) as u32;
                    }
                }
                _ => crate::items::skip(&mut c, ty, 1)?,
            }
        }
        if frame && let [Some(x), Some(y), Some(z)] = xyz {
            visit([x, y, z], (stack, turn))?;
        }
    }
    Ok(())
}
pub fn labels(bytes: &[u8], mut visit: impl FnMut([i32; 3], &str)) -> Result<()> {
    let mut c = Cursor(bytes);
    while !c.0.is_empty() {
        if c.byte()? != 10 {
            return Err(invalid("expected block entity compound"));
        }
        c.blob()?;
        let mut xyz = [None; 3];
        let mut id = &[][..];
        let mut attr = None;
        let mut pair = [None; 2];
        let mut flower = None;
        let mut ominous = false;
        loop {
            let ty = c.byte()?;
            if ty == 0 {
                break;
            }
            let key = c.blob()?;
            match (ty, key) {
                (8, b"id") => id = c.blob()?,
                (3, b"Pose") => attr = Some(format!("pose{}", c.sv()?)),
                (3, b"Type") => ominous = c.sv()? == 1,
                (3, b"Base") => attr = Some(format!("banner{}", c.sv()?)),
                (3, b"x") => xyz[0] = Some(c.sv()?),
                (3, b"y") => xyz[1] = Some(c.sv()?),
                (3, b"z") => xyz[2] = Some(c.sv()?),
                (3, b"pairx") => pair[0] = Some(c.sv()?),
                (3, b"pairz") => pair[1] = Some(c.sv()?),
                (1, b"color") => attr = Some(format!("bed{}", c.byte()?)),
                (1, b"facing") => attr = Some(format!("box{}", c.byte()?)),
                (5, b"Rotation") => {
                    let degrees = f32::from_bits(c.le()? as u32);
                    if degrees.is_finite() {
                        attr = Some(format!(
                            "rot{}",
                            ((degrees / 22.5).round() as i32).rem_euclid(16)
                        ))
                    }
                }
                (10, b"PlantBlock") => flower = plant(&mut c)?,
                _ => crate::items::skip(&mut c, ty, 1)?,
            }
        }
        let [Some(x), Some(y), Some(z)] = xyz else {
            continue;
        };
        let label = match id {
            b"Chest" | b"TrappedChest" => match pair {
                [Some(px), Some(pz)] => match (px.checked_sub(x), pz.checked_sub(z)) {
                    (Some(1), Some(0)) => Some("east"),
                    (Some(-1), Some(0)) => Some("west"),
                    (Some(0), Some(1)) => Some("south"),
                    (Some(0), Some(-1)) => Some("north"),
                    _ => None,
                },
                _ => Some("single"),
            },
            b"FlowerPot" => flower,
            b"Banner" if ominous => Some("banner15"),
            b"Banner" => attr.as_deref(),
            b"Bed" | b"ShulkerBox" | b"Skull" | b"CopperGolemStatue" => attr.as_deref(),
            _ => None,
        };
        if let Some(label) = label {
            visit([x, y, z], label)
        }
    }
    Ok(())
}

#[test]
fn bed_color_uses_local_coordinates_and_dimension_section() {
    let tag =
        b"\x0a\0\x01\x05color\x0e\x08\x02id\x03Bed\x03\x01x\x02\x03\x01y\x01\x03\x01z\x04\x00";
    let mut cells = [2270; 4096];
    let pos = Pos {
        dim: 0,
        x: 0,
        y: -1,
        z: 0,
    };
    apply(pos, tag, &mut cells).unwrap();
    assert_eq!(cells[0xf21], 2254);
    assert_eq!(cells.iter().filter(|&&s| s != 2270).count(), 1);
    assert!(apply(pos, &tag[..tag.len() - 1], &mut cells).is_err());
}

// BlockEntityData can precede the actual placement. Keep only the visual
// label for the next two ticks, never an inventory or an entire NBT packet.
#[derive(Default)]
pub struct Early {
    entries: HashMap<[i32; 3], (u32, String)>,
    tick: u32,
}
impl Early {
    pub fn advance(&mut self, tick: u32) {
        if tick != self.tick {
            self.tick = tick;
            self.entries
                .retain(|_, (at, _)| tick.saturating_sub(*at) <= 2);
        }
    }
    pub fn remember(&mut self, p: [i32; 3], label: &str) {
        if matches!(
            label,
            "north"
                | "east"
                | "south"
                | "west"
                | "single"
                | "box0"
                | "box1"
                | "box2"
                | "box3"
                | "box4"
                | "box5"
        ) || label.starts_with("pose")
        {
            self.entries.insert(p, (self.tick, label.to_owned()));
        }
    }
    pub fn placed(&mut self, p: [i32; 3], state: u16) -> Option<u16> {
        let (_, label) = self.entries.remove(&p)?;
        variant(state, &label)
    }
}

#[test]
fn facing_is_reversible_and_early_metadata_expires() {
    let down = KINDS.iter().position(|&kind| kind == SHULKER).unwrap() as u16;
    let down = variant(down, "box0").unwrap();
    let up = variant(down, "box1").unwrap();
    assert_ne!(up, down);
    assert_eq!(variant(up, "box0"), Some(down));
    assert_eq!(retain(up, down), Some(up));
    let mut pending = Early::default();
    let p = [1, 2, 3];
    pending.remember(p, "box1");
    pending.advance(2);
    assert_eq!(pending.placed(p, down), Some(up));
    assert_eq!(pending.placed(p, down), None);
    pending.remember(p, "box1");
    pending.advance(5);
    assert_eq!(pending.placed(p, down), None);
}

#[test]
fn chest_halves_keep_their_waterlogging() {
    let mut checked = 0;
    for state in 0..=u16::MAX {
        if !chest(state) {
            continue;
        }
        let single = variant(state, "single").unwrap();
        if let Some((dx, dz, opposite)) = partner(state) {
            let other = variant(single, opposite).unwrap();
            let (x, z, _) = partner(other).unwrap();
            assert_eq!((x, z), (-dx, -dz));
            let (dry, wet) = crate::mapping::water_pair(state);
            assert_ne!(dry, wet);
            assert!(state == dry || state == wet);
            assert_eq!(partner(dry), partner(wet));
            assert_eq!(retain(state, variant(single, "dry").unwrap()), Some(state));
            checked += 1;
        } else {
            assert_eq!(single, state);
        }
    }
    // 10 blocks, 4 facings, 2 halves, dry and wet
    assert_eq!(checked, 160);
}
