use crate::{
    brec::{Cursor, Result, invalid},
    flashback::{DIMS, action, long, string},
    java::var,
};
use std::{collections::HashMap, io::Write};
fn float(c: &mut Cursor) -> Result<f32> {
    let v = f32::from_bits(c.le()? as u32);
    if !v.is_finite() {
        return Err(invalid("nonfinite entity coordinate"));
    }
    Ok(v)
}
fn angle(c: &mut Cursor) -> Result<f32> {
    Ok(c.byte()? as f32 * 360. / 256.)
}
fn text<'a>(c: &mut Cursor<'a>) -> Result<&'a str> {
    std::str::from_utf8(c.blob()?).map_err(|_| invalid("invalid UTF-8 name"))
}
struct Actor {
    id: u32,
    pos: [f32; 3],
    rot: [f32; 3],
    player: bool,
}
impl Actor {
    fn position(&self, p: &mut Vec<u8>) {
        for (i, v) in self.pos.iter().enumerate() {
            let offset = if self.player && i == 1 { 1.62 } else { 0. };
            p.extend((*v as f64 - offset).to_be_bytes());
        }
    }
    fn movement(&self, w: &mut impl Write, dim: i32, ground: bool) -> Result<()> {
        let mut p = vec![1];
        string(DIMS[dim as usize], &mut p);
        p.push(1);
        var(self.id, &mut p);
        self.position(&mut p);
        for i in [1, 0, 2] {
            p.extend(self.rot[i].to_be_bytes())
        }
        p.push(ground.into());
        action(w, 4, &p)
    }
}
#[derive(Default)]
pub struct Actors {
    by_runtime: HashMap<u64, Actor>,
    by_unique: HashMap<u64, u64>,
    next: u32,
    pub skipped: u64,
    pub items: crate::items::Items,
    pub local: Option<u64>,
}
impl Actors {
    pub fn clear(&mut self) {
        self.by_runtime.clear();
        self.by_unique.clear()
    }
    fn remove(&mut self, w: &mut impl Write, rid: u64) -> Result<()> {
        if let Some(actor) = self.by_runtime.remove(&rid) {
            let mut p = vec![78, 1];
            var(actor.id, &mut p);
            action(w, 1, &p)?;
        }
        Ok(())
    }
    pub fn packet(&mut self, w: &mut impl Write, dim: i32, id: u32, body: &[u8]) -> Result<()> {
        let mut c = Cursor(body);
        if id == 45 {
            // Respawn state 1 carries the server's actual position, replacing
            // the placeholder StartGame altitude while the player loads.
            let pos = [float(&mut c)?, float(&mut c)?, float(&mut c)?];
            if c.byte()? == 1 {
                Actor {
                    id: 1,
                    pos,
                    rot: [0.; 3],
                    player: true,
                }
                .movement(w, dim, false)?;
            }
            return Ok(());
        }
        if id == 17 {
            let item = long(&mut c)?;
            let collector = long(&mut c)?;
            let Some(drop) = self.by_runtime.get(&item) else {
                return Ok(());
            };
            let target = if self.local == Some(collector) {
                1
            } else if let Some(a) = self.by_runtime.get(&collector) {
                a.id
            } else {
                return Ok(());
            };
            let mut p = vec![127];
            var(drop.id, &mut p);
            var(target, &mut p);
            var(1, &mut p);
            return action(w, 1, &p);
        }
        if id == 39 {
            let rid = long(&mut c)?;
            if let Some(a) = self.by_runtime.get(&rid)
                && a.player
                && c.uv()? > 0
                && c.uv()? == 0
                && c.uv()? == 7
                && c.byte()? == 7
            {
                flags(w, a.id, long(&mut c)?)?;
            }
            return Ok(());
        }
        if id == 31 || id == 32 {
            let rid = long(&mut c)?;
            let entity = if Some(rid) == self.local {
                1
            } else if let Some(a) = self.by_runtime.get(&rid) {
                a.id
            } else {
                return Ok(());
            };
            let mut p = vec![104];
            var(entity, &mut p);
            if id == 31 {
                let stack = self.items.stack(&mut c)?;
                c.take(2)?;
                let window = c.byte()?;
                p.push(if window == 119 { 1 } else { 0 });
                p.extend(stack);
            } else {
                for slot in [5, 4, 3, 2, 6] {
                    let stack = self.items.stack(&mut c)?;
                    p.push(if slot == 6 { slot } else { slot | 128 });
                    p.extend(stack);
                }
            }
            c.finish()?;
            return action(w, 1, &p);
        }
        if id == 44 {
            if c.byte()? != 1 {
                return Ok(());
            }
            let rid = long(&mut c)?;
            if let Some(actor) = self.by_runtime.get(&rid) {
                c.take(4)?;
                if c.flag()? {
                    c.blob()?;
                }
                let hand = c.byte()?;
                if hand <= 1 {
                    let mut p = vec![123];
                    var(actor.id, &mut p);
                    p.extend([hand, 1, 6]);
                    action(w, 1, &p)?;
                }
            }
            return Ok(());
        }
        if id == 14 {
            let unique = long(&mut c)?;
            if let Some(rid) = self.by_unique.remove(&unique) {
                self.remove(w, rid)?;
            }
            return Ok(());
        }
        if matches!(id, 12 | 13 | 15) {
            let mut item = None;
            let player = id == 12;
            let mut uuid = [0u8; 16];
            let (rid, kind) = if player {
                uuid.copy_from_slice(c.take(16)?);
                uuid[..8].reverse();
                uuid[8..].reverse();
                let name: String = text(&mut c)?
                    .chars()
                    .take(16)
                    .map(|v| if v.is_ascii_alphanumeric() { v } else { '_' })
                    .collect();
                let rid = long(&mut c)?;
                c.blob()?;
                let mut info = vec![71, 9, 1];
                info.extend(uuid);
                string(if name.is_empty() { "Player" } else { &name }, &mut info);
                info.extend([0, 1]);
                action(w, 1, &info)?;
                (rid, "minecraft:player")
            } else {
                let unique = long(&mut c)?;
                let rid = long(&mut c)?;
                let kind = if id == 15 {
                    let stack = self.items.stack(&mut c)?;
                    if stack == [0] {
                        return Ok(());
                    }
                    item = Some(stack);
                    "minecraft:item"
                } else {
                    text(&mut c)?
                };
                self.by_unique.insert(unique, rid);
                uuid[..8].copy_from_slice(b"BeousMob");
                uuid[8..].copy_from_slice(&unique.to_be_bytes());
                (rid, kind)
            };
            self.remove(w, rid)?;
            let kind = match kind {
                "minecraft:villager_v2" => "minecraft:villager",
                "minecraft:zombie_villager_v2" => "minecraft:zombie_villager",
                "minecraft:zombie_pigman" => "minecraft:zombified_piglin",
                "minecraft:evocation_illager" => "minecraft:evoker",
                "minecraft:xp_orb" => "minecraft:experience_orb",
                "minecraft:ender_crystal" => "minecraft:end_crystal",
                "minecraft:fireworks_rocket" => "minecraft:firework_rocket",
                other => other,
            };
            let Some(type_id) = include_str!("../data/entities.txt")
                .lines()
                .find_map(|row| {
                    let (key, name) = row.split_once(' ')?;
                    if name == kind {
                        key.parse::<u32>().ok()
                    } else {
                        None
                    }
                })
            else {
                self.skipped += 1;
                return Ok(());
            };
            let pos = [float(&mut c)?, float(&mut c)?, float(&mut c)?];
            c.take(12)?;
            let rot = if id == 15 {
                [0.; 3]
            } else {
                [float(&mut c)?, float(&mut c)?, float(&mut c)?]
            };
            self.next += 1;
            let actor = Actor {
                id: self.next + 1,
                pos,
                rot,
                player,
            };
            let mut p = vec![1];
            var(actor.id, &mut p);
            p.extend(uuid);
            var(type_id, &mut p);
            actor.position(&mut p);
            p.push(0);
            for value in rot {
                p.push((value * 256. / 360.).floor() as i32 as u8)
            }
            p.push(0);
            action(w, 1, &p)?;
            if let Some(stack) = item {
                let mut p = vec![101];
                var(actor.id, &mut p);
                p.extend([8, 7]);
                p.extend(stack);
                p.push(255);
                action(w, 1, &p)?;
            }
            if player {
                let held = self.items.stack(&mut c)?;
                if held != [0] {
                    let mut p = vec![104];
                    var(actor.id, &mut p);
                    p.push(0);
                    p.extend(held);
                    action(w, 1, &p)?;
                }
                c.sv()?;
                let unique = player_data(w, actor.id, &mut c)?;
                self.by_unique.insert(unique, rid);
            }
            self.by_runtime.insert(rid, actor);
            return Ok(());
        }
        let rid = long(&mut c)?;
        // MovePlayer carries a full pose, including server-side camera teleports.
        let mut local = Actor {
            id: 1,
            pos: [0.; 3],
            rot: [0.; 3],
            player: true,
        };
        let actor = if id == 19 && Some(rid) == self.local {
            Some(&mut local)
        } else {
            self.by_runtime.get_mut(&rid)
        };
        let Some(actor) = actor else {
            return Ok(());
        };
        let ground = match id {
            18 => {
                let flags = c.byte()?;
                for v in &mut actor.pos {
                    *v = float(&mut c)?
                }
                for v in &mut actor.rot {
                    *v = angle(&mut c)?
                }
                flags & 1 != 0
            }
            19 => {
                for v in &mut actor.pos {
                    *v = float(&mut c)?
                }
                for v in &mut actor.rot {
                    *v = float(&mut c)?
                }
                c.byte()?;
                c.flag()?
            }
            111 => {
                for v in &mut actor.pos {
                    if c.flag()? {
                        *v = float(&mut c)?
                    }
                }
                for v in &mut actor.rot {
                    if c.flag()? {
                        *v = angle(&mut c)?
                    }
                }
                c.flag()?
            }
            _ => return Ok(()),
        };
        actor.movement(w, dim, ground)
    }
}
pub fn local_input(w: &mut impl Write, dim: i32, body: &[u8]) -> Result<()> {
    let mut c = Cursor(body);
    let pitch = float(&mut c)?;
    let yaw = float(&mut c)?;
    let pos = [float(&mut c)?, float(&mut c)?, float(&mut c)?];
    c.take(8)?;
    let head = float(&mut c)?;
    let count = c.uv()?;
    if count > 128 {
        return Err(invalid("too many auth flags"));
    }
    let mut flags = 0u128;
    for _ in 0..count {
        let bit = c.sv()?;
        if !(0..128).contains(&bit) || flags & (1u128 << bit) != 0 {
            return Err(invalid("invalid auth flag"));
        }
        flags |= 1u128 << bit;
    }
    c.uv()?;
    c.uv()?;
    c.sv()?;
    c.take(8)?;
    long(&mut c)?;
    c.take(45)?;
    Actor {
        id: 1,
        player: true,
        pos,
        rot: [pitch, yaw, head],
    }
    .movement(w, dim, flags & (1 << 50) != 0)
}
fn flags(w: &mut impl Write, id: u32, raw: u64) -> Result<()> {
    let flags = (raw >> 1) ^ 0u64.wrapping_sub(raw & 1);
    let mut shared = (flags & 0x2b) as u8;
    if flags & (1 << 32) != 0 {
        shared |= 128
    }
    let pose = if shared & 128 != 0 {
        1
    } else if shared & 2 != 0 {
        5
    } else {
        0
    };
    let mut p = vec![101];
    var(id, &mut p);
    p.extend([0, 0, shared, 6, 20, pose, 255]);
    action(w, 1, &p)
}
fn player_data(w: &mut impl Write, id: u32, c: &mut Cursor) -> Result<u64> {
    let n = c.uv()?;
    if n > 4096 {
        return Err(invalid("player metadata size"));
    }
    for _ in 0..n {
        let key = c.uv()?;
        let ty = c.uv()?;
        c.byte()?;
        match ty {
            0 => {
                c.byte()?;
            }
            1 => {
                c.take(2)?;
            }
            2 => {
                c.sv()?;
            }
            3 => {
                c.take(4)?;
            }
            4 => {
                c.blob()?;
            }
            5 => {
                let tag = c.byte()?;
                if tag != 0 {
                    c.blob()?;
                    crate::items::skip(c, tag, 0)?;
                }
            }
            6 => {
                c.sv()?;
                c.sv()?;
                c.sv()?;
            }
            7 => {
                let raw = long(c)?;
                if key == 0 {
                    flags(w, id, raw)?;
                }
            }
            8 => {
                c.take(12)?;
            }
            _ => return Err(invalid("unrecognized metadata type")),
        }
    }
    for _ in 0..c.uv()? {
        c.uv()?;
        c.sv()?;
    }
    for _ in 0..c.uv()? {
        c.uv()?;
        c.take(4)?;
    }
    let uid = i64::from_le_bytes(c.take(8)?.try_into().unwrap());
    Ok(((uid << 1) ^ (uid >> 63)) as u64)
}

