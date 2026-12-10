//! The ports of this computer a printer keeps in its machine.json (net_port and the three after
//! it, net_more, adb_port, adb_uart_port), checked again at each start: a port that something
//! else listens on now, or that another printer of this work folder has kept (it may be off and
//! start later), is given up here, and `Machine::ports_for_start` gives a free one in its place.
//! What moved is said in one plain line each ("Port 5606 was in use; adb is on 5607 now.").
//!
//! No port of a printer is ever in the range the adb servers of this computer search for Android
//! emulators (`ADB_SCAN`): a printer listening there is in everyone's `adb devices` as
//! "emulator-5554 offline", and a plain `adb shell` then fails with "more than one
//! device/emulator". New ports are given from outside it (`ADB_FROM`, `ADB_UART_FROM`, the
//! network's from 8401 and 8701: `Machine::allocate_ports`), and a kept one inside it is moved at
//! the printer's next start, with a line that says so.
//!
//! Ports are chosen and written down under one lock for the whole work folder (`hold`): two
//! printers started together would otherwise both find the same port free, each before the other's
//! machine.json says it is taken, and the second's emulator fails with "Could not set up host
//! forwarding rule".

use anyhow::{bail, Context, Result};
use serde_json::Value;
use std::path::Path;
use std::time::{Duration, Instant};

/// The printer's ports on this computer: net_port's block (the printer's web page, Creality's
/// LAN service, Fluidd or Mainsail, Moonraker - `machine::GUEST_PORTS`).
const NET_BLOCK: u64 = crate::machine::GUEST_PORTS.len() as u64;

/// Where an adb server looks for Android emulators on this computer by itself: every odd port
/// from 5555 to 5585 (the adb ports of the first 16 emulators), each emulator's console on the
/// even port below (5554 to 5584). adb's own help: "$ADB_LOCAL_TRANSPORT_MAX_PORT max emulator
/// scan port (default 5585, 16 emus)"; developer.android.com/tools/adb: "It locates emulators by
/// scanning odd-numbered ports in the range 5555 to 5585, which is the range used by the first 16
/// emulators." Whatever listens on one of the odd ports is listed as "emulator-N" (N the even
/// port below), "offline" where it does not answer as an emulator. A kept port in here is moved.
pub const ADB_SCAN: std::ops::RangeInclusive<u64> = 5554..=5585;

/// Where no new port is given: `ADB_SCAN` with a margin on both sides, to the fifties around it.
pub const KEPT_CLEAR: std::ops::RangeInclusive<u64> = 5550..=5599;

/// Where a printer's adb port is given from, counting up: above the range adb searches, and
/// below the adb ports of the spare serial lines (`ADB_UART_FROM`).
pub const ADB_FROM: u64 = 5605;

/// Where the port of adb over a printer's spare serial line is given from, counting up.
pub const ADB_UART_FROM: u64 = 5655;

/// Whether a new port may be given at `p` as far as adb's search goes (`KEPT_CLEAR`).
pub fn clear_of_adb(p: u64) -> bool {
    !KEPT_CLEAR.contains(&p)
}

/// What a kept port is, for the line that says it moved.
fn what(key: &str) -> &'static str {
    match key {
        "net_port" => "the printer's network",
        "net_more.4409" => "the printer's port 4409",
        "net_more.22" => "ssh",
        "net_more.8080" => "the camera",
        "adb_port" => "adb",
        "adb_uart_port" => "adb over the spare serial line",
        _ => "a port of the printer",
    }
}

/// Every port a machine.json keeps, by key ("net_port" stands for its whole block).
pub fn kept(meta: &Value) -> Vec<(String, u64)> {
    let mut out = Vec::new();
    if let Some(p) = meta["net_port"].as_u64() {
        out.push(("net_port".to_string(), p));
    }
    for (g, p) in meta["net_more"].as_object().into_iter().flatten() {
        if let Some(p) = p.as_u64() {
            out.push((format!("net_more.{g}"), p));
        }
    }
    for k in ["adb_port", "adb_uart_port"] {
        if let Some(p) = meta[k].as_u64() {
            out.push((k.to_string(), p));
        }
    }
    out
}

