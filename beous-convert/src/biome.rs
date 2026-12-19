//! Biome IDs in Bedrock terrain are sparse. Java 26.3 uses the vanilla registry order.
use crate::{
    java::{pack, var},
    terrain::Layer,
};
pub fn fallback(dim: i32) -> u8 {
    match dim {
        1 => 35,
        2 => 58,
        _ => 41,
    }
}
fn translate(id: i32, dim: i32) -> u8 {
    match id {
        0 => 36,
        1 => 41,
        2 | 17 | 130 => 15,
        3 | 20 => 64,
        4 | 18 => 22,
        5 | 19 | 133 => 57,
        6 | 134 => 56,
        7 => 42,
        8 => 35,
        9 => 58,
        10 | 46 => 23,
        11 => 25,
        12 | 13 => 47,
        14 | 15 => 34,
        16 => 3,
        21 | 22 | 149 => 29,
        23 | 151 => 51,
        24 => 14,
        25 => 53,
        26 => 46,
        27 | 28 => 4,
        29 | 157 => 9,
        30 | 31 | 158 => 49,
        32 | 33 => 38,
        34 => 62,
        35 => 43,
        36 => 44,
        37 | 39 | 167 => 0,
        38 | 166 => 66,
        40 | 41 => 60,
        42 => 30,
        43 => 13,
        44 => 6,
        45 => 10,
        47 => 12,
        48 | 49 => 1,
        129 => 55,
        131 | 162 => 63,
        132 => 21,
        140 => 27,
        155 | 156 => 37,
        160 | 161 => 39,
        163 | 164 => 65,
        165 => 20,
        178 => 50,
        179 => 7,
        180 => 61,
        181 => 2,
        182 => 28,
        183 => 24,
        184 => 48,
        185 => 26,
        186 => 33,
        187 => 31,
        188 => 16,
        189 => 52,
        190 => 11,
        191 => 32,
        192 => 5,
        193 => 40,
        194 => 54,
        195 => 8,
        _ => fallback(dim),
    }
}
// Bedrock XZY to Java YZX. Pick the most frequent biome within each 4x4x4 cell.
// The center sample resolves ties when it is among the most frequent.
pub fn encode(layer: &Layer, dim: i32) -> Vec<u8> {
    let ids: Vec<_> = layer.ids.iter().map(|&id| translate(id, dim)).collect();
    if ids.len() == 1 {
        return vec![0, ids[0]];
    }
    let mut values = [0u16; 64];
    for (i, v) in values.iter_mut().enumerate() {
        let start = ((i & 3) << 10) | ((i & 12) << 4) | ((i & 48) >> 2);
        let mut histogram = [0u8; 67];
        for x in 0..4 {
            for z in 0..4 {
                for y in 0..4 {
                    let idx = start + (x << 8) + (z << 4) + y;
                    histogram[ids[layer.indices[idx] as usize] as usize] += 1;
                }
            }
        }
        let mut best = ids[layer.indices[start + 0x222] as usize] as usize;
        for (j, &n) in histogram.iter().enumerate() {
            if n > histogram[best] {
                best = j
            }
        }
        *v = best as u16
    }
    container(&values)
}
fn container(values: &[u16; 64]) -> Vec<u8> {
    let mut palette = Vec::new();
    let mut encoded = [0u16; 64];
    for (v, &state) in encoded.iter_mut().zip(values) {
        *v = palette.iter().position(|&p| p == state).unwrap_or_else(|| {
            palette.push(state);
            palette.len() - 1
        }) as u16;
        if palette.len() > 8 {
            let mut out = vec![7];
            pack(values, 7, &mut out);
            return out;
        }
    }
    if palette.len() == 1 {
        return vec![0, palette[0] as u8];
    }
    let bits = (palette.len() - 1).ilog2() + 1;
    let mut out = vec![bits as u8, palette.len() as u8];
    for id in palette {
        var(id as u32, &mut out)
    }
    pack(&encoded, bits as usize, &mut out);
    out
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn axis_and_majority() {
        let mut layer = Layer {
            ids: vec![1, 187],
            indices: Box::new([0; 4096]),
        };
        for x in 4..8 {
            for y in 12..16 {
                for z in 8..12 {
                    layer.indices[(x << 8) | (z << 4) | y] = 1;
                }
            }
        }
        layer.indices[0x6ae] = 0;
        let out = encode(&layer, 0);
        assert_eq!(&out[..4], &[1, 2, 41, 31]);
        assert_eq!(u64::from_be_bytes(out[4..].try_into().unwrap()), 1 << 57)
    }
    #[test]
    fn direct() {
        let values = std::array::from_fn(|i| i as u16);
        let out = container(&values);
        assert_eq!(out[0], 7);
        assert_eq!(out.len(), 65);
        assert_eq!(out[64], 63)
    }
}
