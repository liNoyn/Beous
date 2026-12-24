//! Level events, digging, the weather and lids.
use crate::{
    brec::{Cursor, Result, invalid},
    flashback::{action, packed_pos},
    java::var,
    mapping, sounds,
};
use std::{collections::BTreeMap, io::Write};
type Pos = [i32; 3];
pub fn position(c: &mut Cursor) -> Result<[f32; 3]> {
    let mut xyz = [0.; 3];
    for v in &mut xyz {
        *v = f32::from_bits(c.le()? as u32);
        if !v.is_finite() {
            return Err(invalid("invalid effect position"));
        }
    }
    Ok(xyz)
}
pub fn block_pos(xyz: [f32; 3]) -> Pos {
    xyz.map(|n| n.floor() as i32)
}
/// A block being dug.
struct Crack {
    id: u32,
    done: u32, // 65535 is broken.
    speed: u32,
    stage: Option<u8>,
    // Ticks since it was done: the block breaks then, unless the stop was never heard.
    idle: u8,
}
impl Crack {
    fn send(&self, w: &mut impl Write, [x, y, z]: Pos, stage: u8) -> Result<()> {
        let mut p = vec![5];
        var(self.id, &mut p);
        p.extend(packed_pos(x, y, z).to_be_bytes());
        p.push(stage);
        action(w, 1, &p)
    }
}
/// What goes on over several ticks.
#[derive(Default)]
pub struct Effects {
    cracks: BTreeMap<Pos, Crack>,
    next: u32,
    // Rain and thunder, in percent: now and where it goes to.
    sky: [(u8, u8); 2],
}
const RAIN: u8 = 7;
const THUNDER: u8 = 8;
fn game_event(w: &mut impl Write, kind: u8, value: f32) -> Result<()> {
    let mut p = vec![39, kind];
    p.extend(value.to_be_bytes());
    action(w, 1, &p)
}
impl Effects {
    fn turn(&mut self, event: i32) -> bool {
        match event {
            3001 => self.sky[0].1 = 100,
            3002 => self.sky[1].1 = 100,
            3003 => self.sky[0].1 = 0,
            3004 => self.sky[1].1 = 0,
            _ => return false,
        }
        true
    }
    /// Weather from before the replay starts is there at once.
    pub fn forecast(&mut self, c: &mut Cursor) -> Result<()> {
        self.turn(c.sv()?);
        for (now, to) in &mut self.sky {
            *now = *to
        }
        Ok(())
    }
    /// The whole weather, also when it is fine: a seek can come from a storm.
    pub fn weather(&self, w: &mut impl Write) -> Result<()> {
        let [(rain, to), (thunder, _)] = self.sky;
        game_event(w, if rain > 0 || to > 0 { 1 } else { 2 }, 0.)?;
        game_event(w, RAIN, f32::from(rain) / 100.)?;
        game_event(w, THUNDER, f32::from(thunder) / 100.)
    }
    /// The block is no longer being dug: it broke, changed, or the digging stopped.
    pub fn uncrack(&mut self, w: &mut impl Write, at: Pos) -> Result<()> {
        match self.cracks.remove(&at) {
            Some(crack) if crack.stage.is_some() => crack.send(w, at, 255),
            _ => Ok(()),
        }
    }
    /// Another dimension.
    pub fn leave(&mut self) {
        self.cracks.clear()
    }
    pub fn tick(&mut self, w: &mut impl Write) -> Result<()> {
        for (kind, (now, to)) in [RAIN, THUNDER].into_iter().zip(&mut self.sky) {
            if now != to {
                *now = if *now < *to { *now + 1 } else { *now - 1 };
                game_event(w, kind, f32::from(*now) / 100.)?;
            }
        }
        let mut gone = Vec::new();
        for (&p, crack) in &mut self.cracks {
            if crack.done == 65535 {
                crack.idle += 1;
                if crack.idle > 20 {
                    gone.push(p);
                }
                continue;
            }
            crack.done = (crack.done + crack.speed).min(65535);
            let stage = (crack.done * 10 / 65536) as u8;
            if crack.stage != Some(stage) {
                crack.stage = Some(stage);
                crack.send(w, p, stage)?
            }
        }
        for p in gone {
            self.uncrack(w, p)?
        }
        Ok(())
    }
    pub fn level(&mut self, w: &mut impl Write, c: &mut Cursor, ms: u32) -> Result<()> {
        let event = c.sv()?;
        if self.turn(event) {
            return match event {
                // Java drops to no rain, or jumps to full rain, with these.
                3001 | 3003 => self.weather(w),
                _ => Ok(()),
            };
        }
        let xyz = position(c)?;
        let at @ [x, y, z] = block_pos(xyz);
        let data = c.sv()?;
        let data = match event {
            // Bedrock starts with no speed after a stop: nothing is dug then.
            3600 | 3602 if data <= 0 => return self.uncrack(w, at),
            3600 | 3602 => {
                let next = &mut self.next;
                let crack = self.cracks.entry(at).or_insert_with(|| {
                    *next += 1;
                    Crack {
                        id: 0x4000_0000 + *next, // No entity has it.
                        done: 0,
                        speed: 0,
                        stage: None,
                        idle: 0,
                    }
                });
                crack.speed = data.clamp(0, 65535) as u32;
                if event == 3600 {
                    crack.done = 0;
                    crack.idle = 0
                }
                return Ok(());
            }
            3601 => return self.uncrack(w, at),
            2001 => {
                self.uncrack(w, at)?;
                let Some((state, _)) = mapping::lookup(data) else {
                    return Ok(());
                };
                i32::from(state)
            }
            2002 => data & 0xff_ffff, // A broken potion and its colour.
            2025 => {
                // An explosion: one emitter, seen from afar, without spread.
                let mut p = vec![48, 29, 0, 1];
                for v in xyz {
                    p.extend(f64::from(v).to_be_bytes())
                }
                p.extend([0; 12]);
                for _ in 0..3 {
                    p.extend(1f32.to_be_bytes())
                }
                p.extend([0, 0]);
                return action(w, 1, &p);
            }
            _ => {
                return match sounds::of_level(event) {
                    Some(sound) => sound.send(w, xyz, ms),
                    None => Ok(()),
                };
            }
        };
        let mut packet = vec![47];
        packet.extend(event.to_be_bytes());
        packet.extend(packed_pos(x, y, z).to_be_bytes());
        packet.extend(data.to_be_bytes());
        packet.push(0);
        action(w, 1, &packet)
    }
}
/// A chest, an ender chest or a shulker box: how many look into it.
pub fn lid(
    w: &mut impl Write,
    c: &mut Cursor,
    mut at: impl FnMut(Pos) -> Result<u16>,
) -> Result<()> {
    let p @ [x, y, z] = [c.sv()?, c.sv()?, c.sv()?];
    let (kind, count) = (c.sv()?, c.sv()?);
    // Doors, buttons and the like have no lid.
    let row = sounds::moving(at(p)?).filter(|r| r[3] == 0 || crate::block_entity::chest(r[0]));
    let Some(row) = row.filter(|_| kind == 1) else {
        return Ok(());
    };
    let mut packet = vec![7];
    packet.extend(packed_pos(x, y, z).to_be_bytes());
    packet.extend([1, count.clamp(0, 255) as u8]);
    var(row[2].into(), &mut packet);
    action(w, 1, &packet)
}