/// The ports of this computer a kept port stands for: net_port its block, the others themselves.
fn span(key: &str, p: u64) -> std::ops::Range<u64> {
    if key == "net_port" {
        p..p + NET_BLOCK
    } else {
        p..p + 1
    }
}

/// The kept ports this start uses: the network's with a network, adb's with the adb daemon, the
/// spare serial line's with adb on it.
fn used_now(meta: &Value, key: &str, adb: bool) -> bool {
    let network = meta["settings"]["network"].as_str().unwrap_or("none") != "none";
    match key {
        "adb_port" => adb,
        "adb_uart_port" => meta["settings"]["adb_uart"].is_u64(),
        _ => network,
    }
}

/// A kept port given up: its key, the port, and why - who has it (another printer's id, or None:
/// something else on this computer), or `scanned`: it is where adb looks for Android emulators
/// (`ADB_SCAN`; then `port` is the kept port itself, the first of its block for net_port).
#[derive(Debug, Clone, PartialEq)]
pub struct Moved {
    pub key: String,
    pub port: u64,
    pub by: Option<String>,
    pub scanned: bool,
}

/// Gives up the kept ports this start uses that are taken - kept by another printer (`others`: id
/// and machine.json), or not free on this computer (`free`: whether 127.0.0.1:PORT can be bound) -
/// and those where adb looks for Android emulators (`ADB_SCAN`), free or not, whoever chose them.
/// They are removed from `meta`, for `allocate_ports` to give new ones.
pub fn give_up_taken(meta: &mut Value, others: &[(String, Value)], adb: bool, free: &dyn Fn(u16) -> bool) -> Vec<Moved> {
    let theirs: Vec<(String, std::ops::Range<u64>)> =
        others.iter().flat_map(|(id, m)| kept(m).into_iter().map(move |(k, p)| (id.clone(), span(&k, p)))).collect();
    let mut moved = Vec::new();
    for (key, p) in kept(meta) {
        if !used_now(meta, &key, adb) {
            continue;
        }
        let mine = span(&key, p);
        let scanned = mine.start <= *ADB_SCAN.end() && *ADB_SCAN.start() < mine.end;
        let by_printer = theirs.iter().find(|(_, r)| r.start < mine.end && mine.start < r.end).map(|(id, _)| id.clone());
        let busy = mine.clone().find(|q| u16::try_from(*q).map_or(true, |q| !free(q)));
        if !scanned && by_printer.is_none() && busy.is_none() {
            continue;
        }
        moved.push(if scanned {
            Moved { key: key.clone(), port: p, by: None, scanned }
        } else {
            Moved { key: key.clone(), port: busy.unwrap_or(p), by: by_printer, scanned }
        });
        match key.strip_prefix("net_more.") {
            Some(g) => {
                if let Some(o) = meta["net_more"].as_object_mut() {
                    o.remove(g);
                }
            }
            None => {
                if let Some(o) = meta.as_object_mut() {
                    o.remove(&key);
                }
            }
        }
    }
    moved
}

/// The lines that say what moved, with the ports given since (`meta` after `allocate_ports`).
pub fn said(moved: &[Moved], meta: &Value) -> Vec<String> {
    moved
        .iter()
        .map(|m| {
            let now = match m.key.strip_prefix("net_more.") {
                Some(g) => meta["net_more"][g].as_u64(),
                None => meta[m.key.as_str()].as_u64(),
            };
            if m.scanned {
                // (said as a move, with its reason: nothing was wrong with the port itself)
                let what = what(&m.key);
                let what = match what.strip_prefix("the ") {
                    Some(rest) => format!("The {rest}"),
                    None => what.to_string(),
                };
                let (from, to) = (ADB_SCAN.start() + 1, ADB_SCAN.end());
                let why = format!("ports {from}-{to} are where adb looks for Android emulators, so the printer was listed as one");
                return match now {
                    Some(n) if m.key == "net_port" => {
                        format!("{what} moved from ports {}-{} to {n}-{}: {why}.", m.port, m.port + NET_BLOCK - 1, n + NET_BLOCK - 1)
                    }
                    Some(n) => format!("{what} moved from port {} to {n}: {why}.", m.port),
                    None => format!("{what} left port {}: {why}.", m.port),
                };
            }
            let why = match &m.by {
                Some(id) => format!("Port {} belongs to printer {id}", m.port),
                None => format!("Port {} was in use", m.port),
            };
            match now {
                Some(n) if m.key == "net_port" => format!("{why}; {} is on {n}-{} now.", what(&m.key), n + NET_BLOCK - 1),
                Some(n) => format!("{why}; {} is on {n} now.", what(&m.key)),
                None => format!("{why}; {} has no port now.", what(&m.key)),
            }
        })
        .collect()
}

