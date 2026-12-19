//! Capture only durable player and entity actions for replay seeks.
//! Terrain uses the live section cache, so stale updates and transient effects
//! (swings, sounds, broken-block particles) do not replay on every seek.
use crate::brec::{Cursor, Result, invalid};
use std::{collections::BTreeMap, io::Write};
#[derive(Default)]
pub struct State {
    profiles: BTreeMap<[u8; 16], Vec<u8>>,
    actors: BTreeMap<u32, BTreeMap<u16, Vec<u8>>>,
}
impl State {
    pub fn reset(&mut self) {
        self.profiles.clear();
        self.actors.retain(|&id, _| id == 1);
        if let Some(local) = self.actors.get_mut(&1) {
            local.remove(&999);
        }
    }
    pub fn observe(&mut self, mut data: &[u8]) -> Result<()> {
        while !data.is_empty() {
            let mut c = Cursor(data);
            let kind = c.byte()?;
            let len = u32::from_be_bytes(c.take(4)?.try_into().unwrap()) as usize;
            let mut body = Cursor(c.take(len)?);
            let encoded = &data[..data.len() - c.0.len()];
            data = c.0;
            if kind == 4 {
                body.uv()?;
                body.blob()?;
                body.uv()?;
                let id = body.uv()?;
                self.actors
                    .entry(id)
                    .or_default()
                    .insert(999, encoded.to_vec());
                continue;
            }
            if kind != 1 {
                continue;
            }
            match body.uv()? {
                71 => {
                    body.byte()?;
                    body.uv()?;
                    let uuid = body.take(16)?.try_into().unwrap();
                    self.profiles.insert(uuid, encoded.to_vec());
                }
                78 => {
                    for _ in 0..body.uv()? {
                        let id = body.uv()?;
                        if let Some(actor) = self.actors.remove(&id)
                            && let Some(spawn) = actor.get(&1)
                        {
                            let mut spawn = Cursor(spawn);
                            spawn.take(6)?;
                            spawn.uv()?;
                            let uuid: [u8; 16] = spawn.take(16)?.try_into().unwrap();
                            self.profiles.remove(&uuid);
                        }
                    }
                }
                1 => {
                    let id = body.uv()?;
                    self.actors
                        .insert(id, BTreeMap::from([(1, encoded.to_vec())]));
                }
                101 => {
                    let id = body.uv()?;
                    self.actors
                        .entry(id)
                        .or_default()
                        .insert(100 + u16::from(body.byte()?), encoded.to_vec());
                }
                104 => {
                    let id = body.uv()?;
                    let slot = body.byte()? & 127;
                    self.actors
                        .entry(id)
                        .or_default()
                        .insert(400 + u16::from(slot), encoded.to_vec());
                }
                2 | 25 | 34 | 123 | 127 => {}
                id => return Err(invalid(format!("unclassified entity packet {id}"))),
            }
        }
        Ok(())
    }
    pub fn write(&self, w: &mut impl Write) -> Result<()> {
        for profile in self.profiles.values() {
            w.write_all(profile)?
        }
        for actor in self.actors.values() {
            for packet in actor.values() {
                w.write_all(packet)?
            }
        }
        Ok(())
    }
}
#[test]
fn remove_and_replace() {
    let mut s = State::default();
    let mut raw = vec![];
    let mut spawn = vec![1, 2];
    spawn.extend([0; 16]);
    crate::flashback::action(&mut raw, 1, &spawn).unwrap();
    crate::flashback::action(&mut raw, 1, &[104, 2, 0, 0]).unwrap();
    crate::flashback::action(&mut raw, 1, &[78, 1, 2]).unwrap();
    s.observe(&raw).unwrap();
    assert!(s.actors.is_empty());
}
