//! RFC 1951 fixed-Huffman blocks with a bounded, single-candidate LZ77 search.
use std::io::{Result, Write};
const BLOCK: usize = 65536;
#[derive(Default)]
struct Bits {
    value: u32,
    n: u32,
    bytes: Vec<u8>,
}
impl Bits {
    fn put(&mut self, v: u32, n: u32) {
        self.value |= v << self.n;
        self.n += n;
        while self.n >= 8 {
            self.bytes.push(self.value as u8);
            self.value >>= 8;
            self.n -= 8;
        }
    }
    fn code(&mut self, v: u32, n: u32) {
        self.put(v.reverse_bits() >> (32 - n), n)
    }
    fn symbol(&mut self, v: u32) {
        match v {
            0..=143 => self.code(48 + v, 8),
            144..=255 => self.code(400 + v - 144, 9),
            256..=279 => self.code(v - 256, 7),
            _ => self.code(192 + v - 280, 8),
        }
    }
    fn pair(&mut self, length: u32, distance: u32) {
        if length == 258 {
            self.symbol(285)
        } else if length <= 10 {
            self.symbol(257 + length - 3)
        } else {
            let extra = (length - 3).ilog2() - 2;
            self.symbol(261 + 4 * extra + (((length - 3) >> extra) - 4));
            self.put((length - 3) & ((1 << extra) - 1), extra);
        }
        let d = distance - 1;
        if d < 4 {
            self.code(d, 5)
        } else {
            let extra = d.ilog2() - 1;
            self.code(2 * extra + (d >> extra), 5);
            self.put(d & ((1 << extra) - 1), extra);
        }
    }
}
pub struct Deflate<W> {
    writer: W,
    buf: Vec<u8>,
    bits: Bits,
    last: Vec<u32>,
}
impl<W: Write> Deflate<W> {
    pub fn new(writer: W) -> Self {
        Self {
            writer,
            buf: Vec::with_capacity(BLOCK),
            bits: Bits::default(),
            last: vec![0; 32768],
        }
    }
    fn block(&mut self, end: bool) -> Result<()> {
        let b = &self.buf;
        let bits = &mut self.bits;
        bits.put(2 + u32::from(end), 3);
        self.last.fill(u32::MAX);
        let mut i = 0;
        while i + 3 <= b.len() {
            let k =
                u32::from_le_bytes([b[i], b[i + 1], b[i + 2], 0]).wrapping_mul(0x9e3779b1) >> 17;
            let p = std::mem::replace(&mut self.last[k as usize], i as u32) as usize;
            if p < i && i - p <= 32768 && b[p..p + 3] == b[i..i + 3] {
                let mut len = 3;
                let limit = 258.min(b.len() - i);
                while len < limit && b[p + len] == b[i + len] {
                    len += 1
                }
                bits.pair(len as u32, (i - p) as u32);
                i += len;
            } else {
                bits.symbol(b[i] as u32);
                i += 1
            }
        }
        for &v in &b[i..] {
            bits.symbol(v as u32)
        }
        bits.symbol(256);
        if end && bits.n > 0 {
            bits.put(0, 8 - bits.n)
        }
        self.writer.write_all(&bits.bytes)?;
        bits.bytes.clear();
        self.buf.clear();
        Ok(())
    }
    pub fn finish(mut self) -> Result<W> {
        self.block(true)?;
        Ok(self.writer)
    }
}
impl<W: Write> Write for Deflate<W> {
    fn write(&mut self, b: &[u8]) -> Result<usize> {
        let n = b.len().min(BLOCK - self.buf.len());
        self.buf.extend(&b[..n]);
        if self.buf.len() == BLOCK {
            self.block(false)?
        }
        Ok(n)
    }
    fn flush(&mut self) -> Result<()> {
        if !self.buf.is_empty() {
            self.block(false)?
        }
        self.writer.flush()
    }
}
#[test]
fn fixed_codes() {
    let mut out = vec![];
    let mut d = Deflate::new(&mut out);
    d.write_all(b"hello").unwrap();
    d.finish().unwrap();
    assert_eq!(out, [0xcb, 0x48, 0xcd, 0xc9, 0xc9, 7, 0]);
}
