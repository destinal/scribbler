use super::*;

fn emu(name: &str, version: Option<&str>) -> Emulator {
    Emulator { name: name.into(), found: Ok(PathBuf::from(format!("/x/{name}"))), version: version.map(str::to_string) }
}

fn gone(name: &str) -> Emulator {
    Emulator { name: name.into(), found: Err("not found".into()), version: None }
}

/// A computer where all is fine.
fn fine() -> Facts {
    Facts {
        os: "linux".into(),
        arch: "x86_64".into(),
        threads: 16,
        cpu: Some("Some CPU".into()),
        mem: Some((32_000_000_000, 22_000_000_000)),
        disk_free: Some(400_000_000_000),
        disk_dir: PathBuf::from("/w"),
        emulators: EMULATORS.iter().map(|n| emu(n, Some(QEMU_VERSION))).collect(),
        internet: Some(vec![("file2-cdn.creality.com".into(), Ok(())), ("github.com".into(), Ok(()))]),
        proxy: None,
        usb_open: Some(true),
        notifications: Some(true),
        graphics: Some("4.6".into()),
        defender_realtime: None,
        quarantined: None,
        timing: Some(Timing { late_mean_ms: 0.06, late_max_ms: 0.2, chips_rate: Some(1.0), table: String::new() }),
    }
}

fn level(c: &[Check], id: &str) -> Level {
    c.iter().find(|x| x.id == id).unwrap_or_else(|| panic!("no check {id}")).level
}

const K1C: Needs = Needs { disk_gb: 5.0, mem_gb: 0.6, cores: 1.1 };

#[test]
fn all_fine_is_exit_0() {
    let c = judge(&fine(), Some(("K1C", &K1C, "qemu-system-mipsel")));
    assert_eq!(exit_code(&c), 0, "{}", text(&c));
    for id in ["processor", "memory", "disk", "emulators", "timing", "graphics", "internet", "notifications"] {
        assert_eq!(level(&c, id), Level::Ok, "{id}");
    }
    assert_eq!(level(&c, "virtualization"), Level::Info);
    assert_eq!(level(&c, "usb"), Level::Info);
    assert!(text(&c).ends_with("All good\n"));
}

#[test]
fn few_threads_little_memory_warn() {
    let mut f = fine();
    f.threads = 2;
    f.mem = Some((8_000_000_000, 400_000_000));
    let c = judge(&f, Some(("K1C", &K1C, "")));
    assert_eq!(level(&c, "processor"), Level::Warn);
    assert_eq!(level(&c, "memory"), Level::Warn);
    assert_eq!(exit_code(&c), 1);
    // without a model: under 1 GB free warns
    assert_eq!(level(&judge(&f, None), "memory"), Level::Warn);
}

#[test]
fn only_the_disk_stops_and_only_for_a_model() {
    let mut f = fine();
    f.disk_free = Some(4_100_000_000);
    let with = judge(&f, Some(("K1C", &K1C, "")));
    assert_eq!(level(&with, "disk"), Level::Stop);
    assert_eq!(with.iter().find(|c| c.id == "disk").unwrap().action, Some("choose-folder"));
    assert_eq!(exit_code(&with), 2);
    assert_eq!(level(&judge(&f, None), "disk"), Level::Warn);
    f.disk_free = Some(6_000_000_000);
    assert_eq!(level(&judge(&f, Some(("K1C", &K1C, ""))), "disk"), Level::Ok);
}

#[test]
fn emulators_missing_or_old() {
    let mut f = fine();
    f.emulators = EMULATORS.iter().map(|n| gone(n)).collect();
    assert_eq!(level(&judge(&f, None), "emulators"), Level::Stop);
    // the chosen model's own emulator missing stops; another's is only said
    f.emulators = vec![emu("qemu-system-arm", Some(QEMU_VERSION)), gone("qemu-system-mipsel")];
    assert_eq!(level(&judge(&f, Some(("K1C", &K1C, "qemu-system-mipsel"))), "emulators"), Level::Stop);
    assert_eq!(level(&judge(&f, Some(("Hi", &K1C, "qemu-system-arm"))), "emulators"), Level::Info);
    // a build of another QEMU warns
    f.emulators = vec![emu("qemu-system-arm", Some("10.1.0")), emu("qemu-system-mipsel", Some(QEMU_VERSION))];
    let c = judge(&f, None);
    assert_eq!(level(&c, "emulators"), Level::Warn);
    assert!(c.iter().find(|x| x.id == "emulators").unwrap().detail.contains("arm is not the version"));
}

#[test]
fn late_waits_and_slow_chips_warn() {
    let mut f = fine();
    f.timing = Some(Timing { late_mean_ms: 1.1, late_max_ms: 15.0, chips_rate: Some(1.0), table: String::new() });
    assert_eq!(level(&judge(&f, None), "timing"), Level::Warn);
    f.timing = Some(Timing { late_mean_ms: 0.05, late_max_ms: 0.2, chips_rate: Some(0.9), table: String::new() });
    assert_eq!(level(&judge(&f, None), "timing"), Level::Warn);
    f.timing = None;
    assert_eq!(level(&judge(&f, None), "timing"), Level::Info);
}

