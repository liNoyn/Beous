// Bedrock SyncWorldClocks -> Java 777 ClientboundSetTimePacket.
use crate::{
    brec::{Cursor, Result, invalid},
    flashback::{action, long},
    java::var,
};
use std::io::Write;

#[derive(Default)]
pub struct Daylight {
    id: Option<u64>,
    sync: Option<(u32, i32, bool)>,
}
impl Daylight {
    pub fn read(&mut self, ms: u32, data: &[u8]) -> Result<bool> {
        let mut c = Cursor(data);
        let kind = c.uv()?;
        let count = c.uv()?;
        if kind > 1 || (kind == 1 && count != 1) {
            return Ok(false);
        }
        if count > 64 {
            return Err(invalid("too many world clocks"));
        }
        let mut changed = false;
        for _ in 0..count {
            let id = long(&mut c)?;
            let use_clock = if kind == 1 {
                let name = c.blob()?;
                if name == b"minecraft:overworld" {
                    self.id = Some(id);
                    true
                } else {
                    false
                }
            } else {
                self.id.map_or(count == 1, |known| known == id)
            };
            let ticks = c.sv()?;
            let paused = c.flag()?;
            if use_clock {
                let stopped = self
                    .sync
                    .is_some_and(|(last, value, _)| last < ms && ticks == value);
                self.sync = Some((ms, ticks, paused || stopped));
                changed = true;
            }
            // The trailing registry markers do not affect the daytime clock.
            if kind == 1 {
                return Ok(changed);
            }
        }
        c.finish()?;
        Ok(changed)
    }
    pub fn write(&self, w: &mut impl Write, ms: u32) -> Result<()> {
        if let Some((origin, value, stopped)) = self.sync {
            let elapsed = if stopped {
                0
            } else {
                ms.saturating_sub(origin) / 50
            };
            let time = (i64::from(value) + i64::from(elapsed)).rem_euclid(24000);
            let mut packet = vec![115];
            packet.extend(i64::from(ms / 50).to_be_bytes());
            packet.extend([1, 0]);
            var(time as u32, &mut packet);
            packet.extend(0f32.to_be_bytes());
            packet.extend(if stopped { 0f32 } else { 1f32 }.to_be_bytes());
            action(w, 1, &packet)?;
        }
        Ok(())
    }
}
#[test]
fn day_rollover_and_stopped_cycle() {
    let mut d = Daylight::default();
    d.read(50, &[0, 1, 1, 0xfe, 0xf6, 2, 0]).unwrap();
    let mut p = vec![];
    d.write(&mut p, 100).unwrap();
    assert_eq!(p[16], 0);
    d.read(100, &[0, 1, 1, 0xfe, 0xf6, 2, 0]).unwrap();
    p.clear();
    d.write(&mut p, 200).unwrap();
    assert!(p.ends_with(&[0; 8]));
}
