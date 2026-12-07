//! The rules of redact.rs, one table each, with Linux, macOS and Windows samples. Every name,
//! address and number here is made up.

use super::*;
use serde_json::json;

fn linux() -> Env {
    Env {
        home: Some("/home/quinnlee".into()),
        users: vec!["quinnlee".into()],
        host: Some("workbench7".into()),
        work: Some("/home/quinnlee/scribbler-work/vm".into()),
        tmp: vec!["/tmp".into()],
        fold_case: false,
    }
}

fn mac() -> Env {
    Env {
        home: Some("/Users/quinnlee".into()),
        users: vec!["quinnlee".into()],
        host: Some("Quinns-MacBook".into()),
        work: Some("/Users/quinnlee/Library/Application Support/scribbler".into()),
        tmp: vec!["/var/folders/x1/k9q2v3_d5f/T".into(), "/private/var/folders/x1/k9q2v3_d5f/T".into()],
        fold_case: true,
    }
}

fn windows() -> Env {
    Env {
        home: Some(r"C:\Users\quinnleeworks".into()),
        users: vec!["quinnleeworks".into()],
        host: Some("DESKTOP-Q7K2M".into()),
        work: Some(r"C:\Users\quinnleeworks\AppData\Local\scribbler".into()),
        tmp: vec![r"C:\Users\quinnleeworks\AppData\Local\Temp".into()],
        fold_case: true,
    }
}

/// Each (input, what it must become) through a fresh redactor.
fn table(env: fn() -> Env, rows: &[(&str, &str)]) {
    for (input, want) in rows {
        let mut r = Redactor::new(env());
        assert_eq!(r.text(input).text, *want, "from {input:?}");
    }
}

