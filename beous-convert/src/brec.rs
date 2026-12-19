use crate::{
    connections::{Part, Router},
    events::Recording,
};
use std::fs::File;
use std::io::{self, BufReader, Read};
use std::path::Path;
pub const FIXED_READY: u32 = 1024;
pub const UPSTREAM_INPUT: u32 = 1024 + 144;
pub type Result<T> = io::Result<T>;
pub fn invalid(msg: impl Into<String>) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, msg.into())
}

pub struct Cursor<'a>(pub &'a [u8]);
impl<'a> Cursor<'a> {
    pub fn take(&mut self, n: usize) -> Result<&'a [u8]> {
        let (v, rest) = self
            .0
            .split_at_checked(n)
            .ok_or_else(|| invalid("short packet"))?;
        self.0 = rest;
        Ok(v)
    }
    pub fn byte(&mut self) -> Result<u8> {
        Ok(self.take(1)?[0])
    }
    pub fn flag(&mut self) -> Result<bool> {
        match self.byte()? {
            0 => Ok(false),
            1 => Ok(true),
            _ => Err(invalid("invalid flag")),
        }
    }
    pub fn le(&mut self) -> Result<i32> {
        Ok(i32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    pub fn uv(&mut self) -> Result<u32> {
        let mut v = 0;
        for shift in (0..=28).step_by(7) {
            let b = self.byte()?;
            if shift == 28 && b > 15 {
                return Err(invalid("varint overflow"));
            }
            v |= u32::from(b & 127) << shift;
            if b < 128 {
                return Ok(v);
            }
        }
        Err(invalid("varint overflow"))
    }
    pub fn sv(&mut self) -> Result<i32> {
        let v = self.uv()?;
        Ok((v >> 1) as i32 ^ -((v & 1) as i32))
    }
    pub fn blob(&mut self) -> Result<&'a [u8]> {
        let n = self.uv()?;
        self.take(n as usize)
    }
    pub fn finish(self) -> Result<()> {
        if self.0.is_empty() {
            Ok(())
        } else {
            Err(invalid("trailing packet data"))
        }
    }
}

