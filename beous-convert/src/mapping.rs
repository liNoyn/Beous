const DATA: &[u8] = include_bytes!("../data/blocks.bin");
pub fn lookup(id: i32) -> Option<(u16, u16)> {
    let rows = DATA.as_chunks::<8>().0;
    let index = rows
        .binary_search_by_key(&(id as u32), |r| {
            u32::from_le_bytes(r[..4].try_into().unwrap())
        })
        .ok()?;
    let r = rows[index];
    Some((
        u16::from_le_bytes([r[4], r[5]]),
        u16::from_le_bytes([r[6], r[7]]),
    ))
}
#[test]
fn known_states() {
    assert_eq!(DATA.len() % 8, 0);
    assert_eq!(lookup(-604749536), Some((0, 0)));
    assert_eq!(lookup(-2144268767), Some((1, 1)));
    assert!(lookup(994207970).is_some());
}

pub fn water_pair(state: u16) -> (u16, u16) {
    use std::sync::OnceLock;
    static PAIRS: OnceLock<Vec<(u16, u16)>> = OnceLock::new();
    let pairs = PAIRS.get_or_init(|| {
        let mut map: Vec<_> = (0..=u16::MAX).map(|v| (v, v)).collect();
        for row in DATA.as_chunks::<8>().0 {
            let dry = u16::from_le_bytes([row[4], row[5]]);
            let wet = u16::from_le_bytes([row[6], row[7]]);
            if wet != dry {
                map[dry as usize] = (dry, wet);
                map[wet as usize] = (dry, wet);
            }
        }
        for (i, pair) in map.iter_mut().enumerate() {
            if crate::block_entity::chest(i as u16) {
                let get = |label| crate::block_entity::variant(i as u16, label).unwrap();
                *pair = (get("dry"), get("wet"));
            }
        }
        map[0] = (0, 89);
        map
    });
    pairs[state as usize]
}
