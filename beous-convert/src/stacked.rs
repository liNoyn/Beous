//! Blocks that Java draws by what is over or under them, where Bedrock works it out itself:
//! - kelp and cave, weeping and twisting vines have one block for the tip and another for the rest,
//! - both halves of a door know the hinge, the side and whether it is open,
//! - grass, podzol and mycelium have white sides under snow.
use crate::{
    brec::Result,
    dust::{cell, put},
    store::Chunks,
};
use std::collections::BTreeSet;

type Pos = [i32; 3];
struct Strand {
    tip: u16, // Age 0. Cave vines have two states an age: with berries, without.
    plant: u16,
    first: u16,
    grows_up: bool,
}
const fn strand(tip: u16, plant: u16, first: u16, grows_up: bool) -> Strand {
    Strand {
        tip,
        plant,
        first,
        grows_up,
    }
}
const STRANDS: [Strand; 4] = [
    strand(18419, 18445, 18419, true),  // kelp
    strand(24334, 24360, 24334, false), // weeping vines
    strand(24361, 24387, 24361, true),  // twisting vines
    strand(33607, 33659, 33606, false), // cave vines; with berries Bedrock has two blocks as well
];
fn strand_of(state: u16) -> Option<&'static Strand> {
    STRANDS
        .iter()
        .find(|s| (s.first..=s.plant).contains(&state))
}
// Grass, podzol, mycelium. The state before is the one under snow.
const BARE: [u16; 3] = [9, 13, 10653];
fn soil(state: u16) -> Option<u16> {
    BARE.into_iter().find(|&b| b == state || b - 1 == state)
}
fn snow(state: u16) -> bool {
    matches!(state, 8589..=8596 | 8598 | 30519) // layers, block, powder snow
}
// Of the 64 states of a door: which side (16), which half (8), hinge (4), open and powered (3).
const UPPER: u16 = 0;
fn door(state: u16) -> Option<(u16, u16)> {
    let row = crate::sounds::moving(state)?;
    (row[5] == 1).then(|| (row[0], state - row[0]))
}
// The state a block should have between these two.
fn piece(state: u16, under: u16, over: u16) -> u16 {
    if let Some(bare) = soil(state) {
        return if snow(over) { bare - 1 } else { bare };
    }
    if let Some((base, v)) = door(state) {
        let other = if v & 8 == UPPER { under } else { over };
        return match door(other) {
            Some((b, o)) if b == base && (o ^ v) & 8 != 0 => {
                let [upper, lower] = if v & 8 == UPPER { [v, o] } else { [o, v] };
                base + (lower & !12 | v & 8 | upper & 4)
            }
            _ => state,
        };
    }
    let Some(s) = strand_of(state) else {
        return state;
    };
    if s.first != s.tip && (state - s.first).is_multiple_of(2) {
        return state;
    }
    let next = if s.grows_up { over } else { under };
    if strand_of(next).is_some_and(|n| n.tip == s.tip) {
        s.plant
    } else if state == s.plant {
        s.tip
    } else {
        state
    }
}
fn depends(state: u16) -> bool {
    soil(state).is_some() || strand_of(state).is_some() || door(state).is_some()
}
// What can be told within a section. Adds the places where another section matters.
pub fn section(at: Pos, cells: &mut [u16; 4096], ends: &mut BTreeSet<Pos>) {
    // Most states are nothing of all this.
    let mut last = (0, false);
    for i in 0..4096 {
        if cells[i] != last.0 {
            last = (cells[i], depends(cells[i]));
        }
        let n = i as i32;
        let [x, y, z] = [n & 15, n >> 8, n >> 4 & 15];
        if y == 0 && snow(cells[i]) || last.1 && (y == 0 || y == 15) {
            ends.insert([at[0] * 16 + x, at[1] * 16 + y, at[2] * 16 + z]);
        }
        if last.1 && y != 0 && y != 15 {
            cells[i] = piece(cells[i], cells[i - 256], cells[i + 256]);
        }
    }
}
// The new state, if the blocks over and under make it another one.
pub fn join(chunks: &mut Chunks, p @ [x, y, z]: Pos) -> Result<Option<u16>> {
    let old = cell(chunks, p)?;
    if !depends(old) {
        return Ok(None);
    }
    let new = piece(
        old,
        cell(chunks, [x, y - 1, z])?,
        cell(chunks, [x, y + 1, z])?,
    );
    if new == old {
        return Ok(None);
    }
    put(chunks, p, new)?;
    Ok(Some(new))
}
// The places whose block can depend on the one at p.
pub fn beside([x, y, z]: Pos) -> [Pos; 2] {
    [[x, y - 1, z], [x, y + 1, z]]
}