#[test]
fn rule_1_folders_user_and_computer() {
    table(
        linux,
        &[
            ("run folder: /tmp/scribbler-quinnlee/c5pro", "run folder: <tmp>/scribbler-<user>/c5pro"),
            ("starting (/home/quinnlee/scribbler-work/vm/machines/c5pro)", "starting (<scribbler>/machines/c5pro)"),
            ("config /home/quinnlee/printer.cfg", "config <home>/printer.cfg"),
            ("file:///home/quinnlee/x.gcode", "file://<home>/x.gcode"),
            (r#"{"path": "\/home\/quinnlee"}"#, r#"{"path": "\/home\/quinnlee"}"#.replace("quinnlee", "<user>").as_str()),
            ("/home/quinnleex/a is another folder", "/home/quinnleex/a is another folder"),
            ("/var/tmp/x stays", "/var/tmp/x stays"),
            ("logged in as quinnlee on workbench7", "logged in as <user> on <host>"),
            ("QUINNLEE", "<user>"),
        ],
    );
    table(
        mac,
        &[
            ("/Users/quinnlee/Library/Application Support/scribbler/machines/k1c/launch.log", "<scribbler>/machines/k1c/launch.log"),
            ("/private/var/folders/x1/k9q2v3_d5f/T/scribbler-quinnlee/k1c", "<tmp>/scribbler-<user>/k1c"),
            ("/var/folders/x1/k9q2v3_d5f/T/a", "<tmp>/a"),
            ("/users/QUINNLEE/Desktop", "<home>/Desktop"),
            ("host Quinns-MacBook.local", "host <host>.local"),
        ],
    );
    table(
        windows,
        &[
            (r"C:\Users\quinnleeworks\AppData\Local\scribbler\machines\c5pro", r"<scribbler>\machines\c5pro"),
            (r"c:/users/QuinnLeeWorks/Documents/a.zip", "<home>/Documents/a.zip"),
            (r#""C:\\Users\\quinnleeworks\\x""#, r#""<home>\\x""#),
            (r"\\?\C:\Users\quinnleeworks\AppData\Local\Temp\x", r"\\?\<tmp>\x"),
            (r"C:\Users\QUINNL~1\AppData", r"<home>\AppData"),
            ("computer DESKTOP-Q7K2M", "computer <host>"),
        ],
    );
    // a short user name: only in a path's place
    let short = || Env {
        home: Some("/home/ann".into()),
        users: vec!["ann".into()],
        host: None,
        work: None,
        tmp: vec!["/tmp".into()],
        fold_case: false,
    };
    table(short, &[("/tmp/scribbler-ann/x and anne and ann", "<tmp>/scribbler-<user>/x and anne and ann"), ("/home/ann/a", "<home>/a")]);
    // a common word as a user name or a computer name is not taken out as a word
    let common = || Env {
        home: Some("/home/printer".into()),
        users: vec!["printer".into()],
        host: Some("localhost".into()),
        work: None,
        tmp: vec!["/tmp".into()],
        fold_case: false,
    };
    table(common, &[("the printer at localhost, /home/printer/x", "the printer at localhost, <home>/x")]);
}

#[test]
fn rule_2_tokens_and_keys() {
    table(
        linux,
        &[
            (r#"{"api_key": "abc123def456"}"#, r#"{"api_key": "<token-1>"}"#),
            ("[authorization]\napi_key: 9f8e7d6c5b4a\n", "[authorization]\napi_key: <token-1>\n"),
            ("password = hunter22\r\n", "password = <token-1>\r\n"),
            ("GET /server/info?token=QWERTY123&x=1", "GET /server/info?token=<token-1>&x=1"),
            ("ws://h/websocket?access_token=ab.cd", "ws://h/websocket?access_token=<token-1>"),
            ("Authorization: Bearer abcdefghijkl", "Authorization: Bearer <token-1>"),
            ("jwt eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.c2lnbmF0dXJl end", "jwt <token-1> end"),
            ("-----BEGIN PRIVATE KEY-----\nMIIBVQ==\n-----END PRIVATE KEY-----", "<token-1>"),
            ("Klipper state: Ready", "Klipper state: Ready"),
        ],
    );
}

#[test]
fn rule_3_wifi() {
    table(
        linux,
        &[
            ("network={\n ssid=\"HomeNet 5G\"\n psk=\"s3cretpass\"\n}", "network={\n ssid=\"<wifi-2>\"\n psk=\"<wifi-1>\"\n}"),
            ("wpa_passphrase=abcdefgh", "wpa_passphrase=<wifi-1>"),
            ("802-11-wireless-security.psk: abcdefgh", "802-11-wireless-security.psk: <wifi-1>"),
            (r#"{"ssid": "HomeNet"}"#, r#"{"ssid": "<wifi-1>"}"#),
            ("ssid=scribbler", "ssid=scribbler"),
            ("ssid=\"scribbler-open\"", "ssid=\"scribbler-open\""),
        ],
    );
}

#[test]
fn rule_4_serial_numbers() {
    table(
        linux,
        &[
            (
                "serial: /dev/serial/by-id/usb-Klipper_stm32h723xx_29001A001151313531383332-if00",
                "serial: /dev/serial/by-id/usb-Klipper_stm32h723xx_<serial-1>-if00",
            ),
            ("canbus_uuid: 0e0d81e4210c", "canbus_uuid: <serial-1>"),
            ("printer SN: CR4CU2B1234567", "printer SN: <serial-1>"),
            (r#"{"device_id": "A1B2C3D4E5"}"#, r#"{"device_id": "<serial-1>"}"#),
        ],
    );
}

#[test]
fn rule_5_mac_addresses() {
    table(
        linux,
        &[
            ("ether 52:54:00:12:34:56 brd", "ether <mac-1> brd"),
            ("MAC A4-5E-60-C1-D2-E3", "MAC <mac-1>"),
            ("a longer run 00:11:22:33:44:55:66 stays", "a longer run 00:11:22:33:44:55:66 stays"),
            ("52:54:00:12:34:56 and 52:54:00:12:34:56 and 52:54:00:12:34:57", "<mac-1> and <mac-1> and <mac-2>"),
        ],
    );
}

#[test]
fn rule_6_ip_addresses() {
    table(
        linux,
        &[
            ("client 192.168.1.23 connected", "client <lan-ip-1> connected"),
            (
                "from 10.20.30.40 and 172.20.1.1 and 100.70.1.2 and 169.254.3.4",
                "from <lan-ip-1> and <lan-ip-2> and <lan-ip-3> and <lan-ip-4>",
            ),
            ("cloud 52.1.2.3", "cloud <ip-1>"),
            ("fe80::1c2b:3aff:fe4d:5e6f%eth0 and fd12:3456::1 and 2001:db8::7", "<lan-ip-1>%eth0 and <lan-ip-2> and <ip-1>"),
            // left as they are
            (
                "http://127.0.0.1:7125/ and 0.0.0.0 and 255.255.255.255 and mask 255.255.255.0",
                "http://127.0.0.1:7125/ and 0.0.0.0 and 255.255.255.255 and mask 255.255.255.0",
            ),
            ("guest 10.0.2.15, gateway 10.0.2.2, unit 10.0.3.15", "guest 10.0.2.15, gateway 10.0.2.2, unit 10.0.3.15"),
            (
                "Klipper v0.12.0.4 and Kalico v2026.08.00.1 and 1.2.3.4.5 and ::1",
                "Klipper v0.12.0.4 and Kalico v2026.08.00.1 and 1.2.3.4.5 and ::1",
            ),
            ("time 12:34:56 and std::vector and 999.1.1.1", "time 12:34:56 and std::vector and 999.1.1.1"),
        ],
    );
}

#[test]
fn a_firmware_version_the_models_name_is_no_address() {
    let (_, versions) = common_words();
    let Some(v) = versions.first().cloned() else { return };
    let mut r = Redactor::new(linux());
    assert_eq!(r.text(&format!("First run ({v}, the firmware)")).text, format!("First run ({v}, the firmware)"));
}

#[test]
fn versions_are_no_addresses() {
    table(
        linux,
        &[
            // klippy.log's version line on a K1C, and its chips' versions
            ("Git version: '1.3.0.40-5-g6977eaff'", "Git version: '1.3.0.40-5-g6977eaff'"),
            (
                "Loaded MCU 'nozzle_mcu' 104 commands (1.3.0.40-5-g6977eaff / gcc: (GCC) 5.4.0)",
                "Loaded MCU 'nozzle_mcu' 104 commands (1.3.0.40-5-g6977eaff / gcc: (GCC) 5.4.0)",
            ),
            ("Klipper 1.3.0.40-5-g6977eaff", "Klipper 1.3.0.40-5-g6977eaff"),
            (
                "Firmware version = wl0: Oct 26 2022 version 7.45.98.118 (r714)",
                "Firmware version = wl0: Oct 26 2022 version 7.45.98.118 (r714)",
            ),
            (
                "ver=1.3.0.40 and v 2.0.1.3 and fw-1.2.3.4 and build 1.3.0.40-dirty",
                "ver=1.3.0.40 and v 2.0.1.3 and fw-1.2.3.4 and build 1.3.0.40-dirty",
            ),
            // an address stays an address after other words
            ("version check from 192.168.1.5 and 1.3.0.40 alone", "version check from <lan-ip-1> and <ip-1> alone"),
        ],
    );
    let mut r = Redactor::new(linux());
    let (v, _) = r.json(&json!({"version": "1.3.0.40", "mcu_version": "1.3.0.40-5-g6977eaff", "firmware_version": "1.3.0.40",
                                "host": "192.168.1.5", "list": [{"version": "1.3.0.40"}]}));
    assert_eq!(
        v,
        json!({"version": "1.3.0.40", "mcu_version": "1.3.0.40-5-g6977eaff", "firmware_version": "1.3.0.40",
                         "host": "<lan-ip-1>", "list": [{"version": "1.3.0.40"}]})
    );
}

#[test]
fn rule_7_email() {
    table(linux, &[("written by someone.else+tag@example.org today", "written by <email> today")]);
}

#[test]
fn left_as_they_are() {
    let keep = "printer c5pro \"Creator 5 Pro\" Klipper v0.12.0-123-gabcdef12 file benchy_0.2mm.gcode at 127.0.0.1:7125; \
                chip mcu pc 0x08004a30 cfsr 0x00000001; sha256 3f2a9c0d1e4b5a69788796a5b4c3d2e1f0a9b8c7d6e5f4a3b2c1d0e9f8a7b6c5";
    let mut r = Redactor::new(linux());
    assert_eq!(r.text(keep).text, keep);
    assert!(r.totals.is_empty());
}

#[test]
fn the_same_value_the_same_standin_in_every_file() {
    let mut r = Redactor::new(linux());
    let a = r.text("client 192.168.1.23, then 192.168.1.40");
    let b = r.text("moonraker: 192.168.1.40 asked; 192.168.1.23 too");
    let (c, kinds) = r.json(&json!({"clients": ["192.168.1.40"], "serial": "ABCDEF123456", "other": {"sn": 12345678}}));
    assert_eq!(a.text, "client <lan-ip-1>, then <lan-ip-2>");
    assert_eq!(b.text, "moonraker: <lan-ip-2> asked; <lan-ip-1> too");
    assert_eq!(c, json!({"clients": ["<lan-ip-2>"], "serial": "<serial-1>", "other": {"sn": "<serial-2>"}}));
    assert_eq!(kinds, BTreeMap::from([("lan-ip".to_string(), 1), ("serial".to_string(), 2)]));
    assert_eq!(r.totals["lan-ip"], 5);
    assert_eq!(a.counts["lan-ip"], 2);
}

#[test]
fn json_stays_json() {
    let mut r = Redactor::new(windows());
    let v = json!({"settings": {"usbhost": "0483:5740 serial=ZX81SPEC99", "dir": r"C:\Users\quinnleeworks\AppData\Local\scribbler\machines\a",
                                 "password": "pa\"ss", "ssid": "Cafe \"Net\"", "list": [1, 2.5, true, null]},
                    r"C:\Users\quinnleeworks\key": "a key that is a path", "token_count": 3});
    let (out, _) = r.json(&v);
    let text = serde_json::to_string_pretty(&out).unwrap();
    let back: Value = serde_json::from_str(&text).expect("still JSON");
    assert_eq!(back["settings"]["dir"], r"<scribbler>\machines\a");
    assert_eq!(back["settings"]["password"], "<token-1>");
    assert_eq!(back["settings"]["ssid"], "<wifi-1>");
    assert_eq!(back["settings"]["usbhost"], "0483:5740 serial=<serial-1>");
    assert_eq!(back["settings"]["list"], json!([1, 2.5, true, null]));
    assert_eq!(back["token_count"], 3, "a number under a key like a secret's stays");
    assert!(back.get(r"<home>\key").is_some());
    for secret in ["quinnleeworks", "ZX81SPEC99", "pa\\\"ss", "Cafe"] {
        assert!(!text.contains(secret), "{secret} in {text}");
    }
    // a text JSON file redacted as text stays JSON too (a JSON-escaped Windows path)
    let mut r = Redactor::new(windows());
    let raw = serde_json::to_string(&json!({"p": r"C:\Users\quinnleeworks\x", "ip": "192.168.0.9"})).unwrap();
    let t = r.text(&raw).text;
    assert_eq!(serde_json::from_str::<Value>(&t).unwrap(), json!({"p": r"<home>\x", "ip": "<lan-ip-1>"}));
}

#[test]
fn segments_of_a_text() {
    let s = segments("a <home>/x b <lan-ip-12> c");
    assert_eq!(
        s,
        vec![
            json!({"t": "a "}),
            json!({"t": "<home>", "kind": "home"}),
            json!({"t": "/x b "}),
            json!({"t": "<lan-ip-12>", "kind": "lan-ip"}),
            json!({"t": " c"})
        ]
    );
    assert_eq!(segments(""), Vec::<Value>::new());
    assert_eq!(segments("<x> plain"), vec![json!({"t": "<x> plain"})]);
}

#[test]
fn this_computer() {
    let e = Env::system();
    assert!(e.home.is_some() && !e.users.is_empty() && !e.tmp.is_empty());
    // its own home folder goes, whatever this computer is
    let home = e.home.clone().unwrap();
    let mut r = Redactor::new(e);
    assert!(!r.text(&format!("at {home}/x")).text.contains(&home));
}
