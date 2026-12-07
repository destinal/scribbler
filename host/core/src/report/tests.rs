//! The printer report: what goes in, the caps, the zip, writing while the printer is off. The
//! private values here are made up.

use super::*;
use std::io::Read;

fn env() -> Env {
    Env {
        home: Some("/home/quinnlee".into()),
        users: vec!["quinnlee".into()],
        host: Some("workbench7".into()),
        work: Some("/home/quinnlee/scribbler-work/vm".into()),
        tmp: vec!["/tmp".into()],
        fold_case: false,
    }
}

const PRIVATE: [&str; 6] = ["quinnlee", "workbench7", "192.168.1.23", "52:54:00:12:34:56", "HomeNet", "s3cretpass"];

fn sources() -> Vec<Source> {
    let mut klippy = b"Starting Klippy...\nGit version: '1.3.0.40-5-g6977eaff'\n===== Config file =====\n[mcu]\nserial: /dev/serial/by-id/usb-Klipper_stm32_ABCD1234EF56-if00\n".to_vec();
    while klippy.len() < 3 * MB {
        klippy.extend_from_slice(b"Stats 123.4: gcodein=0 mcu: mcu_awake=0.004 bytes_write=1234 client 192.168.1.23\n");
    }
    klippy.extend_from_slice(b"Lost communication with MCU 'mcu'\n");
    vec![
        Source { name: "versions.txt".into(), group: "always", what: "versions".into(), data: b"scribbler 0.1.23\nKlipper v0.12.0.4\n".to_vec(), kind: Kind::Text },
        Source { name: "printer/machine.json".into(), group: "hardware", what: "settings".into(), kind: Kind::Json,
                 data: br#"{"version": "1.3.0.40", "settings": {"wifi": {"ssid": "HomeNet", "psk": "s3cretpass"}, "usb": "/home/quinnlee/dev", "sn": "CR4CU2B1234567"}}"#.to_vec() },
        Source { name: "logs/klippy.log".into(), group: "logs", what: "Klipper's log".into(), data: klippy, kind: Kind::Log { head: KLIPPY_HEAD, tail: LOG_TAIL } },
        Source { name: "logs/launch.log".into(), group: "logs", what: "the run".into(), kind: Kind::Log { head: 0, tail: LOG_TAIL },
                 data: b"run folder /tmp/scribbler-quinnlee/c5pro on workbench7\nnet: 52:54:00:12:34:56 192.168.1.23\n".to_vec() },
    ]
}

#[test]
fn the_bundle_and_its_preview() {
    let b = assemble(
        "c5pro",
        true,
        1796652151.0,
        &groups_of(&Value::Null),
        &sources(),
        &[("messages.json".into(), "the printer is off".into())],
        &env(),
    )
    .unwrap();
    let names: Vec<&str> = b.files.iter().map(|f| f.name.as_str()).collect();
    assert_eq!(names, ["README.txt", "versions.txt", "printer/machine.json", "logs/klippy.log", "logs/launch.log"]);
    let p = preview_of(&b);
    assert_eq!(p["default_name"], "scribbler-report-c5pro-2026-12-07-1402.zip");
    assert_eq!(p["files"][3]["cut"], "the last 2 MB and the first 256 KB of 3 MB");
    assert_eq!(p["notes"], json!(["logs/klippy.log: the last 2 MB and the first 256 KB of 3 MB"]));
    // the same address the same stand-in in both logs, and counted
    let klippy = &b.files[3].text;
    let launch = &b.files[4].text;
    assert!(klippy.contains("client <lan-ip-1>") && launch.contains("<mac-1> <lan-ip-1>"));
    assert!(launch.starts_with("run folder <tmp>/scribbler-<user>/c5pro on <host>"));
    assert!(
        klippy.contains("usb-Klipper_stm32_<serial-2>-if00"),
        "the first 256 KB kept (the settings' serial was the first): the configuration: {}",
        &klippy[..200]
    );
    assert!(klippy.contains("[scribbler: ") && klippy.ends_with("Lost communication with MCU 'mcu'\n"));
    assert!(b.totals["lan-ip"] > 1000 && b.totals["wifi"] == 2 && b.totals["serial"] == 2);
    assert_eq!(p["files"][2]["kinds"], json!({"home": 1, "serial": 1, "wifi": 2}));
    assert_eq!(p["files"][2]["taken_out"], 4);
    assert!(p["packed_estimate"].as_u64().unwrap() < p["bytes"].as_u64().unwrap());
    // README: the kinds and counts, never the values; versions untouched
    let readme = &b.files[0].text;
    assert!(readme.contains("Wi-Fi names and passwords") && readme.contains("messages.json: the printer is off"));
    assert!(b.files[1].text.contains("Klipper v0.12.0.4"));
    // versions are not addresses: klippy.log's version line, a JSON "version"
    assert!(klippy.contains("Git version: '1.3.0.40-5-g6977eaff'"));
    // JSON stays JSON
    let v: Value = serde_json::from_str(&b.files[2].text).unwrap();
    assert_eq!(v["version"], "1.3.0.40");
    assert_eq!(v["settings"]["wifi"], json!({"ssid": "<wifi-1>", "psk": "<wifi-2>"}));
    // a file for the dialog: its segments make its text
    let f = file_of(&b, "logs/launch.log").unwrap();
    let whole: String = f["segments"].as_array().unwrap().iter().map(|s| s["t"].as_str().unwrap()).collect();
    assert_eq!(&whole, launch);
    assert!(f["segments"].as_array().unwrap().iter().any(|s| s["kind"] == "mac"));
    let big = file_of(&b, "logs/klippy.log").unwrap();
    assert!(big.get("truncated").is_none());
    assert!(file_of(&b, "disk.img").is_err());
}

#[test]
fn the_zip_holds_what_was_shown_and_nothing_private() {
    let b = assemble("c5pro", false, 1796652151.0, &groups_of(&Value::Null), &sources(), &[], &env()).unwrap();
    let dir = std::env::temp_dir().join(format!("scribbler-report-zip-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let to = dir.join("r.zip");
    let w = write_to(&b, &to).unwrap();
    assert_eq!((w["files"].as_u64(), w["bytes"].as_u64()), (Some(5), Some(b.zip.len() as u64)));
    assert_eq!(std::fs::read_dir(&dir).unwrap().count(), 1, "no temporary file left");
    let raw = std::fs::read(&to).unwrap();
    let mut z = zip::ZipArchive::new(std::fs::File::open(&to).unwrap()).unwrap();
    assert_eq!(z.len(), b.files.len());
    for f in &b.files {
        let mut e = z.by_name(&f.name).unwrap();
        let mut text = String::new();
        e.read_to_string(&mut text).unwrap();
        assert_eq!(text, f.text, "{} as previewed", f.name);
        for p in PRIVATE {
            assert!(!text.contains(p), "{p} in {}", f.name);
        }
    }
    for p in PRIVATE {
        assert!(!raw.windows(p.len()).any(|w| w == p.as_bytes()), "{p} in the zip");
    }
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn caps_and_words() {
    assert_eq!(size_words(5_800_000), "5.5 MB");
    assert_eq!(size_words(2 * MB), "2 MB");
    assert_eq!(size_words(256 * KB), "256 KB");
    assert_eq!(size_words(900), "900 bytes");
    let log: Vec<u8> = (0..1000).flat_map(|i| format!("line {i:04}\n").into_bytes()).collect();
    let (c, w) = cut(&log, 0, 100);
    let s = String::from_utf8(c).unwrap();
    assert!(s.starts_with("[scribbler: ") && s.lines().nth(1) == Some("line 0990") && s.ends_with("line 0999\n"), "{s}");
    assert_eq!(w.as_deref(), Some("the last 100 bytes of 9.8 KB"));
    let (c, _) = cut(&log, 25, 20);
    assert_eq!(
        String::from_utf8(c).unwrap().lines().collect::<Vec<_>>(),
        ["line 0000", "line 0001", "[scribbler: 9.7 KB left out here]", "line 0998", "line 0999"]
    );
    assert_eq!(cut(&log, 0, 1 << 20).1, None, "a small log whole");
    assert_eq!(groups_of(&json!({"logs": false})), json!({"logs": false, "hardware": true, "chips": true, "messages": true}));
}

#[test]
fn a_report_of_a_printer_that_is_off() {
    let id = format!("report-test-{}", std::process::id());
    let dir = std::env::temp_dir().join(format!("scribbler-{id}"));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join(crate::crash::REPORTS)).unwrap();
    let home = Env::system().home.unwrap();
    std::fs::write(dir.join("machine.json"), json!({"name": "Test", "model": "k1c", "settings": {"api_key": "QWERTY123456"}}).to_string())
        .unwrap();
    std::fs::write(dir.join("printer.json"), json!({"mcus": []}).to_string()).unwrap();
    std::fs::write(dir.join("launch.log"), format!("starting in {home}/x from 192.168.77.5\n")).unwrap();
    std::fs::write(dir.join(crate::crash::REPORTS).join("2026-12-07T14-02-31Z_mcu.txt"), "chip \"mcu\" crashed\n").unwrap();
    std::fs::write(dir.join(crate::crash::REPORTS).join("mcu.bin"), [0u8; 64]).unwrap();
    let m = Machine { id: id.clone(), dir: dir.clone(), meta: json!({"name": "Test", "model": "k1c"}) };
    let p = preview(&m, &json!({"groups": {"messages": true}})).unwrap();
    assert_eq!(p["running"], false);
    let names: Vec<&str> = p["files"].as_array().unwrap().iter().map(|f| f["name"].as_str().unwrap()).collect();
    for n in [
        "README.txt",
        "versions.txt",
        "printer/machine.json",
        "printer/printer.json",
        "chips/chips.json",
        "chips/flash-history.json",
        "crash-reports/2026-12-07T14-02-31Z_mcu.txt",
        "logs/launch.log",
        "status.json",
    ] {
        assert!(names.contains(&n), "{n} in {names:?}");
    }
    assert!(!names.iter().any(|n| n.ends_with(".bin")), "no program");
    assert!(p["missing"].as_array().unwrap().iter().any(|m| m["name"] == "messages.json"));
    // the same bundle for the file and the write; another choice of groups is made anew
    let f = file(&m, &json!({"name": "logs/launch.log"})).unwrap();
    let text: String = f["segments"].as_array().unwrap().iter().map(|s| s["t"].as_str().unwrap()).collect();
    assert_eq!(text, "starting in <home>/x from <lan-ip-1>\n");
    let out = dir.join("out.zip");
    let w = write(&m, &json!({"to": out.display().to_string()})).unwrap();
    assert_eq!(w["bytes"], p["packed_estimate"]);
    let raw = std::fs::read(&out).unwrap();
    let mut z = zip::ZipArchive::new(std::io::Cursor::new(&raw)).unwrap();
    let mut all = String::new();
    for i in 0..z.len() {
        z.by_index(i).unwrap().read_to_string(&mut all).unwrap();
    }
    for secret in [home.as_str(), "QWERTY123456", "192.168.77.5"] {
        assert!(!all.contains(secret), "{secret} in the report");
    }
    let fewer = preview(&m, &json!({"groups": {"logs": false}})).unwrap();
    assert!(!fewer["files"].as_array().unwrap().iter().any(|f| f["group"] == "logs"));
    assert!(op(&m, &json!({"op": "nonsense"})).is_err());
    let _ = std::fs::remove_dir_all(&dir);
}