#[test]
fn internet_graphics_per_system() {
    let mut f = fine();
    f.internet = Some(vec![("file2-cdn.creality.com".into(), Ok(())), ("github.com".into(), Err("timed out".into()))]);
    f.graphics = Some(String::new());
    let c = judge(&f, None);
    assert_eq!(level(&c, "internet"), Level::Warn);
    assert!(c.iter().find(|x| x.id == "internet").unwrap().says.starts_with("github.com not reachable"));
    assert_eq!(level(&c, "graphics"), Level::Warn);
    // the command line asks no graphics: no row
    f.graphics = None;
    assert!(judge(&f, None).iter().all(|x| x.id != "graphics"));
    // Windows: the antivirus row and the WinUSB note; macOS: the quarantine row
    f.os = "windows".into();
    f.defender_realtime = Some(true);
    let c = judge(&f, None);
    assert_eq!(level(&c, "antivirus"), Level::Warn);
    assert!(c.iter().any(|x| x.id == "usb" && x.says.contains("WinUSB")));
    f.os = "macos".into();
    let c = judge(&f, None);
    assert!(c.iter().any(|x| x.id == "quarantine") && c.iter().all(|x| x.id != "antivirus"));
}

#[test]
fn the_json_shape() {
    let f = fine();
    let need = ("K1C".to_string(), K1C, "qemu-system-mipsel".to_string());
    let c = judge(&f, Some((&need.0, &need.1, &need.2)));
    let v = as_json(&f, &c, Some(&need));
    assert_eq!(v["exit"], 0);
    assert_eq!(v["model"], "K1C");
    assert_eq!(v["needs"]["disk_gb"], 5.0);
    let first = &v["checks"][0];
    for k in ["id", "what", "level", "says", "detail", "action"] {
        assert!(first.get(k).is_some(), "{k}");
    }
    assert_eq!(v["facts"]["emulators"].as_array().unwrap().len(), 4);
}

#[test]
fn readings() {
    assert_eq!(qemu_version("QEMU emulator version 11.1.3 (v11.1.3-dirty)\nCopyright"), Some("11.1.3".into()));
    assert_eq!(qemu_version("nonsense"), None);
    assert_eq!(meminfo("MemTotal:       65536 kB\nMemFree:  100 kB\nMemAvailable:   32768 kB\n"), Some((65536 * 1024, 32768 * 1024)));
    let vm = "Mach Virtual Memory Statistics: (page size of 16384 bytes)\nPages free:                               1000.\nPages active:  5.\nPages inactive:                           500.\nPages speculative:                         100.\n";
    assert_eq!(vm_stat_free(vm), Some(1600 * 16384));
    assert_eq!(host_of("https://file2-cdn.creality.com/file/x/y.img"), Some("file2-cdn.creality.com".into()));
    assert_eq!(host_of("https://u:p@Example.com:443/a"), Some("example.com".into()));
    assert_eq!(host_of("ftp://x"), None);
}

#[test]
fn the_hosts_asked_are_the_makers() {
    let h = fetch_hosts();
    for want in ["file2-cdn.creality.com", "admin.crealitycloud.com", "github.com", "public.resource.snapmaker.com"] {
        assert!(h.iter().any(|x| x == want), "{want} not in {h:?}");
    }
}

#[test]
fn the_chips_rate_of_the_timing_table() {
    let t = "scribbler 0.1 timing\n\nTwo chips' emulators at rest for 10 s (...)\n  chip s / real s: ...\n  behind: ...\n                                  chip a  chip b  timers\n  as a printer's are started      1.0010  0.9990  1.0000   0.10   0.50   1.00   1.00     0%    20000   0.050   0.200\n";
    assert_eq!(chips_rate(t), Some(1.0));
    assert_eq!(chips_rate("nothing measured"), None);
}

#[test]
fn the_qemu_version_is_build_shs() {
    let build = std::fs::read_to_string(Path::new(env!("CARGO_MANIFEST_DIR")).join("../../build.sh")).unwrap();
    assert!(build.contains(&format!("QEMU_TAG=v{QEMU_VERSION}\n")), "build.sh's QEMU_TAG is not v{QEMU_VERSION}");
}

#[test]
fn needs_of_a_model() {
    let m = crate::machine::model("k1c").unwrap();
    let n = Needs::of(&m);
    assert!(n.disk_gb > 1.0 && n.mem_gb > 0.1 && n.cores >= 1.0, "{n:?}");
    // every model that works says what it needs
    for m in crate::machine::models().as_array().unwrap() {
        if m["state"] == "works" {
            assert!(m["needs"]["disk_gb"].is_number() && m["needs"]["mem_gb"].is_number(), "{} has no needs", m["id"]);
        }
    }
}
