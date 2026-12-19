//! Where the replays of a recording go, and what they are called.
use crate::{
    brec::{Result, invalid},
    connections::{self, Catalog, Part},
    flashback, json,
};
use std::{
    fs,
    path::{Path, PathBuf},
};

#[derive(Debug)]
pub struct Written {
    /// A zip, or a folder with a zip for every connection.
    pub path: PathBuf,
    pub zips: usize,
    /// Why some of the connections are not there.
    pub problem: Option<String>,
}

/// Converts into exactly this file.
pub fn file(input: &Path, output: &Path) -> Result<()> {
    let catalog = connections::read(input)?;
    match catalog.parts.as_slice() {
        [] => Err(invalid("missing StartGame")),
        [part] => flashback::convert(input, only(&catalog, part), output),
        parts => Err(invalid(format!(
            "the recording has {} connections: give a folder instead of a .zip",
            parts.len()
        ))),
    }
}
fn only<'a>(catalog: &Catalog, part: &'a Part) -> Option<&'a Part> {
    (!catalog.whole).then_some(part)
}

/// Converts into the folder: "<title>.zip", or "<recording>/<n>-<server>.zip" for several connections.
/// Until everything is written it has a hidden name.
pub fn folder(input: &Path, dir: &Path) -> Result<Written> {
    let catalog = connections::read(input)?;
    if catalog.parts.is_empty() {
        return Err(invalid("missing StartGame"));
    }
    fs::create_dir_all(dir)?;
    let hidden = dir.join(format!(".beous-convert-{}", std::process::id()));
    remove(&hidden)?;
    let result = write(input, &catalog, dir, &hidden);
    if result.is_err() {
        let _ = remove(&hidden);
    }
    result
}
fn write(input: &Path, catalog: &Catalog, dir: &Path, hidden: &Path) -> Result<Written> {
    if let [part] = catalog.parts.as_slice() {
        flashback::convert(input, only(catalog, part), hidden)?;
        return Ok(Written {
            path: publish(hidden, dir, &name(&catalog.title), ".zip")?,
            zips: 1,
            problem: None,
        });
    }
    fs::create_dir(hidden)?;
    let mut zips = 0;
    let mut problem = None;
    for (i, part) in catalog.parts.iter().enumerate() {
        let zip = format!("{}-{}.zip", i + 1, name(&part.server));
        match flashback::convert(input, Some(part), &hidden.join(&zip)) {
            Ok(()) => zips += 1,
            Err(e) => {
                eprintln!("{zip}: {e}");
                problem.get_or_insert(format!("{zip}: {e}"));
            }
        }
    }
    if zips == 0 {
        return Err(invalid(problem.unwrap_or_default()));
    }
    let stem = input.file_stem().unwrap_or_default().to_string_lossy();
    Ok(Written {
        path: publish(hidden, dir, &safe(&stem), "")?,
        zips,
        problem,
    })
}
fn remove(path: &Path) -> Result<()> {
    match path.symlink_metadata() {
        Err(_) => Ok(()),
        Ok(m) if m.is_dir() => fs::remove_dir_all(path),
        Ok(_) => fs::remove_file(path),
    }
}
/// Gives the finished file or folder its name, or "<name> (2)" when that is taken.
fn publish(hidden: &Path, dir: &Path, name: &str, end: &str) -> Result<PathBuf> {
    let mut path = dir.join(format!("{name}{end}"));
    let mut n = 2;
    while path.symlink_metadata().is_ok() {
        path = dir.join(format!("{name} ({n}){end}"));
        n += 1;
    }
    fs::rename(hidden, &path)?;
    Ok(path)
}

/// A file name from a JSON string.
fn name(literal: &str) -> String {
    safe(&json::text(literal).unwrap_or_default())
}
/// A name that Windows and Linux both take. Japanese stays as it is.
fn safe(s: &str) -> String {
    let mut out = String::new();
    for c in s.trim().chars().take(64) {
        out.push(match c {
            '<' | '>' | ':' | '"' | '/' | '\\' | '|' | '?' | '*' => '_',
            c if c.is_control() => '_',
            '.' if out.is_empty() => '_',
            c => c,
        });
        if out.len() > 200 {
            break;
        }
    }
    let mut out = out.trim_end_matches(['.', ' ']).to_owned();
    let base = out.split('.').next().unwrap_or_default().to_uppercase();
    let numbered = |s: &str| {
        base.strip_prefix(s)
            .is_some_and(|n| matches!(n.as_bytes(), [b'1'..=b'9']))
    };
    if out.is_empty() {
        out.push_str("replay");
    } else if matches!(base.as_str(), "CON" | "PRN" | "AUX" | "NUL")
        || numbered("COM")
        || numbered("LPT")
    {
        out.insert(0, '_');
    }
    out
}

#[test]
fn names() {
    for (from, to) in [
        ("ピグリン詰め", "ピグリン詰め"),
        (" a/b:c?. ", "a_b_c_"),
        ("..", "_"),
        ("", "replay"),
        ("con.zip", "_con.zip"),
        ("COM7", "_COM7"),
        ("COMET", "COMET"),
    ] {
        assert_eq!(safe(from), to);
    }
    assert!(safe(&"😀".repeat(64)).len() < 210);
}
