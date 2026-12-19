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
    assert!(output_dir.join("recording 1.zip").is_file());
    let result =
        |id: &str| fs::read_to_string(dir.join(format!(".convert/results/{id}.json"))).unwrap();
    for needle in [
        r#""status":"converted","output":"recording 1.zip""#,
        r#""name":"../../other","by":"test""#,
    ] {
        assert!(result(good).contains(needle), "{}", result(good));
    }
    // Asked for once more: the same replay. Cameras of the proxy have folders of their own.
    let cameras = dir.join("chunks/home");
    fs::create_dir_all(&cameras).unwrap();
    fs::write(cameras.join("a.brec"), &b).unwrap();
    fs::write(cameras.join("cut.brec"), &b[..b.len() - 3]).unwrap();
    let again =
        ["1760000000010", "1760000000011", "1760000000012"].map(|t| t.to_owned() + "-12abcdef");
    for (id, name) in again
        .iter()
        .zip(["録画", "chunks/home/a", "chunks/home/cut"])
    {
        let text = format!(r#"{{"version":1,"recording":"{name}.brec"}}"#);
        fs::write(queue.join(format!("{id}.json")), text).unwrap();
    }
    assert!(!run_queue().status.success());
    assert!(result(&again[0]).contains(r#""already":true"#));
    assert!(output_dir.join("chunks/home/recording 1.zip").is_file());
    assert!(result(&again[2]).contains(r#""status":"incomplete""#));
    let state = fs::read_to_string(output_dir.join("autoconvert-state.json")).unwrap();
    for key in ["録画", "chunks/home/a", "chunks/home/cut"] {
        assert!(
            state.contains(&format!(r#""{key}.brec":{{"size":"#)),
            "{state}"
        );
    }
    fs::remove_dir_all(dir.join("chunks")).unwrap();
    fs::write(
        queue.join(format!("{bad}.json")),
        r#"{"version":1,"recording":"../outside.brec"}"#,
    )
    .unwrap();
    assert!(!run_queue().status.success());
    assert!(result(bad).contains(r#""status":"failed""#));
    assert!(run_queue().status.success());
    // The replay, the state and the folder of the cameras: nothing half-written is left.
    assert_eq!(fs::read_dir(&output_dir).unwrap().count(), 3);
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

/// Two connections whose records are mixed at the change of servers, and one that never started a game.
#[test]
fn splits_connections() {
    let dir = std::env::temp_dir().join(format!("beous-split-{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir(&dir).unwrap();
    let header = br#"{"format":1,"bedrockProtocol":2225,"mode":"follow","player":"A","server":"hub","connectionMarkers":"identity-v1","gapOrder":"sequence-v1"}"#;
    let mut login = vec![11, 2, 1, 2];
    login.extend([0; 32]);
    let spawn = [2, 0, 0, 0, 3];
    let marker = |id: &str, name: &str| {
        format!(r#"{{"e":"server","name":"{name}","connectionId":"{id}"}}"#).into_bytes()
    };
    let (hub, s1) = (marker("c1", "hub"), marker("c2", "s1"));
    let nowhere = marker("c3", "s2");
    let records: [(u8, u32, &[u8]); 12] = [
        (2, 0, &hub),
        (1, 10, &login),
        (1, 100, &spawn),
        (2, 1000, &s1),
        (1, 1010, &login),
        (2, 1100, &hub),
        (1, 1150, &[9, 0]),
        (2, 1150, br#"{"e":"connection_end","connectionId":"c1"}"#),
        (2, 1200, &s1),
        (1, 1500, &spawn),
        (2, 3000, &nowhere),
        (1, 3000, &[9, 0]),
    ];
    let mut b = b"BREC1\n".to_vec();
    b.extend((header.len() as u32).to_be_bytes());
    b.extend(header);
    for (kind, ms, data) in records {
        record(&mut b, kind, ms, data);
    }
    record(&mut b, 4, 4000, br#"{"offered":12,"dropped":0}"#);
    let input = dir.join("A-1.brec");
    fs::write(&input, b).unwrap();
    let run = |to: &str| {
        Command::new(env!("CARGO_BIN_EXE_beous-convert"))
            .arg(&input)
            .arg(dir.join(to))
            .output()
            .unwrap()
    };
    let one = run("one.zip");
    assert!(
        String::from_utf8_lossy(&one.stderr).contains("2 connections"),
        "{one:?}"
    );
    let out = run("out");
    assert!(out.status.success(), "{out:?}");
    for (zip, world, ticks) in [("1-hub", "hub", 21), ("2-s1", "s1", 30)] {
        let data = fs::read(dir.join(format!("out/A-1/{zip}.zip"))).unwrap();
        for needle in [
            format!(r#""name":"A","version_string":"26.3","world_name":"{world}""#),
            format!(r#""total_ticks":{ticks},"#),
        ] {
            assert!(
                data.windows(needle.len()).any(|w| w == needle.as_bytes()),
                "{zip}: {needle}"
            );
        }
    }
    assert_eq!(fs::read_dir(dir.join("out/A-1")).unwrap().count(), 2);
    assert_eq!(fs::read_dir(dir.join("out")).unwrap().count(), 1);
    fs::remove_dir_all(dir).unwrap();
}
