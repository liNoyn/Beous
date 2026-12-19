//! Redstone dust that BDS sent without its connections.
//! BDS works them out when a neighbour changes. Dust that was placed last, with no change around it since, goes out as
//! "none" on all four sides (2026-12-19; worked out, even lonely dust is "side" on all four). Only such dust gets
//! Java's own connections here; every other state stays as it was recorded.
use crate::{brec::Result, store::Chunks};
use std::collections::{BTreeSet, HashMap};

// tools/mappings.py, two bytes a state. The first: bits 0-3 what dust connects to (1 dust, 2 repeater north-south,
// 3 repeater east-west, 4 to 9 observer facing north, east, south, west, up, down, 10 any other power source), bit 4
// redstone conductor, bit 5 dust can lie on top. The second: full faces, bits 0-3 north, south, west, east.
const TABLE: &[u8; 131072] = include_bytes!("../data/redstone.bin");
const WIRE: u16 = 5567;
const UP: u16 = 0;
const SIDE: u16 = 1;
const NONE: u16 = 2;
// East, north, south, west: dx, dz, the observer that faces this way, the bit of the neighbour's face on this side,
// the place in the state.
const SIDES: [(i32, i32, u8, u8, u16); 4] = [
    (1, 0, 5, 4, 432),
    (0, -1, 4, 2, 144),
    (0, 1, 6, 1, 3),
    (-1, 0, 7, 8, 1),
];
type Pos = [i32; 3];

fn kind(state: u16) -> u8 {
    TABLE[state as usize * 2] & 15
}
fn conductor(state: u16) -> bool {
    TABLE[state as usize * 2] & 16 != 0
}
fn bare(state: u16) -> bool {
    (WIRE..WIRE + 1296).contains(&state)
        && SIDES
            .iter()
            .all(|&(.., place)| (state - WIRE) / place % 3 == NONE)
}
/// The block at a place, or air where nothing has been recorded.
pub fn cell(chunks: &mut Chunks, [x, y, z]: Pos) -> Result<u16> {
    let key = (x >> 4, z >> 4);
    if !chunks.contains(key) {
        return Ok(0);
    }
    let Some(section) = chunks.get(key)?.sections.get_mut(&(y >> 4)) else {
        return Ok(0);
    };
    section.cell(index([x, y, z]))
}
pub fn put(chunks: &mut Chunks, p: Pos, state: u16) -> Result<()> {
    if let Some(section) = chunks
        .get((p[0] >> 4, p[2] >> 4))?
        .sections
        .get_mut(&(p[1] >> 4))
    {
        section.edit(index(p), 0, (state, state))?;
    }
    Ok(())
}
fn index([x, y, z]: Pos) -> usize {
    (((y & 15) << 8) | ((z & 15) << 4) | (x & 15)) as usize
}

// Java's RedStoneWireBlock: getMissingConnections and getConnectingSide. `at` reads a block next to the dust.
fn connections(mut at: impl FnMut(Pos) -> Result<u16>) -> Result<u16> {
    let mut sides = [NONE; 4];
    let climb = !conductor(at([0, 1, 0])?);
    for (side, (dx, dz, observer, face, _)) in sides.iter_mut().zip(SIDES) {
        let next = at([dx, 0, dz])?;
        if climb && TABLE[next as usize * 2] & 32 != 0 && kind(at([dx, 1, dz])?) == 1 {
            *side = if TABLE[next as usize * 2 + 1] & face != 0 {
                UP
            } else {
                SIDE
            };
            continue;
        }
        let joined = match kind(next) {
            1 | 10 => true,
            2 => dx == 0,
            3 => dz == 0,
            k => k == observer,
        };
        if joined || (!conductor(next) && kind(at([dx, -1, dz])?) == 1) {
            *side = SIDE
        }
    }
    let [east, north, south, west] = sides;
    // A line goes on to the other side; dust on its own is a cross.
    if north == NONE && south == NONE {
        for i in [0, 3] {
            sides[i] = sides[i].min(SIDE)
        }
    }
    if east == NONE && west == NONE {
        for i in [1, 2] {
            sides[i] = sides[i].min(SIDE)
        }
    }
    Ok(sides.iter().zip(SIDES).map(|(v, s)| v * s.4).sum())
}

