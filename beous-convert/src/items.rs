use crate::{
    brec::{Cursor, Result, invalid},
    flashback::long,
    java::var,
};
use std::collections::HashMap;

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
#[derive(Default)]
pub struct Items {
    ids: HashMap<i16, u32>,
    pub unknown: u64,
}
impl Items {
    pub fn registry(&mut self, c: &mut Cursor) -> Result<()> {
        let java: HashMap<_, _> = include_str!("../data/items.txt")
            .lines()
            .filter_map(|s| {
                let (id, name) = s.split_once(' ')?;
                Some((name, id.parse::<u32>().ok()?))
            })
            .collect();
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
            let name = match name {
                "minecraft:hardened_clay" => "minecraft:terracotta",
                "minecraft:undyed_shulker_box" => "minecraft:shulker_box",
                "minecraft:grass" => "minecraft:grass_block",
                "minecraft:totem" => "minecraft:totem_of_undying",
                "minecraft:fireworks" => "minecraft:firework_rocket",
                "minecraft:wooden_door" => "minecraft:oak_door",
                "minecraft:frame" => "minecraft:item_frame",
                "minecraft:reeds" => "minecraft:sugar_cane",
                s => s,
            };
            if let Some(&id) = java.get(name) {
                self.ids.insert(key, id);
            }
        }
        Ok(())
    }
    pub fn stack(&mut self, c: &mut Cursor) -> Result<Vec<u8>> {
        let key = i16::from_le_bytes(c.take(2)?.try_into().unwrap());
        let count = u16::from_le_bytes(c.take(2)?.try_into().unwrap());
        c.uv()?;
        if c.flag()? {
            c.sv()?;
        }
        c.uv()?;
        c.blob()?;
        if count == 0 || key == 0 {
            return Ok(vec![0]);
        }
        let Some(&id) = self.ids.get(&key) else {
            self.unknown += 1;
            return Ok(vec![0]);
        };
        let mut p = vec![];
        var(count.min(99) as u32, &mut p);
        var(id, &mut p);
        p.extend([0, 0]);
        Ok(p)
    }
}
#[test]
fn stack_count() {
    let mut items = Items::default();
    items.ids.insert(7, 1052);
    assert_eq!(
        items.stack(&mut Cursor(&[7, 0, 1, 0, 0, 0, 0, 0])).unwrap(),
        [1, 156, 8, 0, 0]
    );
    assert!(items.stack(&mut Cursor(&[7, 0, 1, 0, 0, 0, 0, 1])).is_err())
}
