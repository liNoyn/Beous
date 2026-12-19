mod actors;
mod archive;
mod biome;
mod block_entity;
mod brec;
mod cache;
mod checkpoint;
mod connections;
mod daylight;
mod deflate;
mod dust;
mod effects;
mod events;
mod flashback;
mod frames;
mod items;
mod java;
mod json;
mod light;
mod mapping;
mod output;
mod requests;
mod sounds;
mod stacked;
mod store;
mod terrain;
use std::{collections::BTreeMap, path::Path};
fn inspect(path: &Path) -> brec::Result<()> {
    let mut packets = BTreeMap::new();
    let mut ids = BTreeMap::new();
    let mut bounds = BTreeMap::new();
    let mut encoded = Vec::new();
    let mut bytes = 0u64;
    let mut sections = 0u64;
    let info = brec::scan(path, None, |_, id, body| {
        *packets.entry(id).or_insert(0u64) += 1;
        terrain::decode(id, body, |pos, layers, _| {
            let b = bounds
                .entry(pos.dim)
                .or_insert(([i32::MAX; 3], [i32::MIN; 3]));
            for (i, n) in [pos.x, pos.y, pos.z].into_iter().enumerate() {
                b.0[i] = b.0[i].min(n);
                b.1[i] = b.1[i].max(n)
            }
            sections += 1;
            encoded.clear();
            java::section(&layers, &mut encoded);
            bytes += encoded.len() as u64;
            for layer in layers {
                for &index in layer.indices.iter() {
                    *ids.entry(layer.ids[index as usize]).or_insert(0u64) += 1;
                }
            }
            Ok(())
        })
        .map(|_| ())
    })?;
    let ms = info.ms;
    let mut top: Vec<_> = ids
        .iter()
        .filter(|(id, _)| mapping::lookup(**id).is_none())
        .collect();
    println!(
        "{} unmapped IDs, {} unmapped cells",
        top.len(),
        top.iter().map(|(_, v)| **v).sum::<u64>()
    );
    top.sort_by_key(|(_, v)| std::cmp::Reverse(**v));
    println!(
        "{} {ms} ms, {} packets, {sections} sections ({bytes} Java bytes), {} block IDs, bounds {bounds:?}, top unmapped {:?}",
        path.display(),
        packets.values().sum::<u64>(),
        ids.len(),
        &top[..top.len().min(8)]
    );
    Ok(())
}
const USAGE: &str = "Beous Convert 0.3.0 preview (Bedrock 2225 -> Java 777)
  beous-convert [convert] INPUT.brec OUTPUT.zip|OUTPUT_DIR
  beous-convert inspect INPUT.brec [...]
  beous-convert requests|watch RECORDS OUTPUT_DIR";
fn main() -> std::process::ExitCode {
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    let mut failed = false;
    match args.as_slice() {
        [opt] if opt == "--help" || opt == "-h" => println!("{USAGE}"),
        [opt] if opt == "--version" => println!("beous-convert {}", env!("CARGO_PKG_VERSION")),
        [cmd, files @ ..] if cmd == "inspect" && !files.is_empty() => {
            for path in files {
                if let Err(e) = inspect(Path::new(path)) {
                    eprintln!("{path:?}: {e}");
                    failed = true;
                }
            }
        }
        [cmd, records, out] if cmd == "requests" || cmd == "watch" => {
            match requests::run(Path::new(records), Path::new(out), cmd == "watch") {
                Ok(ok) => failed = !ok,
                Err(e) => {
                    eprintln!("queue: {e}");
                    failed = true;
                }
            }
        }
        [input, output]
            if input != "convert"
                && input != "inspect"
                && input != "requests"
                && input != "watch" =>
        {
            return run(Path::new(input), Path::new(output));
        }
        [cmd, input, output] if cmd == "convert" => {
            return run(Path::new(input), Path::new(output));
        }
        _ => {
            eprintln!("{USAGE}");
            return 2.into();
        }
    }
    u8::from(failed).into()
}
fn run(input: &Path, to: &Path) -> std::process::ExitCode {
    let start = std::time::Instant::now();
    let zip = to
        .extension()
        .is_some_and(|e| e.eq_ignore_ascii_case("zip"));
    let written = if zip {
        output::file(input, to).map(|()| (to.to_owned(), None))
    } else {
        output::folder(input, to).map(|w| (w.path, w.problem))
    };
    match written {
        Ok((path, problem)) => {
            println!(
                "Wrote {} in {:.3} s",
                path.display(),
                start.elapsed().as_secs_f64()
            );
            if problem.is_some() {
                eprintln!("some connections could not be converted");
            }
            u8::from(problem.is_some()).into()
        }
        Err(e) => {
            eprintln!("{} -> {}: {e}", input.display(), to.display());
            1.into()
        }
    }
}
