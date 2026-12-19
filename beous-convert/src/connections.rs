//! A recording that follows somebody through a proxy holds one connection for every server they were on.
//! Each of them is a game of its own, so each becomes a replay of its own.
use crate::{
    brec::{Cursor, Result, invalid},
    json,
};
use std::{
    collections::BTreeMap,
    fs::File,
    io::{BufReader, Error, ErrorKind, Read},
    path::Path,
};

/// One connection: which records are its own, and when it begins and ends in the recording.
#[derive(Clone, Debug, PartialEq)]
pub struct Part {
    index: usize,
    pub server: String,
    pub start: u32,
    pub stop: u32,
}
pub struct Catalog {
    pub title: String,
    /// The connections a game was started on, in order.
    pub parts: Vec<Part>,
    /// Every record belongs to the one part.
    pub whole: bool,
}

/// Follows the markers in the order of the records. A marker may come back to an earlier connection:
/// its last packets can arrive after the next one has begun.
#[derive(Default)]
pub struct Router {
    known: BTreeMap<String, usize>,
    current: Option<usize>,
    next: usize,
}
impl Router {
    /// True when the event is a marker. Recordings without identities begin a connection with every marker.
    pub fn event(&mut self, event: &BTreeMap<&str, &str>) -> Result<bool> {
        if event.get("e") != Some(&r#""server""#) {
            return Ok(false);
        }
        let index = match event.get("connectionId") {
            Some(id) => *self.known.entry((*id).to_owned()).or_insert(self.next),
            None => self.next,
        };
        self.next = self.next.max(index + 1);
        if self.next > 4096 {
            return Err(invalid("too many connections"));
        }
        self.current = Some(index);
        Ok(true)
    }
    pub fn packet(&mut self) -> usize {
        if self.current.is_none() {
            self.current = Some(self.next);
            self.next += 1;
        }
        self.current.unwrap_or_default()
    }
    pub fn within(&self, part: &Part) -> bool {
        self.current == Some(part.index)
    }
}

struct Seen {
    server: String,
    start: u32,
    last: u32,
    closed: bool,
    game: bool,
}

pub fn read(path: &Path) -> Result<Catalog> {
    let mut r = BufReader::with_capacity(256 * 1024, File::open(path)?);
    let cut = |e: Error| match e.kind() {
        ErrorKind::UnexpectedEof => Error::new(
            e.kind(),
            "missing END: the recording was not saved to its end",
        ),
        _ => e,
    };
    let mut head = [0; 10];
    r.read_exact(&mut head).map_err(cut)?;
    let size = u32::from_be_bytes([head[6], head[7], head[8], head[9]]);
    if &head[..6] != b"BREC1\n" || size > 1 << 20 {
        return Err(invalid("expected BREC1"));
    }
    let mut data = vec![0; size as usize];
    r.read_exact(&mut data).map_err(cut)?;
    json::validate(&data)?;
    let mut title = crate::events::Recording::from_header(&data)?.title;
    let mut router = Router::default();
    let mut seen: Vec<Seen> = Vec::new();
    let mut rec = [0; 9];
    let end = loop {
        r.read_exact(&mut rec).map_err(cut)?;
        let ms = u32::from_be_bytes([rec[1], rec[2], rec[3], rec[4]]);
        let size = u32::from_be_bytes([rec[5], rec[6], rec[7], rec[8]]) as usize;
        if size > 64 << 20 {
            return Err(invalid("record exceeds 64 MiB"));
        }
        // Of a packet only its number is needed here.
        let wanted = if rec[0] == 1 { size.min(5) } else { size };
        data.resize(wanted, 0);
        r.read_exact(&mut data).map_err(cut)?;
        r.seek_relative((size - wanted) as i64)?;
        match rec[0] {
            1 => {
                let at = router.packet();
                note(&mut seen, at, ms, "");
                seen[at].game |= Cursor(&data).uv()? & 1023 == 11;
            }
            2 => {
                let event = json::object(&data)?;
                if let Some(name) = crate::events::title(&event) {
                    title = name.to_owned();
                }
                if router.event(&event)? {
                    let at = router.packet();
                    note(&mut seen, at, ms, event.get("name").copied().unwrap_or(""));
                } else if event.get("e") == Some(&r#""connection_end""#)
                    && let Some(at) = event
                        .get("connectionId")
                        .and_then(|id| router.known.get(*id))
                {
                    seen[*at].closed = true;
                    seen[*at].last = ms;
                }
            }
            3 => {}
            4 => break ms,
            _ => return Err(invalid("unknown record type")),
        }
    };
    let starts: Vec<_> = seen.iter().map(|s| s.start).collect();
    let parts: Vec<_> = seen
        .iter()
        .enumerate()
        .filter(|(_, s)| s.game)
        .map(|(index, s)| Part {
            index,
            server: s.server.clone(),
            start: s.start,
            stop: match starts.get(index + 1) {
                _ if s.closed => s.last,
                Some(next) => s.last.max(*next),
                None => s.last.max(end),
            },
        })
        .collect();
    Ok(Catalog {
        title,
        whole: seen.len() == 1,
        parts,
    })
}
fn note(seen: &mut Vec<Seen>, at: usize, ms: u32, server: &str) {
    if at == seen.len() {
        seen.push(Seen {
            server: server.to_owned(),
            start: ms,
            last: ms,
            closed: false,
            game: false,
        });
    }
    seen[at].last = ms;
}
