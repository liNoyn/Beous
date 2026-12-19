use std::{fs, process::Command};
fn record(out: &mut Vec<u8>, kind: u8, ms: u32, data: &[u8]) {
    out.push(kind);
    out.extend(ms.to_be_bytes());
    out.extend((data.len() as u32).to_be_bytes());
    out.extend(data)
}
#[test]
fn converts_and_protects_files() {
    let dir = std::env::temp_dir().join(format!(
        "beous-test-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    fs::create_dir(&dir).unwrap();
    let input = dir.join("in.brec");
    let output = dir.join("replay.zip");
    let header = br#"{"format":1,"bedrockProtocol":2225}"#;
    let mut b = b"BREC1\n".to_vec();
    b.extend((header.len() as u32).to_be_bytes());
    b.extend(header);
    record(&mut b, 1, 0, &[123, 0]);
    record(&mut b, 1, 0, &[39, 0]);
    record(&mut b, 2, 0, br#"{"e":"title","title":"recording 1"}"#);
    let mut login = vec![11, 2, 1, 2];
    login.extend([0; 32]);
    record(&mut b, 1, 0, &login);
    let mut sub = vec![174, 1, 0, 0];
    sub.extend([0; 12]);
    sub.extend([
        1, 0, 0, 0, 1, 1, 9, 9, 1, 0, 1, 0xbd, 0xc7, 0xf7, 0xfc, 0x0f, 0, 0, 0, 0, 0,
    ]);
    record(&mut b, 1, 10, &sub);
    record(
        &mut b,
        1,
        125,
        &[21, 2, 4, 6, 0xa0, 0x82, 0xd1, 0xdf, 0x0d, 3, 0],
    );
    record(
        &mut b,
        1,
        1100,
        &[21, 2, 4, 6, 0xa0, 0x82, 0xd1, 0xdf, 0x0d, 3, 0],
    );
    record(&mut b, 4, 1150, b"{}");
    fs::write(&input, &b).unwrap();
    let run = || {
        Command::new(env!("CARGO_BIN_EXE_beous-convert"))
            .env("BEOUS_SEEK_SECONDS", "1")
            .arg("convert")
            .arg(&input)
            .arg(&output)
            .output()
            .unwrap()
    };
    let result = run();
    assert!(result.status.success(), "{:?}", result);
    assert!(String::from_utf8_lossy(&result.stderr).contains("2 block updates, 0 skipped"));
    let bytes = fs::read(&output).unwrap();
    assert!(bytes.starts_with(b"PK\x03\x04"));
    for needle in [
        b"c0.flashback".as_slice(),
        b"metadata.json",
        b"c1.flashback",
        br#""duration":22,"forcePlaySnapshot":true"#,
        br#""duration":1,"forcePlaySnapshot":false"#,
        br#""name":"recording 1""#,
        br#""total_ticks":23"#,
    ] {
        assert!(bytes.windows(needle.len()).any(|w| w == needle));
    }
    assert!(!run().status.success());
    assert_eq!(fs::read(&output).unwrap(), bytes);
    fs::remove_file(&output).unwrap();
    let queue = dir.join(".convert/requests");
    fs::create_dir_all(&queue).unwrap();
    let output_dir = dir.join("out");
    let run_queue = || {
        Command::new(env!("CARGO_BIN_EXE_beous-convert"))
            .arg("requests")
            .arg(&dir)
            .arg(&output_dir)
            .output()
            .unwrap()
    };
    let japanese = dir.join("録画.brec");
    fs::write(&japanese, &b).unwrap();
    let good = "1760000000000-12abcdef";
    let bad = "1760000000001-abcdef00";
    fs::write(
        queue.join(format!("{good}.json")),
        r#"{"version":1,"recording":"録画.brec","name":"../../other","by":"test"}"#,
    )
    .unwrap();
    let tmp = queue.join(format!("{bad}.json.tmp"));
    fs::write(&tmp, "{").unwrap();
    let first = run_queue();
    assert!(first.status.success(), "{first:?}");
    assert!(tmp.exists());
    assert!(output_dir.join(format!("録画-{good}.zip")).is_file());
    let result =
        |id: &str| fs::read_to_string(dir.join(format!(".convert/results/{id}.json"))).unwrap();
    assert!(result(good).contains(r#""status":"converted""#));
    fs::write(
        queue.join(format!("{bad}.json")),
        r#"{"version":1,"recording":"../outside.brec"}"#,
    )
    .unwrap();
    assert!(!run_queue().status.success());
    assert!(result(bad).contains(r#""status":"failed""#));
    assert!(run_queue().status.success());
    assert_eq!(fs::read_dir(&output_dir).unwrap().count(), 1);
    assert_eq!(fs::read(&japanese).unwrap(), b);
    fs::remove_file(japanese).unwrap();
    fs::remove_dir_all(output_dir).unwrap();
    fs::remove_dir_all(dir.join(".convert")).unwrap();
    b.pop();
    fs::write(&input, b).unwrap();
    assert!(!run().status.success());
    assert!(!output.exists());
    fs::remove_file(&input).unwrap();
    fs::remove_dir(dir).unwrap()
}
