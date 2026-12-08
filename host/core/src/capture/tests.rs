use super::events::{encode, write_file, Ev, EvFile, Merge, Ordered};
use super::export::{export, Opts};
use super::klipper::{frame, vlq};
use super::*;
use std::io::{Read, Write};

fn tmp(name: &str) -> PathBuf {
    let d = std::env::temp_dir().join(format!("scribbler-capture-test-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}

#[test]
fn pins_and_masks() {
    assert_eq!(pin_number("PA0"), Some(0));
    assert_eq!(pin_number("PC2"), Some(34));
    assert_eq!(pin_number("PJ12"), Some(9 * 16 + 12));
    assert_eq!(pin_number("gpio29"), Some(29));
    assert_eq!(pin_number("PA16"), None);
    assert_eq!(pin_number("ADC_TEMPERATURE"), None);
    assert_eq!(mask_hex(&[]), "0");
    assert_eq!(mask_hex(&[0, 4]), "11");
    assert_eq!(mask_hex(&[64]), "10000000000000000");
    assert_eq!(super::export::pin_name("gd32f303", 34), "PC2");
    assert_eq!(super::export::pin_name("rp2040", 5), "gpio5");
}

#[test]
fn event_files_read_back_as_written_and_a_torn_end_is_left() {
    let d = tmp("evt");
    let evs = vec![
        (1_000, Ev::Out { pin: 34, level: 1 }),
        (900, Ev::Out { pin: 34, level: 0 }), // (a simulated chip's edge, earlier than the one before)
        (5_000, Ev::Line { from_chip: true, bytes: vec![1, 2, 3] }),
        (6_000, Ev::Tmc { driver: 2, answer: false, bytes: vec![5, 0, 0x80 | 0x6c, 1, 2, 3, 4, 9] }),
        (7_000, Ev::Adc { channel: 14, value: 3012 }),
        (8_000, Ev::Mark("homing".into())),
        (9_000, Ev::In { pin: 28, level: 2 }),
        (9_500, Ev::Start { pin: 3, level: 1 }),
    ];
    let mut bytes = encode(&evs, 3);
    let p = d.join("a.evt");
    std::fs::write(&p, &bytes).unwrap();
    let got: Vec<(i64, Ev)> = EvFile::open(&p).unwrap().collect();
    assert_eq!(got, evs);
    // cut inside the last chunk: the whole chunks are read, and it says so
    bytes.truncate(bytes.len() - 2);
    std::fs::write(&p, &bytes).unwrap();
    let mut f = EvFile::open(&p).unwrap();
    let got: Vec<(i64, Ev)> = f.by_ref().collect();
    assert_eq!(got, evs[..6].to_vec());
    assert!(f.torn);
}

#[test]
fn three_chips_out_of_order_across_files_merge_in_order() {
    let a = vec![(10, Ev::Mark("a1".into())), (30, Ev::Mark("a2".into())), (25, Ev::Mark("a3".into())), (70, Ev::Mark("a4".into()))];
    let b = vec![(5, Ev::Mark("b1".into())), (30, Ev::Mark("b2".into())), (60, Ev::Mark("b3".into()))];
    let c = vec![(40, Ev::Mark("c1".into()))];
    let m: Vec<(i64, usize, Ev)> =
        Merge::new(vec![Ordered::new(a.into_iter()), Ordered::new(b.into_iter()), Ordered::new(c.into_iter())]).collect();
    let times: Vec<i64> = m.iter().map(|x| x.0).collect();
    assert_eq!(times, vec![5, 10, 25, 30, 30, 40, 60, 70]);
    // the same time: the earlier stream first
    assert_eq!(m[3].2, Ev::Mark("a2".into()));
    assert_eq!(m[4].2, Ev::Mark("b2".into()));
}

/// A fixture capture: an emulated chip "mcu" (UART at 250 000 baud, dictionary learnt from identify in
/// the capture) and a simulated chip "nozzle" whose step pulses have no width.
fn fixture(d: &Path) {
    let dict = json!({
        "version": "fixture",
        "commands": {"get_clock": 5, "config_stepper oid=%c step_pin=%c dir_pin=%c invert_step=%c step_pulse_ticks=%u": 7},
        "responses": {"clock clock=%u": 6},
        "config": {"CLOCK_FREQ": 72000000, "SERIAL_BAUD": 250000}
    });
    let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
    z.write_all(dict.to_string().as_bytes()).unwrap();
    let zd = z.finish().unwrap();
    let t0 = 1_000_000_000i64;
    let mut mcu = Vec::new();
    let mut t = t0 + 1000;
    let mut off = 0;
    for (k, piece) in zd.chunks(40).chain(std::iter::once(&[][..])).enumerate() {
        let mut p = vec![0];
        p.extend(vlq(off as i64));
        p.push(piece.len() as u8);
        p.extend_from_slice(piece);
        mcu.push((t, Ev::Line { from_chip: true, bytes: frame(k as u8, &p) }));
        t += 3_000_000;
        off += piece.len();
    }
    mcu.push((t, Ev::Line { from_chip: false, bytes: frame(1, &[5]) }));
    mcu.push((t + 500_000, Ev::Line { from_chip: true, bytes: frame(2, &[6, 0x81, 0x00]) }));
    mcu.push((t + 600_000, Ev::Out { pin: 34, level: 1 }));
    mcu.push((t + 610_000, Ev::Out { pin: 34, level: 0 }));
    mcu.push((t + 700_000, Ev::Mark("here".into())));
    let tm = t;
    write_file(&d.join("events").join("mcu.evt"), &mcu).unwrap();
    // the nozzle: a step pulse with no width, config_stepper with 144 ticks (2 us at 72 MHz) on its line
    let mut cfg = vec![7];
    for v in [0, 17, 16, 0, 144] {
        cfg.extend(vlq(v));
    }
    let noz = vec![
        (t0 + 2000, Ev::Line { from_chip: false, bytes: frame(1, &cfg) }),
        (tm + 800_000, Ev::Out { pin: 17, level: 1 }),
        (tm + 800_000, Ev::Out { pin: 17, level: 0 }),
        (tm + 900_000, Ev::Out { pin: 17, level: 1 }),
        (tm + 900_000, Ev::Out { pin: 17, level: 0 }),
    ];
    write_file(&d.join("events").join("nozzle.evt"), &noz).unwrap();
    std::fs::write(
        d.join("events").join("mcu.json"),
        json!({"t0": t0, "t_end": tm + 1_000_000, "events": mcu.len(), "simulated": false}).to_string(),
    )
    .unwrap();
    std::fs::write(
        d.join("events").join("nozzle.json"),
        json!({"t0": t0 + 10, "t_end": tm + 1_000_000, "events": 5, "simulated": true}).to_string(),
    )
    .unwrap();
    let info = json!({
        "format": 1, "printer": "fixture", "model": "k1c", "started_utc": "2026-12-07 12:00:00 UTC", "mode": "stream",
        "signals": [
            {"id": "mcu.PC2", "chip": "mcu", "index": 0, "pin": "PC2", "number": 34, "names": ["stepper_x step"], "group": "steps"},
            {"id": "nozzle.PB1", "chip": "nozzle", "index": 1, "pin": "PB1", "number": 17, "names": ["extruder step"], "group": "steps"}
        ],
        "chips": [{"name": "mcu", "index": 0, "family": "gd32f303"}, {"name": "nozzle", "index": 1, "family": "gd32f303"}]
    });
    std::fs::write(d.join("capture.json"), serde_json::to_vec_pretty(&info).unwrap()).unwrap();
}

/// The .sr read back without sigrok: (metadata, samples).
fn read_sr(p: &Path) -> (String, Vec<u8>, usize) {
    let mut z = zip::ZipArchive::new(std::fs::File::open(p).unwrap()).unwrap();
    let mut version = String::new();
    z.by_name("version").unwrap().read_to_string(&mut version).unwrap();
    assert_eq!(version, "2");
    let mut meta = String::new();
    z.by_name("metadata").unwrap().read_to_string(&mut meta).unwrap();
    let unit: usize = meta.lines().find_map(|l| l.strip_prefix("unitsize=")).unwrap().parse().unwrap();
    let mut names: Vec<String> =
        (0..z.len()).map(|i| z.by_index(i).unwrap().name().to_string()).filter(|n| n.starts_with("logic-1-")).collect();
    names.sort_by_key(|n| n.rsplit('-').next().unwrap().parse::<u32>().unwrap());
    let mut data = Vec::new();
    for n in names {
        z.by_name(&n).unwrap().read_to_end(&mut data).unwrap();
    }
    (meta, data, unit)
}

#[test]
fn a_capture_exports_messages_vcd_and_sr() {
    let d = tmp("export");
    std::fs::create_dir_all(d.join("events")).unwrap();
    fixture(&d);
    let out = export(&d, &Opts { vcd: true, sr: true, rate: Some(4_000_000), ..Default::default() }).unwrap();
    // messages: the dictionary learnt from identify, the stepper's pulse width from config_stepper
    let msgs = std::fs::read_to_string(d.join("messages.txt")).unwrap();
    assert!(msgs.contains("mcu      -> seq=1 get_clock"), "{msgs}");
    assert!(msgs.contains("mcu      <- seq=2 clock clock=128"), "{msgs}");
    assert!(msgs.contains("mark: here"));
    assert!(d.join("mcu.dict.json").is_file());
    assert_eq!(out["chips"][0]["dictionary"], "learnt from identify in the capture");
    assert_eq!(out["chips"][0]["baud"], 250000);
    // the nozzle has no dictionary: its config_stepper shows by number, so its pulses get Klipper's default width
    assert_eq!(out["chips"][1]["dictionary"], "none: messages shown by number");
    // VCD: the scopes, the step pin's edges at their nanosecond, the widened pulses
    let vcd = std::fs::read_to_string(d.join("capture.vcd")).unwrap();
    assert!(vcd.contains("$timescale 1 ns $end"));
    assert!(vcd.contains("$scope module mcu $end"));
    assert!(vcd.contains("stepper_x_step_PC2"));
    assert!(vcd.contains("extruder_step_PB1"));
    let t_rise = out["duration_s"].as_f64().unwrap();
    assert!(t_rise > 0.0);
    let widened = out["widened"].as_array().unwrap();
    assert_eq!(widened.len(), 1);
    assert_eq!(widened[0]["pulses"], 2);
    // the mcu's step: rises at t+600 us, falls 10 us later (t = its first byte's time + 3 ms per identify block)
    let lines: Vec<&str> = vcd.lines().collect();
    let id = lines.iter().find(|l| l.contains("stepper_x_step_PC2")).unwrap().split_whitespace().nth(3).unwrap().to_string();
    let mut at = 0i64;
    let mut changes = Vec::new();
    for l in &lines {
        if let Some(t) = l.strip_prefix('#') {
            at = t.parse().unwrap();
        } else if l.len() > 1 && l[1..] == id && (l.starts_with('0') || l.starts_with('1')) {
            changes.push((at, l.chars().next().unwrap()));
        }
    }
    assert_eq!(changes.len(), 2, "{changes:?}");
    assert_eq!(changes[1].0 - changes[0].0, 10_000);
    // .sr: metadata, the channels, the samples
    let (meta, data, unit) = read_sr(&d.join("capture.sr"));
    assert!(meta.contains("samplerate=4 MHz"), "{meta}");
    assert!(meta.contains("capturefile=logic-1"));
    let probes: Vec<&str> = meta.lines().filter(|l| l.starts_with("probe")).collect();
    let ch = probes.iter().position(|l| l.contains("stepper_x step")).unwrap();
    let sample = |t_ns: i64| (data[(t_ns as usize * 4 / 1000) * unit + ch / 8] >> (ch % 8)) & 1;
    assert_eq!(sample(changes[0].0 - 1000), 0);
    assert_eq!(sample(changes[0].0 + 1000), 1);
    assert_eq!(sample(changes[1].0 + 1000), 0);
    // the line idles high
    let line_ch = probes.iter().position(|l| l.contains("mcu line to the chip")).unwrap();
    // named for the chip's side, so that PulseView's UART decoder picks the lines up by name
    assert!(probes[line_ch].ends_with("mcu line to the chip (RX)"), "{probes:?}");
    assert!(probes.iter().any(|l| l.ends_with("mcu line from the chip (TX)")), "{probes:?}");
    assert_eq!(data[line_ch / 8] >> (line_ch % 8) & 1, 1);
    // README says how each was taken
    let readme = std::fs::read_to_string(d.join("README.txt")).unwrap();
    assert!(readme.contains("mcu: emulated"));
    assert!(readme.contains("nozzle: simulated"));
    assert!(readme.contains("Widened pulses"));
    std::fs::remove_dir_all(&d).unwrap();
}

#[test]
fn a_pulse_shorter_than_a_sample_is_widened_in_the_sr() {
    let d = tmp("short");
    std::fs::create_dir_all(d.join("events")).unwrap();
    let t0 = 5_000i64;
    let evs = vec![(t0 + 1000, Ev::Out { pin: 0, level: 1 }), (t0 + 1100, Ev::Out { pin: 0, level: 0 })];
    write_file(&d.join("events").join("mcu.evt"), &evs).unwrap();
    std::fs::write(d.join("events").join("mcu.json"), json!({"t0": t0, "t_end": t0 + 10_000}).to_string()).unwrap();
    std::fs::write(
        d.join("capture.json"),
        json!({"chips": [{"name": "mcu", "index": 0, "family": "gd32f303"}], "signals": []}).to_string(),
    )
    .unwrap();
    let out = export(&d, &Opts { sr: true, rate: Some(1_000_000), ..Default::default() }).unwrap();
    let (meta, data, unit) = read_sr(&d.join("capture.sr"));
    let probes: Vec<&str> = meta.lines().filter(|l| l.starts_with("probe")).collect();
    let ch = probes.iter().position(|l| l.contains("PA0")).unwrap();
    let bit = |k: usize| data[k * unit + ch / 8] >> (ch % 8) & 1;
    // 100 ns high at 1 us a sample: seen for one sample
    assert_eq!((bit(0), bit(1), bit(2)), (0, 1, 0));
    assert_eq!(out["sr"]["widened"], json!([{"channel": probes[ch].split_once('=').unwrap().1, "pulses": 1}]));
    std::fs::remove_dir_all(&d).unwrap();
}

#[test]
fn the_sr_rate_is_what_the_fastest_line_needs() {
    use super::export::rate_for;
    // at least 4 samples a bit: 230400 baud is read right at 1 MHz (PulseView's UART decoder loses bytes at 500 kHz)
    assert_eq!(rate_for(0), 1_000_000);
    assert_eq!(rate_for(230_400), 1_000_000);
    assert_eq!(rate_for(250_000), 1_000_000);
    assert_eq!(rate_for(500_000), 2_000_000);
    assert_eq!(rate_for(1_000_000), 4_000_000);
    assert_eq!(rate_for(12_000_000), 32_000_000);
    // the fixture's mcu line runs at 250000 baud, but the nozzle's has no baud (no dictionary) and is drawn at 1 Mbaud
    let d = tmp("rate");
    std::fs::create_dir_all(d.join("events")).unwrap();
    fixture(&d);
    let out = export(&d, &Opts { sr: true, ..Default::default() }).unwrap();
    assert_eq!(out["sr"]["rate"], 4_000_000);
    assert!(read_sr(&d.join("capture.sr")).0.contains("samplerate=4 MHz"));
    std::fs::remove_dir_all(&d).unwrap();
}

#[test]
fn channels_that_never_change_are_left_out_of_the_sr() {
    let d = tmp("still");
    std::fs::create_dir_all(d.join("events")).unwrap();
    let t0 = 5_000i64;
    // PA0 pulses; PA1 is high from the start, and set high again; PA2 is low from the start
    let evs = vec![
        (t0, Ev::Start { pin: 0, level: 0 }),
        (t0, Ev::Start { pin: 1, level: 1 }),
        (t0, Ev::Start { pin: 2, level: 0 }),
        (t0 + 3000, Ev::Out { pin: 0, level: 1 }),
        (t0 + 4000, Ev::Out { pin: 1, level: 1 }),
        (t0 + 6000, Ev::Out { pin: 0, level: 0 }),
    ];
    write_file(&d.join("events").join("mcu.evt"), &evs).unwrap();
    std::fs::write(d.join("events").join("mcu.json"), json!({"t0": t0, "t_end": t0 + 10_000}).to_string()).unwrap();
    std::fs::write(
        d.join("capture.json"),
        json!({"chips": [{"name": "mcu", "index": 0, "family": "gd32f303"}], "signals": []}).to_string(),
    )
    .unwrap();
    let out = export(&d, &Opts { vcd: true, sr: true, ..Default::default() }).unwrap();
    let (meta, ..) = read_sr(&d.join("capture.sr"));
    assert!(meta.contains("total probes=1"), "{meta}");
    // no line: the lowest rate
    assert!(meta.contains("samplerate=1 MHz"), "{meta}");
    assert!(meta.contains("PA0") && !meta.contains("PA1") && !meta.contains("PA2"), "{meta}");
    let left = out["sr"]["left_out"].as_array().unwrap();
    assert_eq!(left.len(), 2);
    assert!(left.iter().any(|c| c["channel"].as_str().unwrap().contains("PA1") && c["level"] == "high"), "{left:?}");
    assert!(left.iter().any(|c| c["channel"].as_str().unwrap().contains("PA2") && c["level"] == "low"), "{left:?}");
    // the VCD keeps every signal; README.txt names the ones left out
    let vcd = std::fs::read_to_string(d.join("capture.vcd")).unwrap();
    assert!(vcd.contains("PA1") && vcd.contains("PA2"));
    let readme = std::fs::read_to_string(d.join("README.txt")).unwrap();
    assert!(readme.contains("Left out of the .sr because they never change"), "{readme}");
    // a short file has no warning about its length
    assert!(out["sr"]["note"].is_null());
    // --all-channels keeps them
    let out = export(&d, &Opts { sr: true, all_channels: true, ..Default::default() }).unwrap();
    assert!(read_sr(&d.join("capture.sr")).0.contains("total probes=3"));
    assert_eq!(out["sr"]["left_out"], json!([]));
    std::fs::remove_dir_all(&d).unwrap();
}

#[test]
fn a_long_sr_says_what_it_costs_in_pulseview() {
    let d = tmp("long");
    std::fs::create_dir_all(d.join("events")).unwrap();
    let t0 = 5_000i64;
    let s = 1_000_000_000i64;
    let evs =
        vec![(t0, Ev::Start { pin: 0, level: 0 }), (t0 + s, Ev::Out { pin: 0, level: 1 }), (t0 + 21 * s, Ev::Out { pin: 0, level: 0 })];
    write_file(&d.join("events").join("mcu.evt"), &evs).unwrap();
    std::fs::write(d.join("events").join("mcu.json"), json!({"t0": t0, "t_end": t0 + 21 * s}).to_string()).unwrap();
    std::fs::write(
        d.join("capture.json"),
        json!({"chips": [{"name": "mcu", "index": 0, "family": "gd32f303"}], "signals": []}).to_string(),
    )
    .unwrap();
    let out = export(&d, &Opts { sr: true, ..Default::default() }).unwrap();
    assert_eq!(out["sr"]["samples"], 21_000_001);
    let note = out["sr"]["note"].as_str().unwrap();
    assert!(note.starts_with("21 million samples") && note.contains("--from S --to S"), "{note}");
    assert!(std::fs::read_to_string(d.join("README.txt")).unwrap().contains(note));
    std::fs::remove_dir_all(&d).unwrap();
}

#[test]
fn signals_are_named_by_the_machine_file_and_grouped() {
    let desc = json!({
        "mcus": [{"name": "mcu", "family": "gd32f303"}, {"name": "nozzle", "family": "gd32f303"}],
        "axes": [{"step": "0:PC2", "dir": "0:PB9", "stop": null}],
        "drivers": [{"tx": "0:PA9", "rx": "0:PA9", "diag": "0:PB12"}],
        "hotend": {"pin": "1:PB7"},
        "fans": [{"drive0": "1:PB5", "tach": "1:PB4"}],
        "accel": {"cs": "1:PA4"},
    });
    let hw = json!({"parts": [
        {"id": "stepper_x", "kind": "stepper", "sim": {"step": "mcu:PC2", "dir": "mcu:PB9"}},
        {"id": "stepper_x_driver", "kind": "stepper-driver", "sim": {"tx": "mcu:PA9", "rx": "mcu:PA9", "diag": "mcu:PB12"}},
        {"id": "hotend", "kind": "heater", "sim": {"pin": "nozzle:PB7", "adc": "nozzle:PA0"}},
    ]});
    let s = signals_of(&desc, &hw);
    let by = |id: &str| s.iter().find(|p| p["id"] == id).cloned().unwrap_or(Value::Null);
    assert_eq!(by("mcu.PC2")["names"], json!(["stepper_x step"]));
    assert_eq!(by("mcu.PC2")["group"], "steps");
    assert_eq!(by("mcu.PB9")["group"], "motion");
    assert_eq!(by("mcu.PA9")["names"], json!(["stepper_x_driver tx", "stepper_x_driver rx"]));
    assert_eq!(by("mcu.PA9")["group"], "drivers");
    assert_eq!(by("mcu.PB12")["group"], "endstops");
    assert_eq!(by("nozzle.PB7")["group"], "heaters");
    assert_eq!(by("nozzle.PA0")["group"], "adc");
    assert_eq!(by("nozzle.PB5")["group"], "fans");
    assert_eq!(by("nozzle.PB5")["names"], json!(["fans[0].drive0"]));
    assert_eq!(by("nozzle.PA4")["group"], "accel");
    assert_eq!(by("mcu.PC2")["number"], 34);
    // the default: no steps, no accelerometer
    let (pins, groups) = select(&s, &[]).unwrap();
    assert!(groups.contains(&"line".to_string()) && !groups.contains(&"steps".to_string()));
    assert!(pins.iter().all(|p| p["group"] != "steps" && p["group"] != "accel"));
    let (pins, _) = select(&s, &["stepper_x.step".to_string()]).unwrap();
    assert_eq!(pins.len(), 1);
    assert!(select(&s, &["nonsense".to_string()]).is_err());
}

#[test]
fn the_decoder_installs_into_a_folder() {
    let d = tmp("decoder");
    let to = install_decoder(Some(&d)).unwrap();
    assert!(to.join("pd.py").is_file() && to.join("__init__.py").is_file());
    assert!(std::fs::read_to_string(to.join("pd.py")).unwrap().contains("id = 'klipper'"));
    std::fs::remove_dir_all(&d).unwrap();
}

#[test]
fn the_timeline_window_shows_points_busy_stretches_and_messages() {
    let d = tmp("view");
    std::fs::create_dir_all(d.join("events")).unwrap();
    fixture(&d);
    let l = super::view::load(&d).unwrap();
    assert!(d.join("messages.txt").is_file());
    let w = super::view::window(&l, 0, l.t_end, 1000, 100);
    let tr = w["tracks"].as_array().unwrap();
    let step = tr.iter().find(|t| t["name"].as_str().unwrap().starts_with("stepper_x step")).unwrap();
    assert_eq!(step["kind"], "wire");
    assert_eq!(step["points"].as_array().unwrap().len(), 2);
    let line = tr.iter().find(|t| t["chip"] == "mcu" && t["name"] == "line from the chip").unwrap();
    assert!(!line["busy"].as_array().unwrap().is_empty());
    assert!(w["messages"].as_array().unwrap().iter().any(|m| m[3] == "clock clock=128"));
    assert_eq!(w["marks"][0][1], "here");
    // a narrow window: only what is in it, and the level before it
    let t_rise = step["points"][0][0].as_i64().unwrap();
    let w = super::view::window(&l, t_rise + 1, t_rise + 5000, 100, 100);
    let step = w["tracks"].as_array().unwrap().iter().find(|t| t["name"].as_str().unwrap().starts_with("stepper_x step")).unwrap().clone();
    assert_eq!(step["before"], 1.0);
    assert!(step["points"].as_array().unwrap().is_empty());
    std::fs::remove_dir_all(&d).unwrap();
}