/// Reads every record, or only those of one connection with its times counted from its beginning.
pub fn scan(
    path: &Path,
    part: Option<&Part>,
    mut visit: impl FnMut(u32, u32, &[u8]) -> Result<()>,
) -> Result<Recording> {
    read(
        BufReader::with_capacity(256 * 1024, File::open(path)?),
        part,
        &mut visit,
    )
}
fn read(
    mut r: impl Read,
    part: Option<&Part>,
    visit: &mut impl FnMut(u32, u32, &[u8]) -> Result<()>,
) -> Result<Recording> {
    let mut h = [0; 10];
    r.read_exact(&mut h)?;
    if &h[..6] != b"BREC1\n" {
        return Err(invalid("expected BREC1"));
    }
    let len = u32::from_be_bytes(h[6..].try_into().unwrap()) as usize;
    if len > 1024 * 1024 {
        return Err(invalid("header exceeds 1 MiB"));
    }
    let mut data = vec![0; len];
    r.read_exact(&mut data)?;
    crate::json::validate(&data)?;
    let mut info = Recording::from_header(&data)?;
    let mut rec = [0; 9];
    let mut index = 0u64;
    let mut previous = 0;
    let mut router = Router::default();
    let base = part.map_or(0, |p| p.start);
    loop {
        r.read_exact(&mut rec).map_err(|e| {
            invalid(format!(
                "missing END or incomplete record after {index}: {e}"
            ))
        })?;
        index += 1;
        let ms = u32::from_be_bytes(rec[1..5].try_into().unwrap());
        if info.ordered && ms < previous {
            return Err(invalid(format!("record {index}: time went backwards")));
        }
        previous = ms;
        let size = u32::from_be_bytes(rec[5..].try_into().unwrap()) as usize;
        if size > 64 * 1024 * 1024 {
            return Err(invalid("record exceeds 64 MiB"));
        }
        data.resize(size, 0);
        r.read_exact(&mut data).map_err(|e| {
            invalid(format!(
                "record {index} at {ms} ms, expected {size} payload bytes: {e}"
            ))
        })?;
        let ms = ms.saturating_sub(base);
        match rec[0] {
            1 => {
                router.packet();
                if part.is_some_and(|p| !router.within(p)) {
                    continue;
                }
                let mut c = Cursor(&data);
                let id = c.uv()? & 1023;
                if id == 2 && c.0 == 3u32.to_be_bytes() {
                    info.clock.spawn(ms)
                }
                visit(info.clock.time(ms), id, c.0)
                    .map_err(|e| invalid(format!("record {index}, {ms} ms, packet {id}: {e}")))?
            }
            2 => {
                if let Some(part) = part {
                    let event = crate::json::object(&data)?;
                    if let Some(title) = crate::events::title(&event) {
                        info.title = title.to_owned();
                    }
                    if router.event(&event)? || !router.within(part) {
                        continue;
                    }
                }
                if let Some((kind, body)) = info.input(ms, &data)? {
                    visit(info.clock.time(ms), kind, &body)?
                }
            }
            3 => return Err(invalid(format!("recording gap at {ms} ms"))),
            4 => {
                if r.read(&mut rec[..1])? != 0 {
                    return Err(invalid("data after END"));
                }
                if info.ordered || (!data.is_empty() && data != b"{}") {
                    let end = crate::json::object(&data)?;
                    if end.get("dropped").is_some_and(|s| *s != "0")
                        || end
                            .get("stop")
                            .is_some_and(|s| !matches!(*s, "false" | "null" | r#""""#))
                    {
                        return Err(invalid("recording reports dropped packets or failed stop"));
                    }
                    if info.ordered
                        && (end.get("offered").and_then(|v| v.parse::<u64>().ok())
                            != Some(index - 1)
                            || end.get("dropped") != Some(&"0"))
                    {
                        return Err(invalid("END counters do not match recording"));
                    }
                }
                // Other connections may go on after this one.
                let ms = part.map_or(ms, |p| p.stop - p.start);
                info.ms = ms;
                info.playback_ms = info.clock.time(ms);
                return Ok(info);
            }
            _ => return Err(invalid("unknown record type")),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn sample() -> Vec<u8> {
        let h = br#"{"format":1,"bedrockProtocol":2225}"#;
        [
            b"BREC1\n".as_slice(),
            &(h.len() as u32).to_be_bytes(),
            h,
            &[1, 0, 0, 0, 1, 0, 0, 0, 2, 174, 1, 4, 0, 0, 0, 9, 0, 0, 0, 0],
        ]
        .concat()
    }
    #[test]
    fn boundaries() {
        let mut b = sample();
        assert_eq!(
            read(&b[..], None, &mut |t, id, d| {
                assert_eq!((t, id, d.len()), (1, 174, 0));
                Ok(())
            })
            .unwrap()
            .ms,
            9
        );
        for i in 0..b.len() {
            assert!(read(&b[..i], None, &mut |_, _, _| Ok(())).is_err())
        }
        b.push(0);
        assert!(read(&b[..], None, &mut |_, _, _| Ok(())).is_err())
    }
    #[test]
    fn varint() {
        assert_eq!(Cursor(&[255, 255, 255, 255, 15]).sv().unwrap(), i32::MIN);
        assert!(Cursor(&[255, 255, 255, 255, 16]).uv().is_err())
    }
}

#[test]
fn ordered_end_counts_and_loss() {
    let h = br#"{"format":1,"bedrockProtocol":2225,"gapOrder":"sequence-v1"}"#;
    for (end, ok) in [
        (r#"{"offered":0,"dropped":0}"#, true),
        (r#"{"offered":1,"dropped":0}"#, false),
        (r#"{"offered":0,"dropped":1}"#, false),
        (r#"{"offered":0,"dropped":0,"stop":"write failed"}"#, false),
    ] {
        let input = [
            b"BREC1\n".as_slice(),
            &(h.len() as u32).to_be_bytes(),
            h,
            &[4, 0, 0, 0, 1],
            &(end.len() as u32).to_be_bytes(),
            end.as_bytes(),
        ]
        .concat();
        assert_eq!(
            read(input.as_slice(), None, &mut |_, _, _| Ok(())).is_ok(),
            ok
        );
    }
}