#[derive(Default)]
pub struct Dust {
    bare: HashMap<(i32, i32), BTreeSet<Pos>>,
}
impl Dust {
    pub fn forget(&mut self, key: (i32, i32), section: Option<i32>) {
        match (section, self.bare.get_mut(&key)) {
            (Some(y), Some(all)) => all.retain(|p| p[1] >> 4 != y),
            (None, _) => {
                self.bare.remove(&key);
            }
            _ => {}
        }
    }
    // A block as it was recorded.
    pub fn note(&mut self, p: Pos, state: u16) {
        let key = (p[0] >> 4, p[2] >> 4);
        if bare(state) {
            self.bare.entry(key).or_default().insert(p);
        } else if let Some(all) = self.bare.get_mut(&key) {
            all.remove(&p);
        }
    }
    pub fn section(&mut self, [cx, cy, cz]: Pos, cells: &[u16; 4096]) {
        self.forget((cx, cz), Some(cy));
        for (i, &state) in cells.iter().enumerate() {
            if bare(state) {
                let i = i as i32;
                self.note(
                    [
                        cx * 16 + (i & 15),
                        cy * 16 + (i >> 8),
                        cz * 16 + (i >> 4 & 15),
                    ],
                    state,
                )
            }
        }
    }
    fn has(&self, p: Pos) -> bool {
        self.bare
            .get(&(p[0] >> 4, p[2] >> 4))
            .is_some_and(|all| all.contains(&p))
    }
    // Works the connections out again. The new state, if it is another one.
    pub fn connect(&self, chunks: &mut Chunks, p: Pos) -> Result<Option<u16>> {
        if !self.has(p) {
            return Ok(None);
        }
        let old = cell(chunks, p)?;
        if kind(old) != 1 {
            return Ok(None);
        }
        let sides = connections(|[x, y, z]| cell(chunks, [p[0] + x, p[1] + y, p[2] + z]))?;
        let new = WIRE + (old - WIRE) / 9 % 16 * 9 + sides;
        if new == old {
            return Ok(None);
        }
        put(chunks, p, new)?;
        Ok(Some(new))
    }
    // The dust whose connections can depend on the block at p.
    pub fn around(&self, [x, y, z]: Pos) -> Vec<Pos> {
        if self.bare.is_empty() {
            return vec![];
        }
        let mut all = vec![[x, y - 1, z], [x, y + 1, z]];
        for (dx, dz, ..) in SIDES {
            all.extend([-1, 0, 1].map(|dy| [x + dx, y + dy, z + dz]))
        }
        all.retain(|&p| self.has(p));
        all
    }
    // After new terrain: its own dust and the dust of the chunks beside it that lies on the border.
    pub fn arrived(
        &self,
        chunks: &mut Chunks,
        touched: &BTreeSet<(i32, i32)>,
    ) -> Result<Vec<(Pos, u16)>> {
        let mut all = BTreeSet::new();
        if !self.bare.is_empty() {
            for &(cx, cz) in touched {
                all.extend(self.bare.get(&(cx, cz)).into_iter().flatten());
                for (dx, dz, ..) in SIDES {
                    let beside = self.bare.get(&(cx + dx, cz + dz)).into_iter().flatten();
                    all.extend(beside.filter(|p| ((p[0] - dx) >> 4, (p[2] - dz) >> 4) == (cx, cz)))
                }
            }
        }
        let mut changed = vec![];
        for p in all {
            if let Some(state) = self.connect(chunks, p)? {
                changed.push((p, state))
            }
        }
        Ok(changed)
    }
}