#[test]
fn strands() {
    let [kelp, weeping, twisting, cave] = STRANDS.map(|s| (s.tip, s.plant));
    let mut cells = [0; 4096];
    let mut ends = BTreeSet::new();
    for y in 2..6 {
        cells[y * 256] = kelp.0 + 7;
        cells[y * 256 + 1] = weeping.0 + y as u16;
        cells[y * 256 + 2] = twisting.0;
        cells[y * 256 + 3] = cave.0 + 2 * y as u16;
        cells[y * 256 + 4] = cave.0 - 1; // with berries
    }
    cells[256 + 5] = kelp.0;
    cells[2 * 256 + 5] = twisting.0; // another plant on top
    section([0; 3], &mut cells, &mut ends);
    let column = |x: usize| [2, 3, 4, 5].map(|y| cells[y * 256 + x]);
    assert_eq!(column(0), [kelp.1, kelp.1, kelp.1, kelp.0 + 7]);
    assert_eq!(column(1), [weeping.0 + 2, weeping.1, weeping.1, weeping.1]);
    assert_eq!(column(2), [twisting.1, twisting.1, twisting.1, twisting.0]);
    assert_eq!(column(3), [cave.0 + 4, cave.1, cave.1, cave.1]);
    assert_eq!(column(4), [cave.0 - 1; 4]);
    assert_eq!(cells[256 + 5], kelp.0);
    assert!(ends.is_empty());

    // Over the border of two sections, then cut off again.
    let mut chunks = Chunks::new(1);
    for (y, at) in [(3, 15), (4, 0)] {
        let mut cells = [0; 4096];
        cells[at * 256] = kelp.0 + 3;
        section([0, y, 0], &mut cells, &mut ends);
        let mut data = vec![];
        crate::java::encode(&cells, &mut data);
        let column = chunks.get((0, 0)).unwrap();
        column.sections.insert(y, crate::cache::Section::new(data));
    }
    let (low, high) = ([0, 63, 0], [0, 64, 0]);
    assert_eq!(ends, BTreeSet::from([low, high]));
    assert_eq!(join(&mut chunks, low).unwrap(), Some(kelp.1));
    assert_eq!(join(&mut chunks, high).unwrap(), None);
    put(&mut chunks, high, 0).unwrap();
    assert!(beside(high).contains(&low));
    assert_eq!(join(&mut chunks, low).unwrap(), Some(kelp.0));
}
#[test]
fn doors_and_snow() {
    const OAK: u16 = 7243;
    // Bedrock: the hinge is in the upper half, the rest in the lower one.
    let (upper, lower) = (OAK + 4 + 3, OAK + 32 + 8 + 1);
    let whole = 32 + 4 + 1;
    assert_eq!(piece(lower, 1, upper), OAK + whole + 8);
    assert_eq!(piece(upper, lower, 0), OAK + whole);
    assert_eq!(piece(OAK + whole, OAK + whole + 8, 0), OAK + whole);
    // Half a door, or halves of two kinds.
    assert_eq!(piece(upper, 0, lower), upper);
    assert_eq!(piece(lower, 1, 1), lower);
    let iron = (7307..20000).find(|&s| door(s).is_some_and(|d| d.1 == 8));
    assert_eq!(piece(upper, iron.unwrap(), 0), upper);

    for bare in BARE {
        assert_eq!(piece(bare, 1, 8589), bare - 1);
        assert_eq!(piece(bare - 1, 1, 0), bare);
    }
    let mut cells = [0; 4096];
    cells[0] = 8598;
    cells[15 * 256 + 1] = BARE[0];
    let mut ends = BTreeSet::new();
    section([0; 3], &mut cells, &mut ends);
    assert_eq!(ends, BTreeSet::from([[0, 0, 0], [1, 15, 0]]));
}
