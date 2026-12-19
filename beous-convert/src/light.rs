//! Reconstruct column heights and light from Java block states, including the two
//! extra lighting sections. Neighboring chunks may not have arrived yet.
use crate::{
    brec::Result,
    cache::Section,
    java::{pack, var},
};
use std::collections::{BTreeMap, VecDeque};
const TABLE: &[u8] = include_bytes!("../data/light.bin");
const TYPES: [u8; 3] = [1, 4, 5];
pub struct Column {
    containers: Vec<(u8, i16, u8)>,
    heights: [[u16; 256]; 3],
    sky: Vec<u8>,
    block: Vec<u8>,
}
impl Column {
    pub fn compute(
        sections: &BTreeMap<i32, Section>,
        bottom: i32,
        count: i32,
        has_sky: bool,
    ) -> Result<Self> {
        let size = count as usize * 4096;
        let mut column = Self {
            containers: vec![],
            heights: [[0; 256]; 3],
            sky: vec![0; size + 8192],
            block: vec![0; size + 8192],
        };
        let mut cost = vec![1u8; size];
        let mut exposed = [has_sky; 256];
        if has_sky {
            column.sky[size + 4096..].fill(15)
        }
        for sy in (0..count).rev() {
            let Some(section) = sections.get(&(sy + bottom)) else {
                if has_sky {
                    for cell in column.sky[4096 * (sy as usize + 1)..4096 * (sy as usize + 2)]
                        .chunks_mut(256)
                    {
                        for (v, &lit) in cell.iter_mut().zip(&exposed) {
                            *v = if lit { 15 } else { 0 }
                        }
                    }
                }
                continue;
            };
            let cells = section.states()?;
            for i in (0..4096).rev() {
                let idx = sy as usize * 4096 + i;
                let xz = i & 255;
                let id = cells[i] as usize * 2;
                let kind = crate::block_entity::kind(cells[i]);
                if kind != 0 {
                    let xz = ((xz & 15) << 4) | (xz >> 4);
                    column.containers.push((
                        xz as u8,
                        ((sy + bottom) * 16 + (i >> 8) as i32) as i16,
                        kind,
                    ));
                }
                let light = TABLE[id];
                let flags = TABLE[id + 1];
                for (map, ty) in column.heights.iter_mut().zip(TYPES) {
                    if map[xz] == 0 && flags & (2 << ty) != 0 {
                        map[xz] = (idx / 256 + 1) as u16;
                    }
                }
                cost[idx] = (light >> 4).max(1);
                column.block[idx + 4096] = light & 15;
                if exposed[xz] {
                    exposed[xz] = flags & 1 != 0;
                    if exposed[xz] {
                        column.sky[idx + 4096] = 15;
                    }
                }
            }
        }
        if has_sky {
            for (xz, &lit) in exposed.iter().enumerate() {
                let mut incoming = 15u8;
                for y in (0..size / 256).rev() {
                    let i = y * 256 + xz;
                    if column.sky[4096 + i] == 15 {
                        continue;
                    }
                    incoming = incoming.saturating_sub(cost[i]);
                    column.sky[4096 + i] = incoming;
                    if incoming == 0 {
                        break;
                    }
                }
                if lit {
                    for y in 0..16 {
                        column.sky[xz + 256 * y] = 15
                    }
                }
            }
            spread(&mut column.sky[4096..4096 + size], &cost, true);
        }
        spread(&mut column.block[4096..4096 + size], &cost, false);
        Ok(column)
    }
    pub fn block_entities(&self, out: &mut Vec<u8>) {
        var(self.containers.len() as u32, out);
        for &(xz, y, kind) in &self.containers {
            out.push(xz);
            out.extend(y.to_be_bytes());
            // Empty network NBT compound: no item contents are exposed.
            out.extend([kind - 1, 10, 0]);
        }
    }
    pub fn heights(&self, out: &mut Vec<u8>) {
        out.push(3);
        for (ty, map) in TYPES.into_iter().zip(&self.heights) {
            out.extend([ty, 37]);
            pack(map, 9, out)
        }
    }
    pub fn write(&self, out: &mut Vec<u8>) {
        let sections = self.sky.len() / 4096;
        let full = (1u32 << sections) - 1;
        let masks = [&self.sky, &self.block].map(|v| {
            v.chunks(4096).enumerate().fold(0u32, |m, (i, section)| {
                m | (u32::from(section.iter().any(|&v| v != 0)) << i)
            })
        });
        for mask in [masks[0], masks[1], full ^ masks[0], full ^ masks[1]] {
            let n = (32 - mask.leading_zeros()).div_ceil(8);
            out.push(n as u8);
            out.extend(&mask.to_le_bytes()[..n as usize]);
        }
        for (v, mask) in [&self.sky, &self.block].into_iter().zip(masks) {
            var(mask.count_ones(), out);
            for (i, s) in v.chunks(4096).enumerate() {
                if mask & (1 << i) != 0 {
                    var(2048, out);
                    out.extend(s.as_chunks::<2>().0.iter().map(|[lo, hi]| lo | (hi << 4)));
                }
            }
        }
    }
}
fn spread(values: &mut [u8], cost: &[u8], sky: bool) {
    let n = values.len();
    let mut q = VecDeque::new();
    for (i, &v) in values.iter().enumerate() {
        if v < 2 {
            continue;
        }
        if !sky
            || (i & 15 != 0 && values[i - 1] + 1 < v)
            || (i & 15 != 15 && values[i + 1] + 1 < v)
            || (i & 240 != 0 && values[i - 16] + 1 < v)
            || (i & 240 != 240 && values[i + 16] + 1 < v)
        {
            q.push_back(i)
        }
    }
    while let Some(i) = q.pop_front() {
        let v = values[i];
        let mut visit = |j: usize| {
            let next = v.saturating_sub(cost[j]);
            if next > values[j] {
                values[j] = next;
                if next > 1 {
                    q.push_back(j)
                }
            }
        };
        if i & 15 != 0 {
            visit(i - 1)
        }
        if i & 15 != 15 {
            visit(i + 1)
        }
        if i & 240 != 0 {
            visit(i - 16)
        }
        if i & 240 != 240 {
            visit(i + 16)
        }
        if i >= 256 {
            visit(i - 256)
        }
        if i + 256 < n {
            visit(i + 256)
        }
    }
}
#[test]
fn roof_and_torch() {
    let mut blocks = [0u16; 4096];
    blocks[8 * 256..9 * 256].fill(1);
    blocks[0] = 4926;
    let mut bytes = vec![];
    crate::java::encode(&blocks, &mut bytes);
    let data = BTreeMap::from([(0, Section::new(bytes))]);
    let col = Column::compute(&data, 0, 1, true).unwrap();
    assert_eq!(col.heights[1], [9; 256]);
    assert_eq!(col.sky[4096 + 9 * 256], 15);
    assert_eq!(col.sky[4096 + 7 * 256], 0);
    assert_eq!(col.block[4096], 14);
    assert_eq!(col.block[4097], 13);
    assert_eq!(col.block[4096 + 9 * 256], 0);
    assert_eq!(col.block[4096 + 15], 0);
}