#[test]
fn shapes() {
    const STONE: u16 = 1;
    let wire = WIRE + 1295; // none everywhere, power 15
    let [cross, line] = [[1, 1, 1, 1], [1, 2, 2, 1]];
    let shape = |blocks: &[(Pos, u16)]| {
        let v = connections(|p| Ok(blocks.iter().find(|b| b.0 == p).map_or(0, |b| b.1))).unwrap();
        SIDES.map(|s| v / s.4 % 3)
    };
    assert!(bare(wire) && bare(WIRE + 2 * (432 + 144 + 3 + 1)) && !bare(WIRE) && !bare(wire - 1));
    assert!(conductor(STONE) && kind(wire) == 1 && kind(0) == 0);
    assert_eq!(shape(&[]), cross);
    assert_eq!(shape(&[([1, 0, 0], wire)]), line);
    assert_eq!(shape(&[([1, 0, 0], wire), ([0, 0, 1], wire)]), [1, 2, 1, 2]);
    // up a block, unless another one covers the dust
    let step = [([1, 0, 0], STONE), ([1, 1, 0], wire)];
    assert_eq!(shape(&step), [0, 2, 2, 1]);
    assert_eq!(shape(&[step[0], step[1], ([0, 1, 0], STONE)]), cross);
    // down past air, not through a block
    assert_eq!(shape(&[([-1, -1, 0], wire)]), line);
    assert_eq!(shape(&[([-1, -1, 0], wire), ([-1, 0, 0], STONE)]), cross);
}

#[test]
fn follows_its_neighbours() {
    let (wire, power) = (WIRE + 2 * (432 + 144 + 3 + 1) + 7 * 9, 7 * 9);
    let cross = WIRE + 432 + 144 + 3 + 1 + power;
    let line = WIRE + 432 + 2 * 144 + 2 * 3 + 1 + power;
    let mut chunks = Chunks::new(1); // every look at a neighbour goes through the disk
    let mut dust = Dust::default();
    let (a, b) = ([15, 64, 3], [16, 64, 3]); // in two chunks
    let mut put = |dust: &mut Dust, p: Pos, state: u16| {
        let column = chunks.get((p[0] >> 4, p[2] >> 4)).unwrap();
        let section = column.sections.entry(p[1] >> 4).or_default();
        section.edit(index(p), 0, (state, state)).unwrap();
        dust.note(p, state);
        let own = dust.connect(&mut chunks, p).unwrap();
        let others = dust.around(p);
        let others = others
            .iter()
            .map(|&q| (q, dust.connect(&mut chunks, q).unwrap()));
        (own, others.collect::<Vec<_>>())
    };
    assert_eq!(put(&mut dust, a, wire), (Some(cross), vec![]));
    assert_eq!(put(&mut dust, b, wire), (Some(line), vec![(a, Some(line))]));
    assert_eq!(put(&mut dust, b, 0), (None, vec![(a, Some(cross))]));
    // Recorded with connections: left as it is.
    assert_eq!(put(&mut dust, a, line), (None, vec![]));
    assert!(dust.around(b).is_empty());
    // The neighbour's chunk arrives later.
    assert_eq!(put(&mut dust, a, wire), (Some(cross), vec![]));
    let mut cells = [0; 4096];
    cells[index(b)] = wire;
    let mut bytes = vec![];
    crate::java::encode(&cells, &mut bytes);
    let column = chunks.get((1, 0)).unwrap();
    column.sections.insert(4, crate::cache::Section::new(bytes));
    dust.section([1, 4, 0], &cells);
    let changed = dust
        .arrived(&mut chunks, &BTreeSet::from([(1, 0)]))
        .unwrap();
    assert_eq!(changed, [(a, line), (b, line)]);
    dust.forget((0, 0), None);
    assert!(!dust.has(a) && dust.has(b));
}
