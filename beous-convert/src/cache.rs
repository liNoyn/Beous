//! Keep sections packed until a block edit needs random access.
use crate::{
    brec::{Cursor, Result, invalid},
    java, mapping,
};

#[derive(Default)]
pub struct Section {
    packed: Vec<u8>,
    cells: Option<Box<[u16; 4096]>>,
    water: Option<Box<[u64; 64]>>,
}
impl Section {
    pub fn store(&self, out: &mut Vec<u8>) {
        if let (Some(cells), Some(water)) = (&self.cells, &self.water) {
            out.extend(u16::MAX.to_le_bytes());
            for v in cells.iter() {
                out.extend(v.to_le_bytes())
            }
            for v in water.iter() {
                out.extend(v.to_le_bytes())
            }
        } else {
            out.extend((self.packed.len() as u16).to_le_bytes());
            out.extend(&self.packed);
        }
    }
    pub fn load(c: &mut Cursor) -> Result<Self> {
        let size = u16::from_le_bytes(c.take(2)?.try_into().unwrap());
        if size != u16::MAX {
            return Ok(Self::new(c.take(size as usize)?.to_vec()));
        }
        let mut cells = Box::new([0; 4096]);
        let mut water = Box::new([0; 64]);
        for v in cells.iter_mut() {
            *v = u16::from_le_bytes(c.take(2)?.try_into().unwrap())
        }
        for v in water.iter_mut() {
            *v = u64::from_le_bytes(c.take(8)?.try_into().unwrap())
        }
        Ok(Self {
            packed: vec![],
            cells: Some(cells),
            water: Some(water),
        })
    }
    pub fn new(packed: Vec<u8>) -> Self {
        Self {
            packed,
            ..Self::default()
        }
    }
    pub fn states(&self) -> Result<Box<[u16; 4096]>> {
        if let Some(cells) = &self.cells {
            return Ok(cells.clone());
        }
        let mut cells = Box::new([0; 4096]);
        if !self.packed.is_empty() {
            let mut c = Cursor(&self.packed);
            c.take(4)?;
            let bits = c.byte()? as usize;
            if bits == 0 {
                cells.fill(c.uv()? as u16)
            } else {
                let mut palette = vec![];
                if bits <= 8 {
                    for _ in 0..c.uv()? {
                        palette.push(c.uv()? as u16)
                    }
                }
                for group in cells.chunks_mut(64 / bits) {
                    let mut word = u64::from_be_bytes(c.take(8)?.try_into().unwrap());
                    for cell in group {
                        let v = (word & ((1 << bits) - 1)) as u16;
                        *cell = if bits == 16 {
                            v
                        } else {
                            *palette
                                .get(v as usize)
                                .ok_or_else(|| invalid("cached palette index"))?
                        };
                        word >>= bits;
                    }
                }
            }
        }
        Ok(cells)
    }
    fn unpack(&mut self) -> Result<()> {
        if self.cells.is_some() {
            return Ok(());
        }
        let cells = self.states()?;
        let mut water = Box::new([0u64; 64]);
        for (i, &v) in cells.iter().enumerate() {
            if mapping::water_pair(v).0 != v {
                water[i / 64] |= 1 << (i % 64)
            }
        }
        self.water = Some(water);
        self.cells = Some(cells);
        self.packed.clear();
        Ok(())
    }
    pub fn cell(&mut self, i: usize) -> Result<u16> {
        self.unpack()?;
        Ok(self.cells.as_ref().unwrap()[i])
    }
    pub fn edit(&mut self, i: usize, layer: u32, pair: (u16, u16)) -> Result<u16> {
        self.unpack()?;
        let water = &mut self.water.as_mut().unwrap()[i / 64];
        let flag = 1u64 << (i % 64);
        let cell = &mut self.cells.as_mut().unwrap()[i];
        let (dry, wet) = if layer == 1 {
            if (89..=104).contains(&pair.0) {
                *water |= flag
            } else {
                *water &= !flag
            }
            if *cell == 89 && *water & flag == 0 {
                (0, 89)
            } else {
                mapping::water_pair(*cell)
            }
        } else if pair.0 == 0 {
            (0, 89)
        } else {
            pair
        };
        *cell = if *water & flag == 0 { dry } else { wet };
        Ok(*cell)
    }
    pub fn write(&self, out: &mut Vec<u8>) {
        if let Some(cells) = &self.cells {
            java::encode(cells, out)
        } else {
            out.extend(&self.packed)
        }
    }
}
#[test]
fn edits_survive_resend() {
    let mut cells = [1; 4096];
    cells[31] = 0;
    let mut bytes = vec![];
    java::encode(&cells, &mut bytes);
    let mut section = Section::new(bytes);
    assert_eq!(section.edit(31, 1, (89, 89)).unwrap(), 89);
    assert_eq!(section.edit(31, 1, (0, 0)).unwrap(), 0);
    section.edit(32, 0, (2, 2)).unwrap();
    let mut out = vec![];
    section.write(&mut out);
    let mut replay = Section::new(out);
    replay.unpack().unwrap();
    assert_eq!(replay.cells.unwrap()[30..33], [1, 0, 2]);
}
