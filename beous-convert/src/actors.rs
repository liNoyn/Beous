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
    // What Bedrock counts from above the feet, and its other front.
    lift: f64,
    turn: f32,
    fangs: bool,
}
impl Actor {
    fn position(&self, p: &mut Vec<u8>) {
        for (i, v) in self.pos.iter().enumerate() {
            let offset = if i == 1 { self.lift } else { 0. };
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
            let turn = if i == 0 { 0. } else { self.turn };
            p.extend((self.rot[i] + turn).to_be_bytes())
        }
        p.push(ground.into());
        action(w, 4, &p)
    }
}
#[derive(Default)]
pub struct Actors {
    by_runtime: HashMap<u64, Actor>,
    by_unique: HashMap<u64, u64>,
    pub next: u32,
    pub skipped: u64,
    pub items: crate::items::Items,
    pub local: Option<u64>,
    pub local_unique: Option<u64>,
}
/// The eye height, from which Bedrock counts a player's position.
const EYES: f64 = 1.62;
fn type_id(name: &str) -> Option<u32> {
    include_str!("../data/entities.txt")
        .lines()
        .find_map(|row| {
            let (id, key) = row.split_once(' ')?;
            (key.strip_prefix("minecraft:") == Some(name)).then(|| id.parse().ok())?
        })
}
/// The Java name of an entity; `variant` is the wood of a boat.
pub fn java_name(kind: &str, variant: i64) -> String {
    let kind = kind.strip_prefix("minecraft:").unwrap_or(kind);
    if matches!(kind, "boat" | "chest_boat") {
        let woods =
            "oak spruce birch jungle acacia dark_oak mangrove bamboo cherry pale_oak poplar";
        let wood = woods.split(' ').nth(variant as usize).unwrap_or("oak");
        return match (kind, wood) {
            ("boat", "bamboo") => "bamboo_raft".into(),
            (_, "bamboo") => "bamboo_chest_raft".into(),
            _ => format!("{wood}_{kind}"),
        };
    }
    match kind {
        "villager_v2" | "npc" => "villager",
        "zombie_villager_v2" => "zombie_villager",
        "zombie_pigman" => "zombified_piglin",
        "evocation_illager" => "evoker",
        "evocation_fang" => "evoker_fangs",
        "xp_orb" => "experience_orb",
        "xp_bottle" => "experience_bottle",
        "ender_crystal" => "end_crystal",
        "eye_of_ender_signal" => "eye_of_ender",
        "fireworks_rocket" => "firework_rocket",
        "fishing_hook" => "fishing_bobber",
        "thrown_trident" => "trident",
        "tropicalfish" => "tropical_fish",
        "wind_charge_projectile" => "wind_charge",
        "breeze_wind_charge_projectile" => "breeze_wind_charge",
        "wither_skull_dangerous" => "wither_skull",
        "tripod_camera" => "armor_stand",
        "frostbite" => "stray",
        "ice_ball" => "snowball",
        other => other,
    }
    .to_owned()
}
/// minecraft:generic among the damage types.
const DAMAGE: u8 = 18;
/// Metadata that decides what an entity is drawn as.
#[derive(Default)]
struct Look {
    variant: i64,
    pattern: i64,
    colors: [i64; 2],
    owner: Option<u64>,
}
impl Look {
    fn read(c: &mut Cursor) -> Result<Self> {
        c.take(4)?; // Body yaw.
        for _ in 0..c.uv()? {
            c.blob()?;
            c.take(12)?;
        }
        let mut look = Self::default();
        metadata(c, |key, value| {
            match key {
                2 => look.variant = value,
                3 => look.colors[0] = value,
                5 => look.owner = Some(zigzag(value)),
                43 => look.pattern = value,
                82 => look.colors[1] = value,
                _ => {}
            }
            Ok(())
        })?;
        Ok(look)
    }
    // Java keeps size, pattern and both colours of a tropical fish in one number.
    fn fish(&self) -> u32 {
        let part = |v: i64, max| v.clamp(0, max) as u32;
        part(self.variant, 1)
            | part(self.pattern, 5) << 8
            | part(self.colors[0], 15) << 16
            | part(self.colors[1], 15) << 24
    }
}
fn zigzag(v: i64) -> u64 {
    ((v << 1) ^ (v >> 63)) as u64
}
/// The block a painting hangs at. Bedrock gives its middle; in Java, one of an even size
/// reaches half a block further to the left of who looks out of it, and up.
fn painting_block(middle: [f32; 3], side: usize, width: u32, height: u32) -> [i32; 3] {
    let left = [(1., 0.), (0., 1.), (-1., 0.), (0., -1.)][side];
    let half = |size: u32| if size.is_multiple_of(2) { 0.5 } else { 0. };
    [
        middle[0] - left.0 * half(width),
        middle[1] - half(height),
        middle[2] - left.1 * half(width),
    ]
    .map(|v| v.floor() as i32)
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
                    lift: EYES,
                    turn: 0.,
                    fangs: false,
                }
                .movement(w, dim, false)?;
            }
            return Ok(());
        }
        if id == 22 {
            return self.painting(w, &mut c);
        }
        if id == 27 {
            let rid = long(&mut c)?;
            let (id, fangs) = match self.by_runtime.get(&rid) {
                Some(a) => (a.id, a.fangs),
                None if Some(rid) == self.local => (1, false),
                None => return Ok(()),
            };
            match c.byte()? {
                // Hurt: the red flash and the sound. What did it is not known.
                2 => {
                    let mut p = vec![25];
                    var(id, &mut p);
                    p.extend([DAMAGE, 0, 0, 0]);
                    action(w, 1, &p)?;
                }
                // Death, and the bite of evoker fangs: without it they are not drawn.
                event @ (3 | 4) if event == 3 || fangs => {
                    let mut p = vec![34];
                    p.extend(id.to_be_bytes());
                    p.push(event);
                    action(w, 1, &p)?;
                }
                _ => {}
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
            let pos = [float(&mut c)?, float(&mut c)?, float(&mut c)?];
            c.take(12)?;
            let rot = if id == 15 {
                [0.; 3]
            } else {
                [float(&mut c)?, float(&mut c)?, float(&mut c)?]
            };
            let look = if id == 13 {
                Look::read(&mut c)?
            } else {
                Look::default()
            };
            let name = java_name(kind, look.variant);
            let Some(type_id) = type_id(&name) else {
                self.skipped += 1;
                return Ok(());
            };
            let data = match name.as_str() {
                "falling_block" => {
                    crate::mapping::lookup(look.variant as i32).map_or(0, |pair| pair.0.into())
                }
                // Java removes a bobber whose angler it does not know.
                "fishing_bobber" => match look.owner.and_then(|o| self.angler(o)) {
                    Some(angler) => angler,
                    None => {
                        self.skipped += 1;
                        return Ok(());
                    }
                },
                _ => 0,
            };
            let boat = name.ends_with("_boat") || name.ends_with("_raft");
            self.next += 1;
            let actor = Actor {
                id: self.next + 1,
                pos,
                rot,
                player,
                lift: match name.as_str() {
                    "player" => EYES,
                    "falling_block" | "tnt" => 0.49,
                    "item" => 0.125,
                    _ if boat => 0.375,
                    _ if name.ends_with("minecart") => 0.35 - 0.0625, // On a rail.
                    _ => 0.,
                },
                turn: if boat { -90. } else { 0. },
                fangs: name == "evoker_fangs",
            };
            let mut p = vec![1];
            var(actor.id, &mut p);
            p.extend(uuid);
            var(type_id, &mut p);
            actor.position(&mut p);
            p.push(0);
            for (i, value) in rot.into_iter().enumerate() {
                let turn = if i == 0 { 0. } else { actor.turn };
                p.push(((value + turn) * 256. / 360.).floor() as i32 as u8)
            }
            var(data, &mut p);
            action(w, 1, &p)?;
            if name == "tropical_fish" {
                let mut p = vec![101];
                var(actor.id, &mut p);
                p.extend([17, 1]);
                var(look.fish(), &mut p);
                p.push(255);
                action(w, 1, &p)?;
            }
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
            lift: EYES,
            turn: 0.,
            fangs: false,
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
    /// The Java entity of a player, given by unique ID.
    fn angler(&self, unique: u64) -> Option<u32> {
        if Some(unique) == self.local_unique {
            return Some(1);
        }
        let actor = self.by_runtime.get(self.by_unique.get(&unique)?)?;
        actor.player.then_some(actor.id)
    }
    fn painting(&mut self, w: &mut impl Write, c: &mut Cursor) -> Result<()> {
        let unique = long(c)?;
        let rid = long(c)?;
        let middle = [float(c)?, float(c)?, float(c)?];
        let side = c.sv()? as usize & 3;
        let plain = |s: &str| s.replace('_', "").to_ascii_lowercase();
        let title = plain(text(c)?);
        self.by_unique.insert(unique, rid);
        self.remove(w, rid)?;
        let found = include_str!("../data/paintings.txt")
            .lines()
            .enumerate()
            .find_map(|(i, row)| {
                let mut fields = row.split(' ');
                (plain(fields.next()?) == title).then_some(())?;
                let mut size = || fields.next()?.parse::<u32>().ok();
                Some((i as u32, size()?, size()?))
            });
        let Some((variant, width, height)) = found else {
            self.skipped += 1;
            return Ok(());
        };
        let pos = painting_block(middle, side, width, height).map(|v| v as f32);
        self.next += 1;
        let actor = Actor {
            id: self.next + 1,
            pos,
            rot: [0.; 3],
            player: false,
            lift: 0.,
            turn: 0.,
            fangs: false,
        };
        let mut p = vec![1];
        var(actor.id, &mut p);
        p.extend(b"BeousMob");
        p.extend(unique.to_be_bytes());
        var(94, &mut p);
        actor.position(&mut p);
        // South, west, north, east: Java counts them from 2, north first.
        p.extend([0, 0, 0, 0, [3, 4, 2, 5][side]]);
        action(w, 1, &p)?;
        let mut p = vec![101];
        var(actor.id, &mut p);
        p.extend([9, 34]);
        var(variant + 1, &mut p);
        p.push(255);
        self.by_runtime.insert(rid, actor);
        action(w, 1, &p)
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
        lift: EYES,
        turn: 0.,
        fangs: false,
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
/// Reads entity metadata and hands over the whole numbers in it.
fn metadata(c: &mut Cursor, mut number: impl FnMut(u32, i64) -> Result<()>) -> Result<()> {
    let n = c.uv()?;
    if n > 4096 {
        return Err(invalid("player metadata size"));
    }
    for _ in 0..n {
        let key = c.uv()?;
        let ty = c.uv()?;
        c.byte()?;
        match ty {
            0 => number(key, c.byte()?.into())?,
            1 => number(
                key,
                i16::from_le_bytes(c.take(2)?.try_into().unwrap()).into(),
            )?,
            2 => number(key, c.sv()?.into())?,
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
                number(key, (raw >> 1) as i64 ^ -((raw & 1) as i64))?;
            }
            8 => {
                c.take(12)?;
            }
            _ => return Err(invalid("unrecognized metadata type")),
        }
    }
    Ok(())
}
fn player_data(w: &mut impl Write, id: u32, c: &mut Cursor) -> Result<u64> {
    metadata(c, |key, value| {
        if key == 0 {
            flags(w, id, zigzag(value))?;
        }
        Ok(())
    })?;
    for _ in 0..c.uv()? {
        c.uv()?;
        c.sv()?;
    }
    for _ in 0..c.uv()? {
        c.uv()?;
        c.take(4)?;
    }
    let uid = i64::from_le_bytes(c.take(8)?.try_into().unwrap());
    Ok(zigzag(uid))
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
#[test]
fn every_entity_name_exists_in_java() {
    for variant in 0..11 {
        for kind in ["boat", "chest_boat"] {
            let name = java_name(kind, variant);
            assert!(type_id(&name).is_some(), "{name}");
        }
    }
    for kind in "npc evocation_fang xp_bottle eye_of_ender_signal fishing_hook thrown_trident \
        tropicalfish wind_charge_projectile breeze_wind_charge_projectile wither_skull_dangerous \
        tripod_camera frostbite ice_ball zombie_pigman villager_v2 falling_block painting"
        .split_whitespace()
    {
        assert!(type_id(&java_name(kind, 0)).is_some(), "{kind}");
    }
}
#[test]
fn paintings_hang_where_java_centres_them() {
    // A single block keeps its place whichever way it faces.
    assert_eq!(painting_block([2.5, 70.5, -2.97], 0, 1, 1), [2, 70, -3]);
    assert_eq!(painting_block([2.03, 70.5, 8.5], 3, 1, 1), [2, 70, 8]);
    // Four by four around the corner (10, 70): Java starts one further from the left end.
    assert_eq!(painting_block([10., 70., 4.03], 0, 4, 4), [9, 69, 4]);
    assert_eq!(painting_block([10., 70., 4.97], 2, 4, 4), [10, 69, 4]);
    assert_eq!(painting_block([4.97, 70., 10.], 1, 4, 4), [4, 69, 9]);
    assert_eq!(painting_block([4.03, 70., 10.], 3, 4, 4), [4, 69, 10]);
}
#[test]
fn a_bobber_needs_its_angler() {
    let mut body = vec![4, 9];
    string("minecraft:fishing_hook", &mut body);
    body.extend([0; 40]);
    body.extend([0, 1, 5, 7, 0, 14]); // No attributes; the owner is 7.
    let mut actors = Actors::default();
    let mut out = vec![];
    actors.packet(&mut out, 0, 13, &body).unwrap();
    assert!(out.is_empty() && actors.skipped == 1);
    actors.local_unique = Some(14);
    actors.packet(&mut out, 0, 13, &body).unwrap();
    assert_eq!(out.last(), Some(&1));
}
