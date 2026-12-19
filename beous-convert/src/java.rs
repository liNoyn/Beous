use crate::{mapping, terrain::Layer};
use std::collections::HashMap;
pub fn var(mut n: u32, out: &mut Vec<u8>) {
    while n >= 128 {
        out.push(n as u8 | 128);
        n >>= 7
    }
    out.push(n as u8)
}
const FLUID: &[u8; 8192] = include_bytes!("../data/fluid.bin");
pub fn section(layers: &[Layer], out: &mut Vec<u8>) {
    encode(&states(layers), out);
}
pub fn states(layers: &[Layer]) -> [u16; 4096] {
    let mut states = [0u16; 4096];
    if let Some(base) = layers.first() {
        let palette: Vec<_> = base
            .ids
            .iter()
            .map(|id| mapping::lookup(*id).unwrap_or((0, 0)))
            .collect();
        let water = layers.get(1).map(|layer| {
            let flags: Vec<_> = layer
                .ids
                .iter()
                .map(|id| matches!(mapping::lookup(*id), Some((89..=104, _))))
                .collect();
            (layer, flags)
        });
        for (i, &index) in base.indices.iter().enumerate() {
            let (dry, wet) = palette[index as usize];
            let flooded = water
                .as_ref()
                .is_some_and(|(l, f)| f[l.indices[i] as usize]);
            // Bedrock XZY -> Java YZX
            let j = ((i & 15) << 8) | (i & 240) | (i >> 8);
            states[j] = if flooded {
                if dry == 0 { 89 } else { wet }
            } else {
                dry
            };
        }
    }
    states
}
pub fn encode(states: &[u16; 4096], out: &mut Vec<u8>) {
    let mut solid = 0u16;
    let mut fluid = 0u16;
    let mut indices = HashMap::new();
    let mut palette = Vec::new();
    let mut packed = [0u16; 4096];
    for (i, &id) in states.iter().enumerate() {
        solid += u16::from(id != 0);
        fluid += u16::from((FLUID[id as usize / 8] >> (id % 8)) & 1);
        packed[i] = *indices.entry(id).or_insert_with(|| {
            palette.push(id);
            (palette.len() - 1) as u16
        });
    }
    out.extend(solid.to_be_bytes());
    out.extend(fluid.to_be_bytes());
    match palette.len() {
        1 => {
            out.push(0);
            var(palette[0] as u32, out)
        }
        2..=256 => {
            let bits = (palette.len() - 1).ilog2() as usize + 1;
            let bits = bits.max(4);
            out.push(bits as u8);
            var(palette.len() as u32, out);
            for id in palette {
                var(id as u32, out)
            }
            pack(&packed, bits, out);
        }
        _ => {
            out.push(16);
            pack(states, 16, out)
        }
    }
}
pub(crate) fn pack(values: &[u16], bits: usize, out: &mut Vec<u8>) {
    for group in values.chunks(64 / bits) {
        let word = group
            .iter()
            .rev()
            .fold(0u64, |word, n| (word << bits) | u64::from(*n));
        out.extend(word.to_be_bytes());
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn axis_order() {
        let mut layer = Layer {
            ids: vec![-604749536, -2144268767],
            indices: Box::new([0; 4096]),
        };
        layer.indices[0x123] = 1;
        let mut data = vec![];
        section(&[layer], &mut data);
        assert_eq!(data[..8], [0, 1, 0, 0, 4, 2, 0, 1]);
        let j = 0x321;
        let at = 8 + (j / 16) * 8;
        assert_eq!(u64::from_be_bytes(data[at..at + 8].try_into().unwrap()), 16);
        assert_eq!(data.len(), 2056);
    }
    #[test]
    fn padded_words() {
        let mut v = vec![];
        pack(&[31; 13], 5, &mut v);
        assert_eq!(
            v,
            [
                0x0f, 255, 255, 255, 255, 255, 255, 255, 0, 0, 0, 0, 0, 0, 0, 31
            ]
        );
    }
}
