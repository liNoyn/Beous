use crate::brec::{Cursor, Result, invalid};
pub struct Layer {
    pub ids: Vec<i32>,
    // Bedrock order: x, z, y (y varies fastest).
    pub indices: Box<[u16; 4096]>,
}
fn palette(c: &mut Cursor) -> Result<Layer> {
    let header = c.byte()?;
    if header & 1 == 0 {
        return Err(invalid("persistent NBT block palette unsupported"));
    }
    read_storage(c, header >> 1)
}
fn read_storage(c: &mut Cursor, width: u8) -> Result<Layer> {
    let bits = usize::from(width);
    if bits == 0 {
        return Ok(Layer {
            ids: vec![c.sv()?],
            indices: Box::new([0; 4096]),
        });
    }
    if !matches!(bits, 1..=6 | 8 | 16) {
        return Err(invalid("invalid bit width"));
    }
    let per = 32 / bits;
    let words = c.take(4096usize.div_ceil(per) * 4)?;
    let count = c.sv()?;
    if !(1..=4096).contains(&count) {
        return Err(invalid("invalid palette length"));
    }
    let ids = (0..count).map(|_| c.sv()).collect::<Result<Vec<_>>>()?;
    let mut indices = Box::new([0u16; 4096]);
    for (word, chunk) in words.as_chunks::<4>().0.iter().zip(indices.chunks_mut(per)) {
        let mut value = u32::from_le_bytes(*word);
        for entry in chunk {
            let index = value & ((1 << bits) - 1);
            if index >= count as u32 {
                return Err(invalid("palette index out of bounds"));
            }
            *entry = index as u16;
            value >>= bits;
        }
    }
    Ok(Layer { ids, indices })
}
#[derive(Clone, Copy, Debug)]
pub struct Pos {
    pub dim: i32,
    pub x: i32,
    pub y: i32,
    pub z: i32,
}
fn section(c: &mut Cursor, y: i32) -> Result<Vec<Layer>> {
    let count = match c.byte()? {
        1 => 1,
        8 => c.byte()?,
        9 => {
            let n = c.byte()?;
            if c.byte()? as i8 as i32 != y {
                return Err(invalid("section Y mismatch"));
            }
            n
        }
        _ => return Err(invalid("unsupported section version")),
    };
    if count > 2 {
        return Err(invalid("too many block layers"));
    }
    (0..count).map(|_| palette(c)).collect()
}
pub fn decode(
    id: u32,
    body: &[u8],
    mut emit: impl FnMut(Pos, Vec<Layer>, &[u8]) -> Result<()>,
) -> Result<Vec<Vec<u8>>> {
    let mut biomes: Vec<Vec<u8>> = Vec::new();
    let mut c = Cursor(body);
    match id {
        58 => {
            let (x, z, dim) = (c.sv()?, c.sv()?, c.sv()?);
            let n = c.uv()?;
            if c.flag()? {
                c.sv()?;
            }
            if c.flag()? || c.uv()? != 0 {
                return Err(invalid("cached LevelChunk"));
            }
            let mut payload = Cursor(c.blob()?);
            c.flag()?;
            let (bottom, height) = match dim {
                0 => (-4, 24),
                1 => (0, 8),
                2 => (0, 16),
                _ => return Err(invalid("unknown dimension")),
            };
            if n > height {
                return Err(invalid("too many sections"));
            }
            // Inline LevelChunk puts all block entities after the biome palettes.
            let mut inline = Vec::with_capacity(n as usize);
            for y in bottom..bottom + n as i32 {
                inline.push((y, section(&mut payload, y)?));
            }
            for _ in 0..height {
                let width = payload.byte()? >> 1;
                let encoded = if width == 127 {
                    biomes
                        .last()
                        .ok_or_else(|| invalid("first biome cannot be a reference"))?
                        .clone()
                } else {
                    crate::biome::encode(&read_storage(&mut payload, width)?, dim)
                };
                biomes.push(encoded);
            }
            if payload.byte()? != 0 {
                return Err(invalid("border blocks unsupported"));
            }
            for (y, layers) in inline {
                emit(Pos { dim, x, y, z }, layers, payload.0)?;
            }
        }
        174 => {
            if c.flag()? {
                return Err(invalid("cached SubChunk"));
            }
            let dim = c.sv()?;
            let center = [c.le()?, c.le()?, c.le()?];
            let count = c.uv()?;
            if count as usize > c.0.len() / 9 {
                return Err(invalid("invalid subchunk count"));
            }
            for _ in 0..count {
                let mut xyz = center;
                for coord in &mut xyz {
                    *coord = coord
                        .checked_add(c.byte()? as i8 as i32)
                        .ok_or_else(|| invalid("coordinate overflow"))?
                }
                let [x, y, z] = xyz;
                let status = c.byte()?;
                let data = if c.flag()? { c.blob()? } else { &[] };
                for _ in 0..2 {
                    c.byte()?;
                    if c.flag()? {
                        c.take(272)?;
                    }
                }
                if c.flag()? {
                    return Err(invalid("unexpected blob"));
                }
                let mut section_data = Cursor(data);
                let layers = match status {
                    1 => section(&mut section_data, y)?,
                    6 => vec![],
                    _ => return Err(invalid(format!("subchunk status {status}"))),
                };
                emit(
                    Pos { dim, x, y, z },
                    layers,
                    if status == 1 { section_data.0 } else { &[] },
                )?
            }
        }
        _ => return Ok(biomes),
    }
    c.finish()?;
    Ok(biomes)
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn packing() {
        for bits in [1, 2, 3, 4, 5, 6, 8, 16] {
            let per = 32 / bits;
            let mut b = vec![(2 * bits + 1) as u8];
            for _ in 0..4096usize.div_ceil(per) {
                b.extend(1u32.to_le_bytes())
            }
            b.extend([4, 0, 3]);
            let layer = palette(&mut Cursor(&b)).unwrap();
            assert_eq!(layer.ids, [0, -2]);
            for (i, v) in layer.indices.iter().enumerate() {
                assert_eq!(*v, u16::from(i % per == 0))
            }
            b.truncate(b.len() - 3);
            b.extend([2, 0]);
            assert!(palette(&mut Cursor(&b)).is_err());
        }
    }
}