#[cfg(test)]
fn run(effects: &mut Effects, event: i32, data: i32) -> Vec<u8> {
    let signed = |v: i32, b: &mut Vec<u8>| var(((v << 1) ^ (v >> 31)) as u32, b);
    let mut b = vec![];
    signed(event, &mut b);
    for n in [1.5f32, 70., -2.5] {
        b.extend(n.to_le_bytes())
    }
    signed(data, &mut b);
    let mut out = vec![];
    effects.level(&mut out, &mut Cursor(&b), 0).unwrap();
    out
}
#[cfg(test)]
fn next(effects: &mut Effects) -> Vec<u8> {
    let mut out = vec![];
    effects.tick(&mut out).unwrap();
    out
}
#[test]
fn digging() {
    let mut effects = Effects::default();
    assert!(run(&mut effects, 3600, 6554).is_empty());
    // Broken in ten ticks: a stage each.
    let stages = [(); 12].map(|_| next(&mut effects).last().copied());
    assert_eq!(stages[..9], [1, 2, 3, 4, 5, 6, 7, 8, 9].map(Some));
    assert_eq!(stages[9..], [None; 3]);
    assert_eq!(run(&mut effects, 3601, 0).last(), Some(&255));
    assert!(run(&mut effects, 3601, 0).is_empty());
    assert!(next(&mut effects).is_empty());
}
#[test]
fn rain() {
    let mut effects = Effects::default();
    // Five seconds to come and to go.
    for (code, end) in [(3001, 1f32), (3003, 0.)] {
        assert!(!run(&mut effects, code, 1).is_empty());
        let all: Vec<_> = (0..101).map(|_| next(&mut effects)).collect();
        assert!(all[99].ends_with(&end.to_be_bytes()));
        assert!(all[100].is_empty());
    }
}
#[test]
fn lids() {
    let row = |state| {
        let mut out = vec![];
        lid(&mut out, &mut Cursor(&[2, 4, 6, 2, 2]), |p| {
            assert_eq!(p, [1, 2, 3]);
            Ok(state)
        })
        .unwrap();
        out
    };
    let stone = mapping::lookup(-2144268767).unwrap().0;
    let chest = mapping::lookup(2001328343).unwrap().0;
    let shulker = mapping::lookup(-1647957089).unwrap().0;
    assert!(row(stone).is_empty() && row(7243).is_empty());
    for state in [chest, shulker] {
        assert_eq!(row(state)[14..16], [1, 1]);
    }
}
