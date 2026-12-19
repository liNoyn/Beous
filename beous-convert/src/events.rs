use crate::{
    brec::{Cursor, Result, invalid},
    json::object,
};
use std::collections::BTreeMap;
fn base64(s: &str) -> Result<Vec<u8>> {
    if s.len() > 1_398_104 || !s.len().is_multiple_of(4) {
        return Err(invalid("invalid base64 length"));
    }
    let mut out = Vec::with_capacity(s.len() / 4 * 3);
    let mut bits = 0;
    let mut word = 0u32;
    let data = s.trim_end_matches('=');
    if s.len() - data.len() > 2 {
        return Err(invalid("invalid padding"));
    }
    for b in data.bytes() {
        let n = match b {
            b'A'..=b'Z' => b - 65,
            b'a'..=b'z' => b - 97 + 26,
            b'0'..=b'9' => b - 48 + 52,
            b'+' => 62,
            b'/' => 63,
            _ => return Err(invalid("bad base64")),
        };
        word = (word << 6) | n as u32;
        bits += 6;
        if bits >= 8 {
            bits -= 8;
            out.push((word >> bits) as u8)
        }
    }
    if word & ((1 << bits) - 1) != 0 {
        return Err(invalid("nonzero base64 pad bits"));
    }
    Ok(out)
}
// Keep validated JSON string literals intact, including escaped quotes and Unicode.
#[derive(Debug)]
pub struct Recording {
    pub ms: u32,
    pub playback_ms: u32,
    pub clock: Clock,
    pub ordered: bool,
    pub title: String,
    pub world: String,
}
fn label<'a>(v: Option<&&'a str>) -> Option<&'a str> {
    v.copied().filter(|s| {
        s.starts_with('"')
            && s.ends_with('"')
            && s.len() <= 1024
            && !s[1..s.len() - 1].trim().is_empty()
    })
}
/// The title an event gives to the recording, as a JSON string.
pub fn title<'a>(event: &BTreeMap<&str, &'a str>) -> Option<&'a str> {
    if event.get("e") != Some(&r#""title""#) {
        return None;
    }
    label(event.get("title"))
}
impl Recording {
    pub fn from_header(data: &[u8]) -> Result<Self> {
        let h = object(data)?;
        let title = ["title", "name", "player"]
            .iter()
            .find_map(|k| label(h.get(k)))
            .unwrap_or(r#""Beous replay""#);
        let world = label(h.get("server")).unwrap_or(r#""Beous""#);
        Ok(Self {
            ms: 0,
            ordered: h.get("gapOrder") == Some(&r#""sequence-v1""#),
            playback_ms: 0,
            clock: Clock::new(
                h.get("mode").copied(),
                h.get("fixedPlacementAfterStart") == Some(&"true"),
            ),
            title: title.to_owned(),
            world: world.to_owned(),
        })
    }
    pub fn input(&mut self, ms: u32, data: &[u8]) -> Result<Option<(u32, Vec<u8>)>> {
        let event = object(data)?;
        self.clock.event(ms, event.get("e").copied().unwrap_or(""));
        if let Some(title) = title(&event) {
            self.title = title.to_owned();
        }
        if event.get("e") == Some(&r#""fixed_ready""#)
            && let Some(pose) = event.get("initial")
        {
            return Ok(Some((crate::brec::FIXED_READY, pose.as_bytes().to_vec())));
        }
        if event.get("e") != Some(&r#""upstream""#) || event.get("packetId") != Some(&"144") {
            return Ok(None);
        }
        if event.get("encoding") != Some(&r#""base64""#)
            || event.get("recordingPoint") != Some(&r#""before-proxy-rewrite""#)
        {
            return Err(invalid("unknown upstream encoding"));
        }
        let s = event
            .get("data")
            .and_then(|v| v.strip_prefix('"'))
            .and_then(|v| v.strip_suffix('"'))
            .ok_or_else(|| invalid("missing upstream data"))?;
        let raw = base64(&s.replace("\\/", "/"))?;
        let mut c = Cursor(&raw);
        if c.uv()? & 1023 != 144 {
            return Err(invalid("upstream ID mismatch"));
        }
        Ok(Some((crate::brec::UPSTREAM_INPUT, c.0.to_vec())))
    }
}
#[test]
fn decoded() {
    assert_eq!(base64("AQIDBA==").unwrap(), [1, 2, 3, 4]);
    assert!(base64("AA=A").is_err());
    assert!(base64("AA===").is_err());
}

// Accumulate elapsed playback time, keeping pre-roll and paused updates at a single instant.
#[derive(Debug)]
pub struct Clock {
    fixed: bool,
    origin: Option<u32>,
    pause: Option<u32>,
    skipped: u32,
}
impl Clock {
    fn new(mode: Option<&str>, placed: bool) -> Self {
        Self {
            fixed: placed && mode == Some(r#""fixed""#),
            origin: mode.is_none().then_some(0),
            pause: None,
            skipped: 0,
        }
    }
    pub fn spawn(&mut self, ms: u32) {
        if !self.fixed {
            self.origin.get_or_insert(ms);
        }
    }
    fn event(&mut self, ms: u32, event: &str) {
        if !self.fixed {
            return;
        }
        match event {
            r#""fixed_ready""# => {
                self.origin.get_or_insert(ms);
            }
            r#""fixed_paused""# => {
                self.pause.get_or_insert(ms);
            }
            r#""fixed_resumed""# => {
                if let Some(start) = self.pause.take()
                    && let Some(origin) = self.origin
                {
                    self.skipped = self
                        .skipped
                        .saturating_add(ms.saturating_sub(start.max(origin)));
                }
            }
            _ => {}
        }
    }
    pub fn time(&self, ms: u32) -> u32 {
        self.pause
            .unwrap_or(ms)
            .saturating_sub(self.origin.unwrap_or(ms))
            .saturating_sub(self.skipped)
    }
    pub fn ready(&self) -> bool {
        self.origin.is_some()
    }
}
#[test]
fn camera_clock() {
    let mut c = Clock::new(Some(r#""fixed""#), true);
    c.spawn(50);
    assert_eq!(c.time(100), 0);
    c.event(150, r#""fixed_ready""#);
    c.event(200, r#""fixed_paused""#);
    assert_eq!(c.time(400), 50);
    c.event(450, r#""fixed_resumed""#);
    assert_eq!(c.time(540), 140);
    c.event(550, r#""fixed_paused""#);
    assert_eq!(c.time(700), 150);
    let mut c = Clock::new(Some(r#""follow""#), false);
    c.spawn(100);
    c.spawn(350);
    assert_eq!(c.time(400), 300);
}
