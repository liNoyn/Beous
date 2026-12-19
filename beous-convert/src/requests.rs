use crate::{
    brec::{Result, invalid},
    flashback, json,
};
use std::{
    fs::{self, File},
    io::{Read, Write},
    path::{Path, PathBuf},
    thread,
    time::{Duration, SystemTime, UNIX_EPOCH},
};

fn now() -> u128 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_millis()
}

fn folder(root: &Path, name: &str) -> Result<PathBuf> {
    let dir = root.join(name);
    fs::create_dir_all(&dir)?;
    if !dir.symlink_metadata()?.is_dir() || dir.canonicalize()? != dir {
        return Err(invalid("redirected queue directory"));
    }
    Ok(dir)
}

fn publish(path: &Path, data: &str) -> Result<()> {
    let tmp = path.with_extension(format!("tmp-{}-{}", std::process::id(), now()));
    let mut f = File::create_new(&tmp)?;
    let result = f.write_all(data.as_bytes()).and_then(|_| f.flush());
    drop(f);
    let result = result.and_then(|_| fs::rename(&tmp, path));
    if result.is_err() {
        let _ = fs::remove_file(tmp);
    }
    result
}

fn recording(path: &Path) -> Result<String> {
    if !path.symlink_metadata()?.is_file() {
        return Err(invalid("invalid request file"));
    }
    let mut data = Vec::new();
    File::open(path)?.take(65537).read_to_end(&mut data)?;
    if data.len() > 65536 {
        return Err(invalid("request too large"));
    }
    let fields = json::object(&data)?;
    if fields.get("version") != Some(&"1") {
        return Err(invalid("invalid request version"));
    }
    // Beous emits the UTF-8 basename directly. Reject escaped paths and Windows streams.
    let name = fields
        .get("recording")
        .and_then(|v| v.strip_prefix('"')?.strip_suffix('"'))
        .filter(|s| s.ends_with(".brec") && s.len() > 5 && !s.contains(['/', '\\', ':', '"']))
        .ok_or_else(|| invalid("invalid recording basename"))?;
    Ok(name.to_owned())
}

fn pending(dir: &Path) -> Result<Vec<String>> {
    let mut ids = Vec::new();
    for file in fs::read_dir(dir)? {
        let name = file?.file_name();
        let Some(id) = name.to_str().and_then(|s| s.strip_suffix(".json")) else {
            continue;
        };
        if let Some((ms, hex)) = id.split_once('-')
            && ms.len() == 13
            && ms.bytes().all(|c| c.is_ascii_digit())
            && hex.len() == 8
            && hex.bytes().all(|c| c.is_ascii_hexdigit())
        {
            ids.push(id.to_owned());
        }
    }
    ids.sort();
    Ok(ids)
}

fn status(base: &Path, active: &str, n: usize, problem: &str) -> Result<()> {
    let queue = "{},".repeat(n);
    publish(
        &base.join("status.json"),
        &format!(
            r#"{{"version":1,"at":{},"converting":{active},"queue":[{}],"problem":{problem}}}"#,
            now(),
            queue.trim_end_matches(',')
        ),
    )
}

fn convert(records: &Path, name: &str, target: &Path) -> Result<()> {
    let file = records.join(name);
    if !file.symlink_metadata()?.is_file() || file.canonicalize()?.parent() != Some(records) {
        return Err(invalid("recording outside records directory"));
    }
    flashback::convert(&file, target)
}

pub fn run(records: &Path, out: &Path, watch: bool) -> Result<bool> {
    let records = records.canonicalize()?;
    fs::create_dir_all(out)?;
    let base = folder(&records, ".convert")?;
    let lock = File::options()
        .write(true)
        .create(true)
        .truncate(false)
        .open(base.join("worker.lock"))?;
    lock.try_lock()
        .map_err(|_| invalid("cannot lock queue, check for another worker"))?;
    let requests = folder(&base, "requests")?;
    let results = folder(&base, "results")?;
    let mut failed = false;
    let mut problem = "null";
    loop {
        let ids = pending(&requests)?;
        for (i, id) in ids.iter().enumerate() {
            let req = requests.join(format!("{id}.json"));
            let result = results.join(format!("{id}.json"));
            if result.try_exists()? {
                continue;
            }
            let mut fields = String::new();
            let attempt = recording(&req).and_then(|name| {
                let fname = format!("{}-{id}.zip", &name[..name.len() - 5]);
                fields = format!(r#","recording":"{name}""#);
                let active = format!(r#"{{"recording":"{name}"}}"#);
                let report = || status(&base, &active, ids.len() - i - 1, problem);
                report()?;
                thread::scope(|scope| {
                    let (tx, rx) = std::sync::mpsc::channel::<()>();
                    scope.spawn(move || {
                        while let Err(std::sync::mpsc::RecvTimeoutError::Timeout) =
                            rx.recv_timeout(Duration::from_secs(20))
                        {
                            if let Err(e) = report() {
                                eprintln!("status: {e}")
                            }
                        }
                    });
                    let converted = convert(&records, &name, &out.join(&fname));
                    drop(tx);
                    converted
                })?;
                println!("{id}: wrote {fname}");
                Ok(format!(r#""status":"converted","output":"{fname}""#))
            });
            problem = "null";
            let state = attempt.unwrap_or_else(|e| {
                eprintln!("{id}: {e}");
                failed = true;
                problem = r#""conversion failed, check worker log""#;
                let kind = if e.kind() == std::io::ErrorKind::NotFound {
                    "missing"
                } else {
                    "failed"
                };
                format!(r#""status":"{kind}","error":{problem}"#)
            });
            publish(
                &result,
                &format!(
                    r#"{{"version":1,"id":"{id}","at":{}{},{state}}}"#,
                    now(),
                    fields
                ),
            )?;
            fs::remove_file(req)?;
        }
        status(&base, "null", 0, problem)?;
        if !watch {
            return Ok(!failed);
        }
        thread::sleep(Duration::from_secs(2));
    }
}
