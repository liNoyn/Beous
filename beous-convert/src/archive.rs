//! Streaming ZIP writer. Patch local headers only after the entry succeeds.
use crate::brec::{Result, invalid};
use std::io::{Seek, SeekFrom, Write};

const fn table() -> [u32; 256] {
    let mut t = [0; 256];
    let mut i = 0;
    while i < 256 {
        let mut n = i as u32;
        let mut j = 0;
        while j < 8 {
            n = (n >> 1) ^ if n & 1 == 1 { 0xedb88320 } else { 0 };
            j += 1;
        }
        t[i] = n;
        i += 1;
    }
    t
}
const CRC: [u32; 256] = table();
pub struct Entry<W> {
    file: W,
    crc: u32,
    size: u32,
}
impl<W: Write> Write for Entry<W> {
    fn write(&mut self, b: &[u8]) -> Result<usize> {
        let n = self.file.write(b)?;
        self.size = self
            .size
            .checked_add(small(n as u64)?)
            .ok_or_else(|| invalid("ZIP entry too large"))?;
        for &v in &b[..n] {
            self.crc = (self.crc >> 8) ^ CRC[((self.crc as u8) ^ v) as usize];
        }
        Ok(n)
    }
    fn flush(&mut self) -> Result<()> {
        self.file.flush()
    }
}
fn small(n: u64) -> Result<u32> {
    u32::try_from(n).map_err(|_| invalid("ZIP64 required"))
}
struct Member<W> {
    writer: Entry<crate::deflate::Deflate<W>>,
    offset: u64,
    name: String,
    header: Vec<u8>,
}
pub struct Archive<W> {
    file: Option<W>,
    current: Option<Member<W>>,
    central: Vec<u8>,
    count: u64,
}
impl<W: Write> Write for Archive<W> {
    fn write(&mut self, b: &[u8]) -> Result<usize> {
        self.current
            .as_mut()
            .ok_or_else(|| invalid("no active replay member"))?
            .writer
            .write(b)
    }
    fn flush(&mut self) -> Result<()> {
        if let Some(m) = self.current.as_mut() {
            m.writer.flush()
        } else {
            self.file.as_mut().unwrap().flush()
        }
    }
}
impl<W: Write + Seek> Archive<W> {
    pub fn new(file: W) -> Self {
        Self {
            file: Some(file),
            current: None,
            central: vec![],
            count: 0,
        }
    }
    pub fn size(&self) -> u32 {
        self.current.as_ref().map_or(0, |m| m.writer.size)
    }
    pub fn start(&mut self, name: &str) -> Result<()> {
        let (file, offset, header) = self.header(name, true)?;
        let writer = Entry {
            file: crate::deflate::Deflate::new(file),
            crc: !0,
            size: 0,
        };
        self.current = Some(Member {
            writer,
            offset,
            header,
            name: name.to_owned(),
        });
        Ok(())
    }
    pub fn close(&mut self) -> Result<()> {
        let m = self
            .current
            .take()
            .ok_or_else(|| invalid("no active replay member"))?;
        self.file = Some(m.writer.file.finish()?);
        self.commit(&m.name, m.offset, m.header, !m.writer.crc, m.writer.size)
    }
    pub fn add(
        &mut self,
        name: &str,
        write: impl FnOnce(&mut dyn Write) -> Result<()>,
    ) -> Result<()> {
        let (file, offset, h) = self.header(name, false)?;
        let mut e = Entry {
            file,
            crc: !0,
            size: 0,
        };
        write(&mut e)?;
        self.file = Some(e.file);
        self.commit(name, offset, h, !e.crc, e.size)
    }
    fn header(&mut self, name: &str, compress: bool) -> Result<(W, u64, Vec<u8>)> {
        let mut file = self
            .file
            .take()
            .ok_or_else(|| invalid("overlapping ZIP entries"))?;
        let offset = file.stream_position()?;
        let len = u16::try_from(name.len()).map_err(|_| invalid("ZIP path too long"))?;

        let mut h = vec![20, 0, 0, 8, if compress { 8 } else { 0 }, 0, 0, 0, 33, 0];
        h.extend([0; 12]);
        h.extend(len.to_le_bytes());
        h.extend([0; 2]);
        file.write_all(b"PK\x03\x04")?;
        file.write_all(&h)?;
        file.write_all(name.as_bytes())?;
        Ok((file, offset, h))
    }
    fn commit(
        &mut self,
        name: &str,
        offset: u64,
        mut h: Vec<u8>,
        crc: u32,
        size: u32,
    ) -> Result<()> {
        let file = self.file.as_mut().unwrap();
        let end = file.stream_position()?;
        let start = offset + 30 + name.len() as u64;
        h[10..14].copy_from_slice(&crc.to_le_bytes());
        h[14..18].copy_from_slice(&small(end - start)?.to_le_bytes());
        h[18..22].copy_from_slice(&size.to_le_bytes());
        file.seek(SeekFrom::Start(offset + 14))?;
        file.write_all(&h[10..22])?;
        file.seek(SeekFrom::Start(end))?;
        // Replay entries are smaller than 2 GiB. Only the central-directory
        // offset can require an extended field, never the local entry sizes.
        let large = offset >= u32::MAX as u64;
        if large {
            h[0] = 45;
            h[24] = 12;
        }
        self.central.extend(b"PK\x01\x02\x2d\0");
        self.central.extend(h);
        self.central.extend([0; 10]);
        self.central
            .extend((offset.min(u32::MAX as u64) as u32).to_le_bytes());
        self.central.extend(name.as_bytes());
        if large {
            self.central.extend([1, 0, 8, 0]);
            self.central.extend(offset.to_le_bytes());
        }
        self.count = self
            .count
            .checked_add(1)
            .ok_or_else(|| invalid("ZIP entry count exceeded"))?;
        Ok(())
    }
    pub fn finish(self) -> Result<()> {
        let mut file = self.file.ok_or_else(|| invalid("unclosed ZIP entry"))?;
        let start = file.stream_position()?;
        let size = self.central.len() as u64;
        file.write_all(&self.central)?;
        if start >= u32::MAX as u64 || size >= u32::MAX as u64 || self.count >= u16::MAX as u64 {
            let locator = file.stream_position()?;
            file.write_all(b"PK\x06\x06")?;
            file.write_all(&44u64.to_le_bytes())?;
            file.write_all(&[45, 0, 45, 0])?;
            file.write_all(&[0; 8])?;
            for field in [self.count, self.count, size, start] {
                file.write_all(&field.to_le_bytes())?
            }
            file.write_all(b"PK\x06\x07")?;
            file.write_all(&[0; 4])?;
            file.write_all(&locator.to_le_bytes())?;
            file.write_all(&1u32.to_le_bytes())?;
        }
        file.write_all(b"PK\x05\x06\0\0\0\0")?;
        for _ in 0..2 {
            file.write_all(&(self.count.min(u16::MAX as u64) as u16).to_le_bytes())?
        }
        for field in [size, start] {
            file.write_all(&(field.min(u32::MAX as u64) as u32).to_le_bytes())?
        }
        file.write_all(&[0; 2])?;
        file.flush()
    }
}
#[test]
fn crc() {
    let mut out = std::io::Cursor::new(vec![]);
    let mut z = Archive::new(&mut out);
    z.add("test", |w| w.write_all(b"123456789")).unwrap();
    z.finish().unwrap();
    assert_eq!(out.get_ref()[14..18], 0xcbf43926u32.to_le_bytes());
}

#[test]
fn zip64_count() {
    let mut out = std::io::Cursor::new(vec![]);
    let mut zip = Archive::new(&mut out);
    for i in 0..65536 {
        zip.add(&format!("f{i}"), |_| Ok(())).unwrap();
    }
    zip.finish().unwrap();
    let data = out.get_ref();
    let pos = data.len() - 98;
    assert_eq!(&data[pos..pos + 4], b"PK\x06\x06");
    assert_eq!(&data[pos + 32..pos + 40], &65536u64.to_le_bytes());
    assert_eq!(&data[pos + 64..pos + 72], &(pos as u64).to_le_bytes());
}
