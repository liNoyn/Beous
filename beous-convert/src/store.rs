//! Bound resident terrain independently of the distance travelled.
//! The backing file is opened only on eviction. Slots are reused by size class.
use crate::{
    brec::{Cursor, Result, invalid},
    cache::Section,
};
use std::{
    collections::{BTreeMap, HashMap},
    fs::{File, OpenOptions},
    io::{Read, Seek, SeekFrom, Write},
};
type Key = (i32, i32);
#[derive(Default)]
pub struct Column {
    pub sections: BTreeMap<i32, Section>,
    pub biomes: Vec<Vec<u8>>,
}
impl Column {
    fn store(&self) -> Vec<u8> {
        let mut bytes = vec![self.biomes.len() as u8];
        for biome in &self.biomes {
            bytes.push(biome.len() as u8);
            bytes.extend(biome)
        }
        for (&y, s) in &self.sections {
            bytes.push(y as i8 as u8);
            s.store(&mut bytes)
        }
        bytes
    }
    fn load(bytes: &[u8]) -> Result<Self> {
        let mut c = Cursor(bytes);
        let mut value = Self::default();
        for _ in 0..c.byte()? {
            let n = c.byte()?;
            value.biomes.push(c.take(n as usize)?.to_vec())
        }
        while !c.0.is_empty() {
            let y = c.byte()? as i8 as i32;
            value.sections.insert(y, Section::load(&mut c)?);
        }
        Ok(value)
    }
}
struct Slot {
    offset: u64,
    len: usize,
}
#[derive(Default)]
struct Disk {
    file: Option<File>,
    slots: HashMap<Key, Slot>,
    free: HashMap<usize, Vec<u64>>,
}
pub(crate) fn scratch() -> Result<File> {
    let name = format!(
        "beous-{}-{}.tmp",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos()
    );
    let path = std::env::temp_dir().join(name);
    let mut options = OpenOptions::new();
    options.create_new(true).write(true).read(true);
    #[cfg(windows)]
    {
        use std::os::windows::fs::OpenOptionsExt;
        // FILE_FLAG_DELETE_ON_CLOSE | FILE_ATTRIBUTE_TEMPORARY
        options
            .share_mode(0)
            .custom_flags(0x04000000)
            .attributes(0x100);
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.mode(0o600);
    }
    let file = options.open(&path)?;
    #[cfg(not(windows))]
    std::fs::remove_file(path)?;
    Ok(file)
}
impl Disk {
    fn discard(&mut self, key: Key) -> Option<Slot> {
        let slot = self.slots.remove(&key)?;
        self.free
            .entry(slot.len.next_power_of_two())
            .or_default()
            .push(slot.offset);
        Some(slot)
    }
    fn write(&mut self, key: Key, col: Column) -> Result<()> {
        let bytes = col.store();
        let len = bytes.len();
        let size = len.next_power_of_two();
        if self.file.is_none() {
            self.file = Some(scratch()?)
        }
        let f = self.file.as_mut().unwrap();
        let offset = if let Some(o) = self.free.entry(size).or_default().pop() {
            f.seek(SeekFrom::Start(o))?
        } else {
            let o = f.seek(SeekFrom::End(0))?;
            f.set_len(o + size as u64)?;
            o
        };
        f.write_all(&bytes)?;
        self.slots.insert(key, Slot { offset, len });
        Ok(())
    }
    fn read(&mut self, key: Key) -> Result<Column> {
        let Some(slot) = self.discard(key) else {
            return Ok(Column::default());
        };
        let f = self
            .file
            .as_mut()
            .ok_or_else(|| invalid("missing terrain cache"))?;
        f.seek(SeekFrom::Start(slot.offset))?;
        let mut data = vec![0; slot.len];
        f.read_exact(&mut data)?;
        Column::load(&data)
    }
}
pub struct Chunks {
    limit: usize,
    clock: u64,
    active: HashMap<Key, (u64, Column)>,
    order: BTreeMap<u64, Key>,
    disk: Disk,
}
impl Chunks {
    pub fn new(limit: usize) -> Self {
        Self {
            limit: limit.max(1),
            clock: 0,
            active: HashMap::new(),
            order: BTreeMap::new(),
            disk: Disk::default(),
        }
    }
    pub fn clear(&mut self) {
        *self = Self::new(self.limit)
    }
    pub fn remove(&mut self, key: Key) {
        if let Some((at, _)) = self.active.remove(&key) {
            self.order.remove(&at);
        }
        self.disk.discard(key);
    }
    pub fn contains(&self, key: Key) -> bool {
        self.active.contains_key(&key) || self.disk.slots.contains_key(&key)
    }
    pub fn keys(&self) -> Vec<Key> {
        let mut keys: Vec<_> = self
            .active
            .keys()
            .chain(self.disk.slots.keys())
            .copied()
            .collect();
        keys.sort_unstable();
        keys
    }
    pub fn get(&mut self, key: Key) -> Result<&mut Column> {
        self.clock += 1;
        if let Some((old, _)) = self.active.get(&key) {
            self.order.remove(old);
        } else {
            if self.active.len() >= self.limit {
                let (_, evict) = self.order.pop_first().unwrap();
                let (_, value) = self.active.remove(&evict).unwrap();
                self.disk.write(evict, value)?;
            }
            let column = self.disk.read(key)?;
            self.active.insert(key, (self.clock, column));
        }
        self.order.insert(self.clock, key);
        let (at, value) = self.active.get_mut(&key).unwrap();
        *at = self.clock;
        Ok(value)
    }
}
#[test]
fn spill_roundtrip() {
    let mut cache = Chunks::new(1);
    let a = (-14, 2);
    let b = (13, 22);
    let col = cache.get(a).unwrap();
    col.biomes.push(vec![0, 31]);
    col.sections
        .entry(-4)
        .or_default()
        .edit(51, 1, (89, 89))
        .unwrap();
    col.sections
        .insert(2, Section::new(vec![16, 0, 0, 0, 0, 1]));
    for _ in 0..10 {
        cache.get(b).unwrap();
        let restored = cache.get(a).unwrap();
        assert_eq!(restored.biomes[0], [0, 31]);
        assert_eq!(restored.sections[&2].states().unwrap()[0], 1);
        assert_eq!(
            restored
                .sections
                .get_mut(&-4)
                .unwrap()
                .edit(51, 0, (4, 5))
                .unwrap(),
            5
        );
    }
    cache.get(b).unwrap();
    cache.remove(a);
    assert!(cache.get(a).unwrap().sections.is_empty());
    assert_eq!(cache.active.len(), 1);
    cache.clear();
    assert!(cache.disk.file.is_none())
}
