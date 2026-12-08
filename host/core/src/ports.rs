//! The ports of this computer a printer keeps in its machine.json (net_port and the three after
//! it, net_more, adb_port, adb_uart_port), checked again at each start: a port that something
//! else listens on now, or that another printer of this work folder has kept (it may be off and
//! start later), is given up here, and `Machine::allocate_ports` gives a free one in its place.
//! What moved is said in one plain line each ("Port 5555 was in use; adb is on 5561 now.").

use serde_json::Value;

/// The printer's ports on this computer: net_port's block (the printer's web page, Creality's
/// LAN service, Fluidd or Mainsail, Moonraker - `machine::GUEST_PORTS`).
const NET_BLOCK: u64 = crate::machine::GUEST_PORTS.len() as u64;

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

/// A kept port given up because it was taken: its key, the port, and who has it (another printer's
/// id, or None: something else on this computer).
#[derive(Debug, Clone, PartialEq)]
pub struct Moved {
    pub key: String,
    pub port: u64,
    pub by: Option<String>,
}

/// Gives up the kept ports this start uses that are taken: kept by another printer (`others`: id
/// and machine.json), or not free on this computer (`free`: whether 127.0.0.1:PORT can be bound).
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
        let by_printer = theirs.iter().find(|(_, r)| r.start < mine.end && mine.start < r.end).map(|(id, _)| id.clone());
        let busy = mine.clone().find(|q| u16::try_from(*q).map_or(true, |q| !free(q)));
        if by_printer.is_none() && busy.is_none() {
            continue;
        }
        moved.push(Moved { key: key.clone(), port: busy.unwrap_or(p), by: by_printer });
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
        let mut m = printer(Some(8405), Some(5555));
        let moved = give_up_taken(&mut m, &[], true, &|p| p != 5555);
        assert_eq!(moved, [Moved { key: "adb_port".into(), port: 5555, by: None }]);
        assert!(m.get("adb_port").is_none() && m["net_port"] == 8405);
        // (allocate_ports gives the next free one)
        m["adb_port"] = json!(5561);
        assert_eq!(said(&moved, &m), ["Port 5555 was in use; adb is on 5561 now."]);
    }

    #[test]
    fn one_port_of_the_network_block_taken_moves_the_whole_block() {
        let mut m = printer(Some(8405), None);
        let moved = give_up_taken(&mut m, &[], true, &|p| p != 8407);
        assert_eq!(moved, [Moved { key: "net_port".into(), port: 8407, by: None }]);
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
        let other = ("k1c".to_string(), printer(Some(8401), Some(5555)));
        let mut m = printer(Some(8403), Some(5556));
        m["net_more"] = json!({"4409": 8710, "22": 8711, "8080": 8712});
        let moved = give_up_taken(&mut m, &[other], true, &|_| true);
        assert_eq!(moved, [Moved { key: "net_port".into(), port: 8403, by: Some("k1c".into()) }]);
        m["net_port"] = json!(8409);
        assert_eq!(said(&moved, &m), ["Port 8403 belongs to printer k1c; the printer's network is on 8409-8412 now."]);
    }

    #[test]
    fn free_ports_and_ports_this_start_does_not_use_stay() {
        let mut m = printer(Some(8405), Some(5555));
        let before = m.clone();
        assert!(give_up_taken(&mut m, &[("x".into(), printer(Some(8409), Some(5556)))], true, &|_| true).is_empty());
        assert_eq!(m, before);
        // adb off, no network: their kept ports are not checked (they are given again when used)
        m["settings"] = json!({"network": "none", "adb": false});
        assert!(give_up_taken(&mut m, &[], false, &|_| false).is_empty());
        assert_eq!(m["adb_port"], 5555);
    }

    #[test]
    fn a_port_a_listener_holds_is_not_free() {
        let l = std::net::TcpListener::bind(("127.0.0.1", 0)).unwrap();
        let p = l.local_addr().unwrap().port();
        assert!(!free_now(p));
        drop(l);
    }
}
