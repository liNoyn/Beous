use crate::{
    archive::Archive,
    brec::{self, Cursor, Result, invalid},
    connections::Part,
    java::{self, var},
    mapping, terrain,
};
use std::{
    collections::BTreeMap,
    fs::File,
    io::{BufWriter, Seek, Write},
    path::Path,
};

pub(crate) const DIMS: [&str; 3] = [
    "minecraft:overworld",
    "minecraft:the_nether",
    "minecraft:the_end",
];
pub(crate) fn string(s: &str, v: &mut Vec<u8>) {
    var(s.len() as u32, v);
    v.extend(s.as_bytes())
}
pub(crate) fn action(w: &mut impl Write, kind: u8, data: &[u8]) -> Result<()> {
    w.write_all(&[kind])?;
    w.write_all(&(data.len() as u32).to_be_bytes())?;
    w.write_all(data)
}
pub(crate) fn long(c: &mut Cursor) -> Result<u64> {
    let mut result = 0;
    for shift in (0..64).step_by(7) {
        let b = c.byte()?;
        if shift == 63 && b > 1 {
            return Err(invalid("long overflow"));
        }
        result |= u64::from(b & 127) << shift;
        if b < 128 {
            return Ok(result);
        }
    }
    Err(invalid("long overflow"))
}
fn spawn(dim: i32, out: &mut Vec<u8>) -> Result<()> {
    let name = DIMS
        .get(dim as usize)
        .ok_or_else(|| invalid("unsupported dimension"))?;
    var([0, 3, 2][dim as usize], out);
    string(name, out);
    out.extend([0; 8]);
    out.extend([1, 0, 0, 0, 0, 0, if dim == 0 { 64 } else { 0 }]);
    Ok(())
}
fn snapshot(body: &[u8]) -> Result<(i32, Vec<u8>, Vec<u8>)> {
    let mut c = Cursor(body);
    long(&mut c)?;
    long(&mut c)?;
    c.sv()?;
    let mut pose = [0f32; 5];
    for f in &mut pose {
        *f = f32::from_bits(c.le()? as u32);
        if !f.is_finite() {
            return Err(invalid("nonfinite pose"));
        }
    }
    c.take(10)?;
    c.blob()?;
    let dim = c.sv()?;
    let mut h = 0xd780e884u32.to_be_bytes().to_vec();
    h.push(5);
    for name in [
        "configuration_packet",
        "game_packet",
        "create_local_player",
        "next_tick",
        "move_entities",
    ] {
        string(&format!("flashback:action/{name}"), &mut h)
    }
    let mut snap = vec![];
    let mut login = vec![50, 0, 0, 0, 1, 0, 3];
    for name in DIMS {
        string(name, &mut login)
    }
    login.extend([32, 32, 8, 0, 1, 0]);
    spawn(dim, &mut login)?;
    login.extend([0, 0]);
    action(&mut snap, 1, &login)?;
    let uuid = *b"BeousReplayCam01";
    let mut local = uuid.to_vec();
    let [x, y, z, pitch, yaw] = pose;
    for pos in [x as f64, y as f64 - 1.62, z as f64] {
        local.extend(pos.to_be_bytes())
    }
    for angle in [pitch, yaw, yaw] {
        local.extend(angle.to_be_bytes())
    }
    local.extend([0; 24]);
    local.extend(uuid);
    string("BeousCamera", &mut local);
    local.extend([0, 1]);
    action(&mut snap, 2, &local)?;
    Ok((dim, h, snap))
}
use crate::{cache::Section, dust::Dust, effects::Effects, stacked, store::Chunks};
fn chunk(
    w: &mut impl Write,
    dim: i32,
    x: i32,
    z: i32,
    sections: &BTreeMap<i32, Section>,
    biomes: &[Vec<u8>],
) -> Result<()> {
    let (bottom, count) = if dim == 0 { (-4, 24) } else { (0, 16) };
    let mut packet = vec![46];
    packet.extend(x.to_be_bytes());
    packet.extend(z.to_be_bytes());
    let light = crate::light::Column::compute(sections, bottom, count, dim == 0)?;
    light.heights(&mut packet);
    let mut data = vec![];
    for y in bottom..bottom + count {
        if let Some(section) = sections.get(&y) {
            section.write(&mut data)
        } else {
            data.extend([0; 6])
        }
        if let Some(b) = biomes.get((y - bottom) as usize) {
            data.extend(b)
        } else {
            data.extend([0, crate::biome::fallback(dim)])
        }
    }
    var(data.len() as u32, &mut packet);
    packet.extend(data);
    light.block_entities(&mut packet);
    light.write(&mut packet);
    action(w, 1, &packet)
}
pub fn packed_pos(x: i32, y: i32, z: i32) -> u64 {
    ((x as u64 & 0x3ffffff) << 38) | ((z as u64 & 0x3ffffff) << 12) | (y as u64 & 4095)
}
fn send_block(w: &mut impl Write, [x, y, z]: [i32; 3], state: u16) -> Result<()> {
    let mut p = vec![8];
    p.extend(packed_pos(x, y, z).to_be_bytes());
    var(state as u32, &mut p);
    action(w, 1, &p)
}
// Repair the other half even across chunk boundaries, where a second NBT
// packet may arrive later or be absent. Never join chests by proximity alone.
fn sync_chest(
    chunks: &mut Chunks,
    w: &mut impl Write,
    [x, y, z]: [i32; 3],
    old: u16,
    new: u16,
) -> Result<()> {
    use crate::block_entity::{joins, partner, variant};
    let previous = partner(old);
    let next = partner(new);
    if previous == next && (next.is_none() || joins(old, new)) {
        return Ok(());
    }
    for (state, link, attach) in [(old, previous, false), (new, next, true)] {
        let Some((dx, dz, opposite)) = link else {
            continue;
        };
        let (Some(nx), Some(nz)) = (x.checked_add(dx), z.checked_add(dz)) else {
            continue;
        };
        let Some(other) = chunks.get((nx >> 4, nz >> 4))?.sections.get_mut(&(y >> 4)) else {
            continue;
        };
        let i = (((y & 15) << 8) | ((nz & 15) << 4) | (nx & 15)) as usize;
        let current = other.cell(i)?;
        if !joins(current, state) {
            continue;
        }
        let single = variant(current, "single").unwrap();
        let paired = variant(current, opposite).unwrap();
        let target = if attach && current == single {
            paired
        } else if !attach && current == paired {
            single
        } else {
            continue;
        };
        other.edit(i, 0, (target, target))?;
        send_block(w, [nx, y, nz], target)?;
    }
    Ok(())
}
/// Frames, the entity packets of this moment and the entity IDs given out so far.
type Framing<'a> = (&'a mut crate::frames::Frames, &'a mut Vec<u8>, &'a mut u32);
fn update(
    chunks: &mut Chunks,
    dust: &mut Dust,
    early: &mut crate::block_entity::Early,
    frames: &mut Framing,
    w: &mut impl Write,
    c: &mut Cursor,
    (bulk, layer): (bool, u32),
) -> Result<Option<(u32, [i32; 3])>> {
    let (x, y, z) = (c.sv()?, c.sv()?, c.sv()?);
    let id = c.uv()? as i32;
    c.uv()?;
    let layer = if bulk {
        long(c)?;
        c.uv()?;
        layer
    } else {
        c.uv()?
    };
    if layer > 1 {
        return Ok(None);
    }
    let Some(pair) = mapping::lookup(id) else {
        return Ok(None);
    };
    if !(-4..20).contains(&(y >> 4)) {
        return Err(invalid("block update outside world height"));
    }
    if layer == 0 {
        let (frames, out, next) = frames;
        frames.block(out, next, [x, y, z], id)?;
    }
    let section = chunks
        .get((x >> 4, z >> 4))?
        .sections
        .entry(y >> 4)
        .or_default();
    let index = ((y & 15) << 8) | ((z & 15) << 4) | (x & 15);
    let old = section.cell(index as usize)?;
    let state = if layer == 0
        && let Some(id) = early.placed([x, y, z], pair.0)
    {
        section.edit(index as usize, layer, mapping::water_pair(id))?
    } else if layer == 0
        && let Some(id) = crate::block_entity::retain(old, pair.0)
    {
        section.edit(index as usize, layer, mapping::water_pair(id))?
    } else {
        section.edit(index as usize, layer, pair)?
    };
    if layer == 0 {
        dust.note([x, y, z], state);
    }
    let state = dust.connect(chunks, [x, y, z])?.unwrap_or(state);
    let state = stacked::join(chunks, [x, y, z])?.unwrap_or(state);
    send_block(w, [x, y, z], state)?;
    sync_chest(chunks, w, [x, y, z], old, state)?;
    for p in dust.around([x, y, z]) {
        if let Some(state) = dust.connect(chunks, p)? {
            send_block(w, p, state)?;
        }
    }
    for p in stacked::beside([x, y, z]) {
        if let Some(state) = stacked::join(chunks, p)? {
            send_block(w, p, state)?;
        }
    }
    Ok(Some((layer, [x, y, z])))
}
fn advance(w: &mut impl Write, effects: &mut Effects, tick: &mut u32, target: u32) -> Result<()> {
    while *tick < target {
        action(w, 3, &[])?;
        effects.tick(w)?;
        *tick += 1
    }
    Ok(())
}
type Zip = Archive<BufWriter<File>>;
struct Segments {
    header: Vec<u8>,
    prefix: Vec<u8>,
    respawn: Vec<u8>,
    day: crate::daylight::Daylight,
    effects: Effects,
    actors: crate::checkpoint::State,
    start: u32,
    base_size: u32,
    entries: Vec<String>,
    interval: u32,
}
impl Segments {
    fn new() -> Result<Self> {
        let interval = std::env::var("BEOUS_SEEK_SECONDS")
            .ok()
            .map(|s| {
                s.parse::<u32>()
                    .ok()
                    .and_then(|v| v.checked_mul(20))
                    .filter(|&v| v > 0)
                    .ok_or_else(|| invalid("invalid BEOUS_SEEK_SECONDS"))
            })
            .transpose()?
            .unwrap_or(72000);
        Ok(Self {
            header: vec![],
            prefix: vec![],
            respawn: vec![],
            day: Default::default(),
            effects: Default::default(),
            actors: Default::default(),
            start: 0,
            base_size: 0,
            entries: vec![],
            interval,
        })
    }
    fn begin(&mut self, w: &mut Zip, len: u64) -> Result<()> {
        let size = i32::try_from(len).map_err(|_| invalid("Flashback snapshot exceeds 2 GiB"))?;
        w.start(&format!("c{}.flashback", self.entries.len()))?;
        w.write_all(&self.header)?;
        w.write_all(&size.to_be_bytes())?;
        self.base_size = w.size() + size as u32;
        Ok(())
    }
    fn end(&mut self, w: &mut Zip, tick: u32) -> Result<()> {
        let n = self.entries.len();
        let duration = tick - self.start;
        if duration == 0 || w.size() > i32::MAX as u32 {
            return Err(invalid("invalid replay segment size or duration"));
        }
        self.entries.push(format!(
            r#""c{n}.flashback":{{"duration":{duration},"forcePlaySnapshot":{}}}"#,
            n == 0
        ));
        self.start = tick;
        w.close()
    }
    fn rotate(&mut self, w: &mut Zip, tick: u32, dim: i32, chunks: &mut Chunks) -> Result<()> {
        if tick == self.start
            || (tick - self.start < self.interval
                && w.size().saturating_sub(self.base_size) < 256 * 1024 * 1024)
        {
            return Ok(());
        }
        self.end(w, tick)?;
        self.snapshot(w, dim, chunks)
    }
    fn snapshot(&mut self, w: &mut Zip, dim: i32, chunks: &mut Chunks) -> Result<()> {
        // Snapshot size must precede its contents. Stage only this checkpoint on disk.
        let mut spool = BufWriter::new(crate::store::scratch()?);
        spool.write_all(&self.prefix)?;
        spool.write_all(&self.respawn)?;
        self.day.write(&mut spool, self.start.saturating_mul(50))?;
        self.effects.weather(&mut spool)?;
        for (x, z) in chunks.keys() {
            let column = chunks.get((x, z))?;
            if !column.sections.is_empty() {
                chunk(&mut spool, dim, x, z, &column.sections, &column.biomes)?
            }
        }
        self.actors.write(&mut spool)?;
        let mut spool = spool.into_inner().map_err(|e| e.into_error())?;
        let size = spool.stream_position()?;
        self.begin(w, size)?;
        spool.rewind()?;
        if std::io::copy(&mut spool, w)? != size {
            return Err(invalid("incomplete snapshot"));
        }
        Ok(())
    }
}
fn timeline(
    input: &Path,
    part: Option<&Part>,
    w: &mut Zip,
) -> Result<(u32, crate::events::Recording, String)> {
    let mut segments = Segments::new()?;
    let mut encoded = Vec::new();
    let mut tick = 0;
    let mut started = false;
    let mut dim = None;
    let limit = std::env::var("BEOUS_CACHE_CHUNKS")
        .ok()
        .map(|s| {
            s.parse::<usize>()
                .map_err(|_| invalid("invalid BEOUS_CACHE_CHUNKS"))
        })
        .transpose()?
        .unwrap_or(1024);
    let mut chunks = Chunks::new(limit);
    let mut actors = crate::actors::Actors::default();
    let mut skipped = 0u64;
    let mut unknown = 0u64;
    let mut updates = 0u64;
    let mut pending = BTreeMap::<(i32, i32), u32>::new();
    let mut missing = 0u64;
    // Some follow sessions announce spawn while the client's first SubChunk
    // requests are still in flight. Never expose the high-altitude login pose.
    let mut awaiting = std::collections::BTreeSet::new();
    let mut delay = 0;
    let mut early_respawn = None;
    let mut early = crate::block_entity::Early::default();
    let mut dust = Dust::default();
    let mut frames = crate::frames::Frames::default();
    let info = brec::scan(input, part, |ms, id, body| {
        if !started && !awaiting.is_empty() {
            delay = ms;
        }
        let ms = ms.saturating_sub(delay);
        if id == 344 && (!started && (ms == 0 || dim.is_none())) {
            segments.day.read(ms, body)?;
            return Ok(());
        }
        if id == 162 {
            let mut c = Cursor(body);
            actors.items.registry(&mut c)?;
            return c.finish();
        }
        if id == 45 && dim.is_none() {
            if body.get(12) == Some(&1) {
                early_respawn = Some(body[..13].to_vec());
            }
            return Ok(());
        }
        if id == 11 {
            let mut c = Cursor(body);
            let unique = long(&mut c)?;
            actors.local = Some(long(&mut c)?);
            actors.local_unique = Some(unique);
            if dim.is_some() {
                return Err(invalid("multiple StartGame packets"));
            }
            let (initial, header, prefix) = snapshot(body)?;
            dim = Some(initial);
            segments.header = header;
            segments.prefix = prefix;
            if let Some(pose) = early_respawn.take() {
                encoded.clear();
                actors.packet(&mut encoded, initial, 45, &pose)?;
                segments.actors.observe(&encoded)?;
            }
            return Ok(());
        }
        if !matches!(
            id,
            brec::UPSTREAM_INPUT
                | brec::FIXED_READY
                | 12
                | 13
                | 14
                | 15
                | 17
                | 39
                | 31
                | 32
                | 18
                | 19
                | 111
                | 21
                | 22
                | 25
                | 26
                | 27
                | 44
                | 45
                | 56
                | 123
                | 58
                | 61
                | 172
                | 344
                | 174
        ) {
            return Ok(());
        }
        // Old recordings can include ambient sounds and entity data during login.
        if dim.is_none() && matches!(id, 27 | 39 | 123) {
            return Ok(());
        }
        let current = dim.ok_or_else(|| invalid("missing StartGame"))?;
        if !started && ms > 0 {
            segments.snapshot(w, current, &mut chunks)?;
            started = true;
        }
        if started {
            advance(w, &mut segments.effects, &mut tick, ms / 50)?;
            segments.rotate(w, tick, current, &mut chunks)?;
        }
        early.advance(tick);
        encoded.clear();
        let mut c = Cursor(body);
        match id {
            344 => {
                if segments.day.read(ms, body)? {
                    segments.day.write(w, ms)?;
                }
            }
            brec::FIXED_READY => crate::actors::fixed_camera(&mut encoded, current, body)?,
            brec::UPSTREAM_INPUT => crate::actors::local_input(&mut encoded, current, body)?,
            25 if !started => segments.effects.forecast(&mut c)?,
            26 | 123 if !started => {}
            25 => segments.effects.level(w, &mut c, ms)?,
            26 => crate::effects::lid(w, &mut c, |p| crate::dust::cell(&mut chunks, p))?,
            123 => crate::sounds::event(w, &mut c, ms, |p| crate::dust::cell(&mut chunks, p))?,
            27 if !started => {}
            12 | 13 | 14 | 15 | 17 | 22 | 27 | 39 | 31 | 32 | 18 | 19 | 44 | 45 | 111 => {
                actors.packet(&mut encoded, current, id, body)?
            }
            56 => {
                let (x, y, z) = (c.sv()?, c.sv()?, c.sv()?);
                let point = [x, y, z];
                frames.contents(&mut encoded, c.0)?;
                let mut attr = None;
                crate::block_entity::labels(c.0, |p, label| {
                    if p == point {
                        attr = Some(label.to_owned())
                    }
                })?;
                if let Some(label) = attr {
                    let index = (((y & 15) << 8) | ((z & 15) << 4) | (x & 15)) as usize;
                    let mut change = None;
                    if let Some(section) = chunks.get((x >> 4, z >> 4))?.sections.get_mut(&(y >> 4))
                    {
                        let old = section.cell(index)?;
                        change = crate::block_entity::variant(old, &label).map(|new| (old, new));
                        if let Some((old, new)) = change
                            && new != old
                        {
                            section.edit(index, 0, (new, new))?;
                        }
                    }
                    match change {
                        // The block itself is still to come: until then air or water is there.
                        None => early.remember(point, &label),
                        Some((old, new)) if new != old => {
                            if started {
                                send_block(w, point, new)?;
                                sync_chest(&mut chunks, w, point, old, new)?;
                            } else {
                                sync_chest(&mut chunks, &mut std::io::sink(), point, old, new)?;
                            }
                        }
                        Some(_) => {}
                    }
                }
            }
            61 => {
                early = Default::default();
                dust = Default::default();
                actors.clear();
                frames.clear();
                let next = c.sv()?;
                let mut pkt = vec![84];
                spawn(next, &mut pkt)?;
                pkt.push(3);
                if started {
                    action(w, 1, &pkt)?;
                    segments.effects.weather(w)?;
                }
                segments.effects.leave();
                segments.actors.reset();
                segments.respawn.clear();
                action(&mut segments.respawn, 1, &pkt)?;
                dim = Some(next);

                missing += pending
                    .values()
                    .map(|mask| u64::from(mask.count_ones()))
                    .sum::<u64>();
                awaiting.clear();
                pending.clear();
                chunks.clear()
            }
            58 | 174 => {
                let mut touched = std::collections::BTreeSet::new();
                let mut ends = std::collections::BTreeSet::new();
                let column = if id == 58 {
                    let key = (c.sv()?, c.sv()?);
                    if c.sv()? != current {
                        return Err(invalid("LevelChunk outside active dimension"));
                    }
                    pending.remove(&key);
                    c.uv()?;
                    if c.flag()? {
                        let limit = c.sv()?;
                        let height = match current {
                            0 => 24,
                            1 => 8,
                            _ => 16,
                        };
                        let count = if limit < 0 {
                            height
                        } else {
                            limit.min(height - 1) + 1
                        };
                        if !started && delay == 0 {
                            awaiting.insert(key);
                        }
                        pending.insert(key, (1u32 << count) - 1);
                    }
                    chunks.remove(key);
                    dust.forget(key, None);
                    Some(key)
                } else {
                    None
                };
                let biomes = terrain::decode(id, body, |pos, layers, nbt| {
                    if pos.dim != current {
                        return Err(invalid("terrain outside active dimension"));
                    }
                    if !(-4..20).contains(&pos.y) {
                        return Err(invalid("invalid terrain height"));
                    }
                    let key = (pos.x, pos.z);
                    awaiting.remove(&key);
                    if id == 174
                        && let Some(mask) = pending.get_mut(&key)
                    {
                        let offset = pos.y + if current == 0 { 4 } else { 0 };
                        if offset >= 0 {
                            *mask &= !(1u32 << offset);
                        }
                    }
                    frames.section(&mut encoded, &mut actors.next, pos, &layers, nbt)?;
                    let mut data = vec![];
                    for layer in &layers {
                        unknown += layer
                            .ids
                            .iter()
                            .filter(|id| mapping::lookup(**id).is_none())
                            .count() as u64;
                    }
                    let mut cells = java::states(&layers);
                    crate::block_entity::apply(pos, nbt, &mut cells)?;
                    stacked::section([pos.x, pos.y, pos.z], &mut cells, &mut ends);
                    dust.section([pos.x, pos.y, pos.z], &cells);
                    java::encode(&cells, &mut data);
                    chunks.get(key)?.sections.insert(pos.y, Section::new(data));
                    touched.insert(key);
                    Ok(())
                })?;
                if let Some(key) = column {
                    chunks.get(key)?.biomes = biomes;
                }
                // The sections over and under may have come earlier.
                for end in ends {
                    for p in stacked::beside(end).into_iter().chain([end]) {
                        stacked::join(&mut chunks, p)?;
                    }
                }
                // Dust may hang together with what has just arrived, on both sides of the border.
                for (p, state) in dust.arrived(&mut chunks, &touched)? {
                    if started && !touched.contains(&(p[0] >> 4, p[2] >> 4)) {
                        send_block(w, p, state)?
                    }
                }
                if started {
                    for (x, z) in touched {
                        let column = chunks.get((x, z))?;
                        chunk(w, current, x, z, &column.sections, &column.biomes)?
                    }
                }
            }
            21 | 172 => {
                let bulk = id == 172;
                if bulk {
                    c.sv()?;
                    c.sv()?;
                    c.sv()?;
                }
                for layer in 0..if bulk { 2 } else { 1 } {
                    let n = if bulk { c.uv()? } else { 1 };
                    for _ in 0..n {
                        let mut nowhere = std::io::sink();
                        let target: &mut dyn Write = if started { w } else { &mut nowhere };
                        let applied = update(
                            &mut chunks,
                            &mut dust,
                            &mut early,
                            &mut (&mut frames, &mut encoded, &mut actors.next),
                            &mut &mut *target,
                            &mut c,
                            (bulk, layer),
                        )?;
                        match applied {
                            Some((layer, p)) => {
                                updates += 1;
                                // A crack goes with the block it was on.
                                if started && layer == 0 {
                                    segments.effects.uncrack(w, p)?
                                }
                            }
                            None => skipped += 1,
                        }
                    }
                }
                c.finish()?
            }
            _ => unreachable!(),
        }
        if !encoded.is_empty() {
            segments.actors.observe(&encoded)?;
            if started {
                w.write_all(&encoded)?;
            }
        }
        Ok(())
    })?;
    if dim.is_none() {
        return Err(invalid("missing StartGame"));
    }
    missing += pending
        .values()
        .map(|mask| u64::from(mask.count_ones()))
        .sum::<u64>();
    if missing > 0 {
        eprintln!(
            "warning: {missing} missing subchunk sections, unavailable terrain may appear as air"
        );
    }
    if !info.clock.ready() {
        return Err(invalid("missing spawn or fixed_ready"));
    }
    if !started {
        segments.snapshot(w, dim.unwrap(), &mut chunks)?;
    }
    if !started && delay > 0 && !awaiting.is_empty() {
        return Err(invalid("initial terrain never arrived"));
    }
    let duration = info
        .playback_ms
        .saturating_sub(delay)
        .div_ceil(50)
        .max(tick + 1);
    advance(w, &mut segments.effects, &mut tick, duration)?;
    eprintln!("{updates} block updates, {skipped} skipped, {unknown} unknown palette entries");
    eprintln!("{} unsupported entity spawns", actors.skipped);
    eprintln!("{} unknown item stacks", actors.items.unknown);
    segments.end(w, tick)?;
    Ok((tick, info, segments.entries.join(",")))
}
/// Converts one connection; None when the recording has no other.
pub fn convert(input: &Path, part: Option<&Part>, output: &Path) -> Result<()> {
    let file = File::create_new(output)?;
    let result = (|| {
        let mut zip = Archive::new(BufWriter::new(file));
        let (ticks, info, entries) = timeline(input, part, &mut zip)?;
        let id = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        let metadata = format!(
            r#"{{"uuid":"{a:08x}-0000-4000-8000-{b:012x}","name":{title},"version_string":"26.3","world_name":{world},"data_version":5023,"protocol_version":777,"total_ticks":{ticks},"markers":{{}},"chunks":{{{entries}}}}}"#,
            title = info.title,
            world = part.map_or(&info.world, |p| &p.server),
            a = id >> 48,
            b = id & 0xffffffffffff
        );
        zip.add("metadata.json", |w| w.write_all(metadata.as_bytes()))?;
        zip.finish()
    })();
    if result.is_err() {
        let _ = std::fs::remove_file(output);
    }
    result
}
