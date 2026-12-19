use crate::{
    brec::{Cursor, Result, invalid},
    flashback::action,
    java::var,
    mapping,
};
use std::{collections::HashMap, io::Write, sync::OnceLock};
fn position(c: &mut Cursor) -> Result<[f32; 3]> {
    let mut xyz = [0.; 3];
    for v in &mut xyz {
        *v = f32::from_bits(c.le()? as u32);
        if !v.is_finite() {
            return Err(invalid("invalid effect position"));
        }
    }
    Ok(xyz)
}
pub fn level(w: &mut impl Write, c: &mut Cursor) -> Result<()> {
    if c.sv()? != 2001 {
        return Ok(());
    }
    let [x, y, z] = position(c)?.map(|n| n.floor() as i32);
    let Some((state, _)) = mapping::lookup(c.sv()?) else {
        return Ok(());
    };
    let mut packet = vec![47];
    packet.extend(2001i32.to_be_bytes());
    packet.extend(crate::flashback::packed_pos(x, y, z).to_be_bytes());
    packet.extend(i32::from(state).to_be_bytes());
    packet.push(0);
    action(w, 1, &packet)
}
fn sound_id(event: &str, data: i32, entity: &str) -> Option<u32> {
    let col = match event {
        "hit" => Some(0),
        "place" => Some(1),
        "land" | "fall" => Some(2),
        "step" => Some(3),
        _ => None,
    };
    if let Some(col) = col {
        let (state, _) = mapping::lookup(data)?;
        let offset = state as usize * 8 + col * 2;
        let b = include_bytes!("../data/sounds.bin").get(offset..offset + 2)?;
        let id = u16::from_be_bytes([b[0], b[1]]);
        return (id != u16::MAX).then_some(id as u32);
    }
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
    let name = match event {
        "shulkerbox.open" => "block.shulker_box.open",
        "shulkerbox.closed" => "block.shulker_box.close",
        "chest.open" => "block.chest.open",
        "chest.closed" => "block.chest.close",
        "enderchest.open" => "block.ender_chest.open",
        "enderchest.closed" => "block.ender_chest.close",
        "launch" => "entity.firework_rocket.launch",
        "piston.in" => "block.piston.contract",
        "piston.out" => "block.piston.extend",
        "fall.small" => "entity.player.small_fall",
        "fall.big" => "entity.player.big_fall",
        "attack.nodamage" => "entity.player.attack.nodamage",
        "burp" => "entity.player.burp",
        "bucket.empty.water" => "item.bucket.empty",
        "bucket.fill.water" => "item.bucket.fill",
        "bow" => "entity.arrow.shoot",
        "splash" => "entity.player.splash",
        "flap" if entity == "minecraft:ender_dragon" => "entity.ender_dragon.flap",
        "mad" if entity == "minecraft:ender_dragon" => "entity.ender_dragon.growl",
        _ => return None,
    };
    ids.get(name).copied()
}
pub fn sound(w: &mut impl Write, c: &mut Cursor, ms: u32) -> Result<()> {
    let name = std::str::from_utf8(c.blob()?).map_err(|_| invalid("sound name"))?;
    let xyz = position(c)?;
    let data = c.sv()?;
    let entity = std::str::from_utf8(c.blob()?).map_err(|_| invalid("sound source"))?;
    let Some(id) = sound_id(name, data, entity) else {
        return Ok(());
    };
    let mut packet = vec![119];
    var(id + 1, &mut packet);
    packet.push(4);
    for v in xyz {
        packet.extend(((v * 8.) as i32).to_be_bytes())
    }
    let (volume, pitch) = if name == "hit" {
        (0.25f32, 0.5f32)
    } else {
        (1., 1.)
    };
    packet.extend(volume.to_be_bytes());
    packet.extend(pitch.to_be_bytes());
    packet.extend(u64::from(ms).to_be_bytes());
    action(w, 1, &packet)
}
#[test]
fn stone() {
    assert_eq!(sound_id("hit", -2144268767, ""), Some(1604));
}
