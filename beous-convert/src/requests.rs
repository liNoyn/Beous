//! The conversions asked for in the game: requests and answers are files in RECORDS/.convert.
use crate::{
    brec::{Result, invalid},
    json, output,
};
use std::{
    collections::BTreeMap,
    fs::{self, File},
    io::{ErrorKind, Read, Write},
    path::{Path, PathBuf},
    thread,
    time::{Duration, Instant, SystemTime, UNIX_EPOCH},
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

/// A request of /beous convert, of /replay convert or of the bot. The names stay JSON strings.
#[derive(Default)]
struct Request {
    recording: String,
    name: Option<String>,
    by: Option<String>,
}
impl Request {
    fn read(path: &Path) -> Result<Self> {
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
        let text = |key| {
            fields
                .get(key)
                .filter(|v| v.starts_with('"'))
                .map(|v| v.to_string())
        };
        Ok(Self {
            recording: text("recording")
                .and_then(|v| json::text(&v))
                .filter(|s| inside(s))
                .ok_or_else(|| invalid("invalid recording name"))?,
            name: text("name"),
            by: text("by"),
        })
    }
    /// The fields that say which recording it is about.
    fn fields(&self) -> String {
        let mut out = format!(r#""recording":{}"#, json::quote(&self.recording));
        for (key, value) in [("name", &self.name), ("by", &self.by)] {
            if let Some(value) = value {
                out += &format!(r#","{key}":{value}"#);
            }
        }
        out
    }
}
/// "name.brec" or "chunks/camera/name.brec": only ever a place in the folder of the recordings.
fn inside(path: &str) -> bool {
    path.ends_with(".brec")
        && !path.contains(['\\', ':'])
        && !path.contains(char::is_control)
        && path
            .split('/')
            .all(|part| !matches!(part, "" | "." | ".." | ".brec"))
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

/// What has become of every recording, for the bot and the web page: OUTPUT_DIR/autoconvert-state.json.
struct State {
    path: PathBuf,
    entries: BTreeMap<String, String>,
}
/// Made by this version. What an older one made is converted again when somebody asks for it.
const HOW: &str = concat!("beous-convert ", env!("CARGO_PKG_VERSION"));
impl State {
    fn open(out: &Path) -> Result<Self> {
        let path = out.join("autoconvert-state.json");
        let mut entries = BTreeMap::new();
        match fs::read(&path) {
            Ok(data) => match json::object(&data) {
                Ok(fields) => {
                    for (key, value) in fields {
                        entries.insert(key.to_owned(), value.to_owned());
                    }
                }
                Err(e) => {
                    let aside = out.join(format!("autoconvert-state.json.broken-{}", now()));
                    eprintln!("state: {e}, kept as {}", aside.display());
                    fs::rename(&path, aside)?;
                }
            },
            Err(e) if e.kind() == ErrorKind::NotFound => {}
            Err(e) => return Err(e),
        }
        Ok(Self { path, entries })
    }
    fn set(&mut self, recording: &str, entry: String) -> Result<()> {
        // The keys are kept as they are written in the file, without the quotes.
        let key = json::quote(recording);
        self.entries
            .insert(key[1..key.len() - 1].to_owned(), format!("{{{entry}}}"));
        let rows: Vec<_> = self
            .entries
            .iter()
            .map(|(k, v)| format!("\"{k}\":{v}"))
            .collect();
        publish(&self.path, &format!("{{\n{}\n}}\n", rows.join(",\n")))
    }
    /// The replay this version has already made of the unchanged recording.
    fn made(&self, recording: &str, file: &str) -> Option<PathBuf> {
        let entry = json::object(self.entries.get(recording)?.as_bytes()).ok()?;
        let is = |key, value: &str| entry.get(key) == Some(&value);
        let path = PathBuf::from(json::text(entry.get("output")?)?);
        (is("status", r#""converted""#)
            && is("how", &json::quote(HOW))
            && file
                == format!(
                    r#""size":{},"mtime":{}"#,
                    entry.get("size")?,
                    entry.get("mtime")?
                )
            && path.exists())
        .then_some(path)
    }
}

struct Worker {
    records: PathBuf,
    out: PathBuf,
    base: PathBuf,
    state: State,
}
impl Worker {
    fn status(&self, active: &str, waiting: &[String], problem: &str) -> Result<()> {
        let requests = self.base.join("requests");
        let queue: Vec<_> = waiting
            .iter()
            .filter_map(|id| Request::read(&requests.join(format!("{id}.json"))).ok())
            .map(|r| format!("{{{}}}", r.fields()))
            .collect();
        publish(
            &self.base.join("status.json"),
            &format!(
                r#"{{"version":1,"at":{},"converting":{active},"queue":[{}],"problem":{problem}}}"#,
                now(),
                queue.join(",")
            ),
        )
    }
    /// The fields of the answer, and whether it went well.
    fn serve(&mut self, request: &Request, waiting: &[String]) -> Result<(String, bool)> {
        let name = &request.recording;
        let file = self.records.join(name);
        if !file.symlink_metadata()?.is_file() || !file.canonicalize()?.starts_with(&self.records) {
            return Err(invalid("recording outside records directory"));
        }
        let meta = file.metadata()?;
        let modified = meta.modified()?.duration_since(UNIX_EPOCH);
        let stamp = format!(
            r#""size":{},"mtime":{}"#,
            meta.len(),
            modified.unwrap_or_default().as_secs()
        );
        // The names of the output only: the answer is shown to players.
        let shown =
            |path: &Path| json::quote(&path.file_name().unwrap_or_default().to_string_lossy());
        if let Some(path) = self.state.made(name, &stamp) {
            println!("{name}: already converted");
            let output = shown(&path);
            return Ok((
                format!(r#""status":"converted","output":{output},"already":true"#),
                true,
            ));
        }
        let place = match name.rsplit_once('/') {
            Some((folder, _)) => self.out.join(folder),
            None => self.out.clone(),
        };
        let active = format!(r#"{{{},"since":{}}}"#, request.fields(), now());
        self.status(&active, waiting, "null")?;
        let started = Instant::now();
        let written = thread::scope(|scope| {
            let (tx, rx) = std::sync::mpsc::channel::<()>();
            let worker = &*self;
            scope.spawn(move || {
                while let Err(std::sync::mpsc::RecvTimeoutError::Timeout) =
                    rx.recv_timeout(Duration::from_secs(20))
                {
                    if let Err(e) = worker.status(&active, waiting, "null") {
                        eprintln!("status: {e}")
                    }
                }
            });
            let written = output::folder(&file, &place);
            drop(tx);
            written
        });
        let (answer, kept, ok) = match &written {
            Ok(w) => {
                println!("{name}: wrote {}", w.path.display());
                let how = json::quote(HOW);
                let (status, more) = match &w.problem {
                    None => ("converted", String::new()),
                    Some(e) => (
                        "partial",
                        format!(r#","converted":{},"error":{}"#, w.zips, reason(e)),
                    ),
                };
                let path = json::quote(&w.path.to_string_lossy());
                (
                    format!(r#""status":"{status}","output":{}{more}"#, shown(&w.path)),
                    format!(
                        r#""status":"{status}","output":{path},"how":{how},"seconds":{}{more}"#,
                        started.elapsed().as_secs()
                    ),
                    w.problem.is_none(),
                )
            }
            Err(e) => {
                eprintln!("{name}: {e}");
                let status = match e.kind() {
                    ErrorKind::UnexpectedEof => "incomplete",
                    _ => "failed",
                };
                let entry = format!(r#""status":"{status}","error":{}"#, reason(&e.to_string()));
                (entry.clone(), entry, false)
            }
        };
        let seconds = now() / 1000;
        self.state
            .set(name, format!(r#"{stamp},{kept},"at":{seconds}"#))?;
        Ok((answer, ok))
    }
}
fn reason(e: &str) -> String {
    json::quote(&e.chars().take(200).collect::<String>())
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
    // Not the canonical path: the bot compares it with the folder in its own settings.
    let out = std::path::absolute(out)?;
    let mut worker = Worker {
        state: State::open(&out)?,
        records,
        out,
        base,
    };
    let mut failed = false;
    let mut problem = "null";
    loop {
        let ids = pending(&requests)?;
        for (i, id) in ids.iter().enumerate() {
            let file = requests.join(format!("{id}.json"));
            let result = results.join(format!("{id}.json"));
            if result.try_exists()? {
                continue;
            }
            let request = Request::read(&file);
            let (fields, answer) = match &request {
                Ok(r) => (format!(",{}", r.fields()), worker.serve(r, &ids[i + 1..])),
                Err(e) => (String::new(), Err(invalid(e.to_string()))),
            };
            let (answer, ok) = answer.unwrap_or_else(|e| {
                eprintln!("{id}: {e}");
                let status = match e.kind() {
                    ErrorKind::NotFound => "missing",
                    _ => "failed",
                };
                let error = reason(&e.to_string());
                (format!(r#""status":"{status}","error":{error}"#), false)
            });
            failed |= !ok;
            problem = if ok {
                "null"
            } else {
                r#""last conversion failed, check worker log""#
            };
            publish(
                &result,
                &format!(
                    r#"{{"version":1,"id":"{id}","at":{}{fields},{answer}}}"#,
                    now()
                ),
            )?;
            fs::remove_file(file)?;
        }
        worker.status("null", &[], problem)?;
        if !watch {
            return Ok(!failed);
        }
        thread::sleep(Duration::from_secs(2));
    }
}