/// Whether no new port can be given at `p`: one of `used` (kept by a printer of this work folder),
/// near where adb looks for emulators (`KEPT_CLEAR`), no port at all, or not free on this computer.
pub fn taken(used: &[u64], p: u64, free: &dyn Fn(u16) -> bool) -> bool {
    used.contains(&p) || !clear_of_adb(p) || u16::try_from(p).map_or(true, |p| !free(p))
}

/// The first port from `from` up that can be given (`taken`).
pub fn first_from(from: u64, used: &[u64], free: &dyn Fn(u16) -> bool) -> u64 {
    (from..).find(|p| !taken(used, *p, free)).unwrap_or(from)
}

/// How long a start waits for another program that is choosing ports (it takes milliseconds; one
/// that was suspended in the middle of it must not hold up every start without a word).
const HOLD_WAIT: Duration = Duration::from_secs(30);

/// The right to choose ports in a work folder, from reading the other printers' machine.json to
/// having written one's own; given back when dropped. It is the system's lock on an open file, so
/// it goes with the program that has it however that ends (an exit, a crash, a kill), on Linux,
/// macOS and Windows alike: the file that stays behind locks nothing. None where the work folder's
/// file system has no locks: ports are then chosen without one.
pub struct Held(#[allow(dead_code)] Option<std::fs::File>);

/// Waits for the right to choose ports in this work folder (`Held`). Not to be asked for again by
/// a thread that has it.
pub fn hold(work: &Path) -> Result<Held> {
    hold_for(work, HOLD_WAIT)
}

fn hold_for(work: &Path, wait: Duration) -> Result<Held> {
    let file = work.join("ports.lock");
    let f = std::fs::OpenOptions::new()
        .create(true)
        .truncate(false)
        .write(true)
        .open(&file)
        .with_context(|| format!("opening {}", file.display()))?;
    let until = Instant::now() + wait;
    loop {
        match f.try_lock() {
            Ok(()) => return Ok(Held(Some(f))),
            Err(std::fs::TryLockError::WouldBlock) if Instant::now() < until => std::thread::sleep(Duration::from_millis(10)),
            Err(std::fs::TryLockError::WouldBlock) => {
                bail!("another scribbler program is still choosing ports after {} s: try again in a moment", wait.as_secs())
            }
            Err(std::fs::TryLockError::Error(e)) => {
                eprintln!("{} cannot be locked ({e}): ports are chosen without a lock", file.display());
                return Ok(Held(None));
            }
        }
    }
}

/// Whether nothing listens on 127.0.0.1:PORT now (the address the printers' ports are on).
pub fn free_now(port: u16) -> bool {
    std::net::TcpListener::bind(("127.0.0.1", port)).is_ok()
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    /// The machine.json of a printer that keeps the given ports, for tests.
    fn printer(net: Option<u64>, adb: Option<u64>) -> Value {
        let mut m = json!({"settings": {"network": "ethernet", "adb": true}});
        if let Some(p) = net {
            m["net_port"] = json!(p);
            m["net_more"] = json!({"4409": p + 300, "22": p + 301, "8080": p + 302});
        }
        if let Some(p) = adb {
            m["adb_port"] = json!(p);
        }
        m
    }

    #[test]
    fn a_port_something_else_listens_on_is_given_up_and_said_with_the_new_one() {
        let mut m = printer(Some(8405), Some(5605));
        let moved = give_up_taken(&mut m, &[], true, &|p| p != 5605);
        assert_eq!(moved, [Moved { key: "adb_port".into(), port: 5605, by: None, scanned: false }]);
        assert!(m.get("adb_port").is_none() && m["net_port"] == 8405);
        // (allocate_ports gives the next free one)
        m["adb_port"] = json!(5611);
        assert_eq!(said(&moved, &m), ["Port 5605 was in use; adb is on 5611 now."]);
    }

    #[test]
    fn one_port_of_the_network_block_taken_moves_the_whole_block() {
        let mut m = printer(Some(8405), None);
        let moved = give_up_taken(&mut m, &[], true, &|p| p != 8407);
        assert_eq!(moved, [Moved { key: "net_port".into(), port: 8407, by: None, scanned: false }]);
        assert!(m.get("net_port").is_none() && m["net_more"]["22"] == 8706);
        m["net_port"] = json!(8409);
        assert_eq!(said(&moved, &m), ["Port 8407 was in use; the printer's network is on 8409-8412 now."]);
        // a port of net_more alone
        let mut m = printer(Some(8405), None);
        let moved = give_up_taken(&mut m, &[], true, &|p| p != 8706);
        assert_eq!((moved.len(), m["net_more"].get("22"), &m["net_more"]["8080"]), (1, None, &json!(8707)));
        m["net_more"]["22"] = json!(8708);
        assert_eq!(said(&moved, &m), ["Port 8706 was in use; ssh is on 8708 now."]);
    }

    #[test]
    fn a_port_another_printer_keeps_is_given_up_even_with_that_printer_off() {
        // (nothing listens: the other printer is off; its ports are still its own)
        let other = ("k1c".to_string(), printer(Some(8401), Some(5605)));
        let mut m = printer(Some(8403), Some(5606));
        m["net_more"] = json!({"4409": 8710, "22": 8711, "8080": 8712});
        let moved = give_up_taken(&mut m, &[other], true, &|_| true);
        assert_eq!(moved, [Moved { key: "net_port".into(), port: 8403, by: Some("k1c".into()), scanned: false }]);
        m["net_port"] = json!(8409);
        assert_eq!(said(&moved, &m), ["Port 8403 belongs to printer k1c; the printer's network is on 8409-8412 now."]);
    }

    #[test]
    fn free_ports_and_ports_this_start_does_not_use_stay() {
        let mut m = printer(Some(8405), Some(5605));
        let before = m.clone();
        assert!(give_up_taken(&mut m, &[("x".into(), printer(Some(8409), Some(5606)))], true, &|_| true).is_empty());
        assert_eq!(m, before);
        // adb off, no network: their kept ports are not checked (they are given again when used)
        m["settings"] = json!({"network": "none", "adb": false});
        assert!(give_up_taken(&mut m, &[], false, &|_| false).is_empty());
        assert_eq!(m["adb_port"], 5605);
    }

    #[test]
    fn a_port_a_listener_holds_is_not_free() {
        let l = std::net::TcpListener::bind(("127.0.0.1", 0)).unwrap();
        let p = l.local_addr().unwrap().port();
        assert!(!free_now(p));
        drop(l);
    }

    #[test]
    fn a_kept_port_where_adb_looks_for_emulators_is_moved_free_or_not() {
        // free, kept by nobody else: moved all the same, and said as a move with its reason
        for old in [5554, 5555, 5556, 5570, 5585] {
            let mut m = printer(Some(8405), Some(old));
            let moved = give_up_taken(&mut m, &[], true, &|_| true);
            assert_eq!(moved, [Moved { key: "adb_port".into(), port: old, by: None, scanned: true }]);
            assert!(m.get("adb_port").is_none() && m["net_port"] == 8405);
            m["adb_port"] = json!(ADB_FROM);
            assert_eq!(
                said(&moved, &m),
                [format!("adb moved from port {old} to 5605: ports 5555-5585 are where adb looks for Android emulators, so the printer was listed as one.")]
            );
        }
        // in use as well, or another printer's as well: still the one line, the move's
        let other = ("k1c".to_string(), printer(Some(8401), Some(5555)));
        let mut m = printer(Some(8405), Some(5555));
        let moved = give_up_taken(&mut m, &[other], true, &|p| p != 5555);
        assert_eq!(moved, [Moved { key: "adb_port".into(), port: 5555, by: None, scanned: true }]);
        // the serial line's adb port and a port of the network put there by hand: the same
        let mut m = printer(Some(8405), None);
        m["settings"]["adb_uart"] = json!(5);
        m["adb_uart_port"] = json!(5557);
        m["net_more"]["22"] = json!(5559);
        let moved = give_up_taken(&mut m, &[], true, &|_| true);
        assert_eq!(
            moved.iter().map(|x| (x.key.as_str(), x.port, x.scanned)).collect::<Vec<_>>(),
            [("net_more.22", 5559, true), ("adb_uart_port", 5557, true)]
        );
        m["adb_uart_port"] = json!(ADB_UART_FROM);
        m["net_more"]["22"] = json!(8706);
        assert_eq!(
            said(&moved, &m),
            [
                "ssh moved from port 5559 to 8706: ports 5555-5585 are where adb looks for Android emulators, so the printer was listed as one.",
                "adb over the spare serial line moved from port 5557 to 5655: ports 5555-5585 are where adb looks for Android emulators, so the printer was listed as one."
            ]
        );
        // a network block that reaches into the range
        let mut m = printer(Some(5551), None);
        let moved = give_up_taken(&mut m, &[], true, &|_| true);
        assert_eq!(moved, [Moved { key: "net_port".into(), port: 5551, by: None, scanned: true }]);
        m["net_port"] = json!(8401);
        assert_eq!(
            said(&moved, &m),
            ["The printer's network moved from ports 5551-5554 to 8401-8404: ports 5555-5585 are where adb looks for Android emulators, so the printer was listed as one."]
        );
    }

    #[test]
    fn ports_outside_the_range_adb_searches_stay_whoever_chose_them() {
        // just outside it, and one set by hand far from it
        for kept in [5553, 5586, 5599, 5605, 6000, 15555] {
            let mut m = printer(Some(8405), Some(kept));
            let before = m.clone();
            assert!(give_up_taken(&mut m, &[], true, &|_| true).is_empty(), "{kept}");
            assert_eq!(m, before);
        }
        // adb off: its kept port is not looked at (nothing listens there; it is moved when adb is on again)
        let mut m = printer(None, Some(5555));
        m["settings"]["adb"] = json!(false);
        assert!(give_up_taken(&mut m, &[], false, &|_| true).is_empty());
    }

    #[test]
    fn no_new_port_is_given_where_adb_searches_or_near_it() {
        // adb ports count up from ADB_FROM, past those kept and those something listens on
        assert_eq!(first_from(ADB_FROM, &[], &|_| true), 5605);
        assert_eq!(first_from(ADB_FROM, &[5605, 5606], &|p| p != 5607), 5608);
        assert_eq!(first_from(ADB_UART_FROM, &[5655], &|_| true), 5656);
        // counting from below or inside the range: over it, whatever is free there
        assert_eq!(first_from(5548, &[5548], &|_| true), 5549);
        assert_eq!(first_from(5549, &[5549], &|_| true), 5600);
        assert_eq!(first_from(5555, &[], &|_| true), 5600);
        assert!((5550..=5599).all(|p| !clear_of_adb(p)));
        assert!(clear_of_adb(5549) && clear_of_adb(5600) && clear_of_adb(8401) && clear_of_adb(8701));
        assert!(clear_of_adb(ADB_FROM) && clear_of_adb(ADB_UART_FROM) && ADB_FROM < ADB_UART_FROM);
        assert!(ADB_SCAN.clone().all(|p| !clear_of_adb(p)));
    }

    /// A work folder for a test with other processes, and this test program started again in it to do `what` (`as_another_program`).
    fn work(name: &str) -> std::path::PathBuf {
        let w = std::env::temp_dir().join(format!("scribbler-ports-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&w);
        std::fs::create_dir_all(w.join("machines")).unwrap();
        w
    }
    fn another_program(work: &Path, what: &str) -> std::process::Child {
        std::process::Command::new(std::env::current_exe().unwrap())
            .args(["ports::tests::as_another_program", "--exact"])
            .env("SCRIBBLER_WORK", work)
            .env("SCRIBBLER_TEST_PORTS", what)
            .stdout(std::process::Stdio::null())
            .spawn()
            .unwrap()
    }
    fn wait_for(what: &str, there: impl Fn() -> bool) {
        let until = Instant::now() + Duration::from_secs(60);
        while !there() {
            assert!(Instant::now() < until, "{what}: not after 60 s");
            std::thread::sleep(Duration::from_millis(2));
        }
    }

    /// Nothing by itself: what the tests below have other processes do.
    #[test]
    fn as_another_program() {
        let Ok(what) = std::env::var("SCRIBBLER_TEST_PORTS") else { return };
        let work = crate::paths::work();
        if what == "hold" {
            let _held = hold(&work).unwrap();
            std::fs::write(work.join("held"), b"").unwrap();
            std::thread::sleep(Duration::from_secs(120));
            return;
        }
        // a printer's start, as far as its ports: read first, all of them let go at once
        let mut m = crate::machine::Machine::open(&what).unwrap();
        std::fs::write(work.join(format!("{what}.ready")), b"").unwrap();
        wait_for("go", || work.join("go").exists());
        m.ports_for_start().unwrap();
    }

    #[test]
    fn printers_started_at_the_same_moment_get_ports_of_their_own() {
        let w = work("together");
        let file = |id: &str| w.join("machines").join(id).join("machine.json");
        let new = |id: &str, meta: &Value| {
            std::fs::create_dir_all(w.join("machines").join(id)).unwrap();
            std::fs::write(file(id), serde_json::to_vec(meta).unwrap()).unwrap();
        };
        let read = |id: &str| -> Value { serde_json::from_slice(&std::fs::read(file(id)).unwrap()).unwrap() };
        // one that has its ports and is off, and eight at their first start
        let mut kept = printer(Some(8401), Some(5605));
        kept["model"] = json!("k1c");
        new("kept", &kept);
        let ids: Vec<String> = (1..=8).map(|n| format!("new{n}")).collect();
        for id in &ids {
            new(id, &json!({"name": id, "model": "k1c", "settings": {"network": "wifi", "adb": true}}));
        }
        let mut started: Vec<_> = ids.iter().map(|id| another_program(&w, id)).collect();
        wait_for("the starts", || ids.iter().all(|id| w.join(format!("{id}.ready")).exists()));
        std::fs::write(w.join("go"), b"").unwrap();
        for c in &mut started {
            assert!(c.wait().unwrap().success());
        }
        assert_eq!(read("kept"), kept, "ports already given stay");
        let mut owner = std::collections::BTreeMap::new();
        for id in ids.iter().map(String::as_str).chain(["kept"]) {
            let ports = super::kept(&read(id));
            assert!(["net_port", "net_more.22", "adb_port"].iter().all(|k| ports.iter().any(|(have, _)| have == k)), "{id}: {ports:?}");
            for (key, p) in ports {
                for q in span(&key, p) {
                    if let Some(other) = owner.insert(q, id.to_string()) {
                        panic!("port {q} was given to both {other} and {id}");
                    }
                }
            }
        }
        let _ = std::fs::remove_dir_all(&w);
    }

    #[test]
    fn a_program_killed_while_choosing_ports_holds_up_nobody() {
        let w = work("killed");
        let mut c = another_program(&w, "hold");
        wait_for("the other program's lock", || w.join("held").exists());
        assert!(hold_for(&w, Duration::from_millis(100)).is_err(), "it is held by a program that lives");
        c.kill().unwrap();
        c.wait().unwrap();
        assert!(w.join("ports.lock").is_file());
        assert!(hold_for(&w, Duration::from_secs(5)).unwrap().0.is_some());
        let _ = std::fs::remove_dir_all(&w);
    }
}
