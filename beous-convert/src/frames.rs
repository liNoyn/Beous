//! Item frames: blocks in Bedrock, entities in Java.
use crate::{
    block_entity,
    brec::Result,
    flashback::action,
    java::var,
    terrain::{Layer, Pos},
};
use std::{collections::HashMap, sync::OnceLock};

type At = [i32; 3];
/// Glowing, and the side it faces, which both editions number alike.
type Kind = (bool, u8);
/// What hangs in it, encoded for Java, and its eighths of a turn.
type Content = (Vec<u8>, u32);

struct Frame {
    entity: u32,
    kind: Kind,
    content: Content,
}
#[derive(Default)]
pub struct Frames {
    placed: HashMap<At, Frame>,
    // Contents that came before the frame itself.
    early: HashMap<At, Content>,
}
fn kind(id: i32) -> Option<Kind> {
    static TABLE: OnceLock<HashMap<i32, Kind>> = OnceLock::new();
    TABLE
        .get_or_init(|| {
            include_str!("../data/frames.txt")
                .lines()
                .map(|row| {
                    let mut fields = row.split(' ').map(|v| v.parse::<u32>().unwrap());
                    let mut next = || fields.next().unwrap();
                    (next() as i32, (next() == 1, next() as u8))
                })
                .collect()
        })
        .get(&id)
        .copied()
}
fn empty() -> Content {
    (vec![0], 0)
}
fn show(out: &mut Vec<u8>, entity: u32, (stack, turn): &Content) -> Result<()> {
    let mut p = vec![101];
    var(entity, &mut p);
    p.extend([9, 7]);
    p.extend(stack);
    p.extend([10, 1]);
    var(*turn, &mut p);
    p.push(255);
    action(out, 1, &p)
}
impl Frames {
    pub fn clear(&mut self) {
        self.placed.clear();
        self.early.clear();
    }
    fn remove(&mut self, out: &mut Vec<u8>, at: At) -> Result<()> {
        if let Some(frame) = self.placed.remove(&at) {
            let mut p = vec![78, 1];
            var(frame.entity, &mut p);
            action(out, 1, &p)?;
        }
        Ok(())
    }
    /// A block came to be here, be it a frame or anything else.
    pub fn block(&mut self, out: &mut Vec<u8>, next: &mut u32, at: At, id: i32) -> Result<()> {
        let kind = kind(id);
        if self.placed.get(&at).map(|f| f.kind) == kind {
            return Ok(());
        }
        self.remove(out, at)?;
        let Some((glow, facing)) = kind else {
            return Ok(());
        };
        *next += 1;
        let entity = *next + 1;
        let mut p = vec![1];
        var(entity, &mut p);
        p.extend(b"BeousItemFrm");
        p.extend(entity.to_be_bytes());
        var(if glow { 61 } else { 74 }, &mut p);
        for v in at {
            p.extend(f64::from(v).to_be_bytes());
        }
        p.extend([0, 0, 0, 0, facing]);
        action(out, 1, &p)?;
        let content = self.early.remove(&at).unwrap_or_else(empty);
        if content != empty() {
            show(out, entity, &content)?;
        }
        self.placed.insert(
            at,
            Frame {
                entity,
                kind: (glow, facing),
                content,
            },
        );
        Ok(())
    }
    /// Block entities: what the frames among them hold.
    pub fn contents(&mut self, out: &mut Vec<u8>, bytes: &[u8]) -> Result<()> {
        block_entity::frames(bytes, |at, content| {
            match self.placed.get_mut(&at) {
                Some(frame) if frame.content != content => {
                    show(out, frame.entity, &content)?;
                    frame.content = content;
                }
                Some(_) => {}
                None => {
                    self.early.insert(at, content);
                }
            }
            Ok(())
        })
    }
    /// A whole section came, or came again.
    pub fn section(
        &mut self,
        out: &mut Vec<u8>,
        next: &mut u32,
        pos: Pos,
        layers: &[Layer],
        bytes: &[u8],
    ) -> Result<()> {
        let mut here = vec![];
        if let Some(layer) = layers.first() {
            let kinds: Vec<_> = layer.ids.iter().map(|&id| kind(id)).collect();
            if kinds.iter().any(Option::is_some) {
                for (i, &index) in layer.indices.iter().enumerate() {
                    if kinds[index as usize].is_some() {
                        let [x, y, z] = [i >> 8, i & 15, (i >> 4) & 15].map(|v| v as i32);
                        here.push((
                            [pos.x * 16 + x, pos.y * 16 + y, pos.z * 16 + z],
                            layer.ids[index as usize],
                        ));
                    }
                }
            }
        }
        let gone: Vec<_> = self
            .placed
            .keys()
            .filter(|at| {
                at.map(|v| v >> 4) == [pos.x, pos.y, pos.z] && !here.iter().any(|(p, _)| p == *at)
            })
            .copied()
            .collect();
        for at in gone {
            self.remove(out, at)?;
        }
        if here.is_empty() {
            return Ok(());
        }
        for (at, id) in here {
            self.block(out, next, at, id)?;
        }
        self.contents(out, bytes)
    }
}

#[test]
fn a_frame_follows_its_block_and_keeps_early_contents() {
    let row = include_str!("../data/frames.txt").lines().next().unwrap();
    let id = row.split(' ').next().unwrap().parse::<u32>().unwrap() as i32;
    let air = -604749536;
    let mut frames = Frames::default();
    let (mut out, mut next) = (vec![], 0);
    let at = [-3, 70, 5];
    frames.block(&mut out, &mut next, at, air).unwrap();
    assert!(out.is_empty());
    let mut nbt =
        b"\x0a\0\x08\x02id\x09ItemFrame\x03\x01x\x05\x03\x01y\x8c\x01\x03\x01z\x0a".to_vec();
    nbt.extend(b"\x05\x0cItemRotation\0\0\x34\x43"); // 180 degrees
    nbt.extend(b"\x0a\x04Item\x08\x04Name\x0fminecraft:clock\x01\x05Count\x01\0\0");
    frames.contents(&mut out, &nbt).unwrap();
    assert!(out.is_empty());
    frames.block(&mut out, &mut next, at, id).unwrap();
    assert_eq!(next, 1);
    assert_eq!(&out[out.len() - 4..], &[10, 1, 4, 255]);
    // The same again changes nothing.
    out.clear();
    frames.block(&mut out, &mut next, at, id).unwrap();
    frames.contents(&mut out, &nbt).unwrap();
    assert!(out.is_empty());
    frames.block(&mut out, &mut next, at, air).unwrap();
    assert_eq!(out, [1, 0, 0, 0, 3, 78, 1, 2]);
    // A section without it takes it away as well.
    frames.block(&mut out, &mut next, at, id).unwrap();
    out.clear();
    let pos = Pos {
        dim: 0,
        x: -1,
        y: 4,
        z: 0,
    };
    frames.section(&mut out, &mut next, pos, &[], &[]).unwrap();
    assert_eq!(out, [1, 0, 0, 0, 3, 78, 1, 3]);
}