// fixed_ready stores feet coordinates, unlike PlayerAuthInput and MovePlayer.
pub fn fixed_camera(w: &mut impl Write, dim: i32, body: &[u8]) -> Result<()> {
    let pose = crate::json::object(body)?;
    let field = |name: &str| {
        pose.get(name)
            .and_then(|s| s.parse::<f64>().ok())
            .filter(|f| f.is_finite())
            .ok_or_else(|| invalid(format!("invalid fixed_ready {name}")))
    };
    if field("dimension")? != f64::from(dim) {
        return Err(invalid("fixed_ready dimension mismatch"));
    }
    let mut p = vec![1];
    string(DIMS[dim as usize], &mut p);
    p.extend([1, 1]);
    for key in ["x", "y", "z"] {
        p.extend(field(key)?.to_be_bytes())
    }
    for key in ["yaw", "pitch", "yaw"] {
        let angle = field(key)? as f32;
        if !angle.is_finite() {
            return Err(invalid("camera angle overflow"));
        }
        p.extend(angle.to_be_bytes());
    }
    p.push(0);
    action(w, 4, &p)
}
#[test]
fn fixed_camera_preserves_feet() {
    let mut p = vec![];
    let pose = br#"{"dimension":2,"x":8.5,"y":66,"z":8.5,"yaw":45,"pitch":90}"#;
    fixed_camera(&mut p, 2, pose).unwrap();
    assert_eq!(&p[p.len() - 29..p.len() - 21], &66f64.to_be_bytes());
    assert!(fixed_camera(&mut p, 0, pose).is_err());
}

#[test]
fn respawn_only_applies_server_ready_position() {
    let mut actors = Actors::default();
    let mut body = vec![];
    for v in [103.5f32, 137.62, -27.5] {
        body.extend(v.to_le_bytes());
    }
    body.extend([0, 0]);
    let mut out = vec![];
    actors.packet(&mut out, 0, 45, &body).unwrap();
    assert!(out.is_empty());
    body[12] = 1;
    actors.packet(&mut out, 0, 45, &body).unwrap();
    let y = f64::from_be_bytes(out[out.len() - 29..out.len() - 21].try_into().unwrap());
    assert!((y - 136.).abs() < 0.0001);
}
