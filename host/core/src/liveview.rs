//! "Live view in your browser" (`browser_live_view`, LESS FAITHFUL, off unless chosen): the T113
//! printers' own WebRTC page (webrtc_local's "Video On Demand" on the printer's port 8000) shown in
//! a browser on this computer.
//!
//! Without it the page loads and the printer answers the browser's offer, but no picture comes
//! (docs/fidelity.md, Cameras): the answer offers only the printer's addresses inside the
//! emulator's own network (10.0.3.15) on ports it picks for each call, and QEMU's user network
//! with `outside=off` (libslirp, restrict=on) drops every UDP packet the printer sends.
//!
//! With it, the page's port on this computer is served here, not forwarded straight to the printer:
//! the HTTP between browser and printer passes through, and two things in the call's signalling
//! (a POST whose body is base64 of {"type": "offer"|"answer", "sdp"}) are changed:
//!
//! - the answer: the printer's ICE-TCP candidate (`TCP ... tcptype passive`, its address in the
//!   emulator's network) is forwarded to a port of this computer as the call is answered (QEMU's
//!   `hostfwd_add` on this printer's network, on a monitor of this run's own), and the answer says
//!   127.0.0.1 and that port instead; its other candidates, which nothing here can reach, are left
//!   out. The browser connects to it over TCP: no UDP, so it works with `outside=off` and stays on
//!   this computer (the forwards listen on 127.0.0.1 only).
//! - the offer: H.264 payload types below 96 are left out. webrtc_local takes the offer's last H.264
//!   payload type and its RTP library knows a number below 96 only as one of the fixed types of
//!   RFC 3551, so it finds no packetizer and crashes (a null pointer) as the call starts. Current
//!   Chrome numbers its last H.264 format 39 - the same firmware on a real printer crashes the same
//!   way with it.
//!
//! A real network does neither. The forwards of the last few calls are kept; older ones are removed.

use crate::qmp::{Endpoint, Qmp};
use serde_json::Value;
use std::collections::VecDeque;
use std::io::{BufRead, BufReader, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::path::PathBuf;
use std::sync::{Arc, Mutex};
use std::time::Duration;

/// The printer's setting.
pub const KEY: &str = "browser_live_view";

/// The page's port on the printer (webrtc_local).
pub const GUEST_PORT: u16 = 8000;

/// The run's monitor of its own for the forwards (QMP).
pub const QMP_END: &str = "pad-live";

/// The id of the printer's network (its netdev) while this is on: the forwards are added to it.
pub const NETDEV: &str = "net0";

/// The forwards of this many calls are kept (a page reloaded, a second browser): older ones go.
const KEEP_CALLS: usize = 8;

/// The setting is on, for a board that serves the page (the T113 boards: webrtc_local) with a network.
pub fn wanted(board: &crate::board::Board, settings: &Value) -> bool {
    board.family() == "allwinner-t113"
        && settings[KEY] == "on"
        && settings["network"].as_str().is_some_and(|n| n != "none" && board.network_with(n, settings).is_some())
}

/// The printer's address in its own network, from the -nic QEMU is given ("dhcpstart=", else QEMU's 10.0.2.15).
pub fn guest_address(nic: &str) -> String {
    nic.split(',').find_map(|o| o.strip_prefix("dhcpstart=")).unwrap_or("10.0.2.15").to_string()
}

// ---- the signalling

/// The offer, without the H.264 payload types below 96 and their retransmission formats (see the top).
pub fn fix_offer(sdp: &str) -> String {
    let lines: Vec<&str> = sdp.split("\r\n").collect();
    let pt = |l: &str, attr: &str| -> Option<u32> { l.strip_prefix(attr)?.split([' ', ':']).next()?.parse().ok() };
    let mut low: Vec<u32> = lines
        .iter()
        .filter(|l| l.split(' ').nth(1).is_some_and(|c| c.to_ascii_uppercase().starts_with("H264/")))
        .filter_map(|l| pt(l, "a=rtpmap:"))
        .filter(|n| *n < 96)
        .collect();
    if low.is_empty() {
        return sdp.to_string();
    }
    for l in &lines {
        // (an "rtx" format of one of them: a=fmtp:40 apt=39)
        if let (Some(n), Some(apt)) = (pt(l, "a=fmtp:"), l.split("apt=").nth(1).and_then(|a| a.split(';').next()?.trim().parse().ok())) {
            if low.contains(&apt) && !low.contains(&n) {
                low.push(n);
            }
        }
    }
    let mut out = Vec::new();
    for l in lines {
        if l.starts_with("m=video ") {
            let f: Vec<&str> = l.split(' ').collect();
            let kept: Vec<&str> = f
                .iter()
                .enumerate()
                .filter(|(i, x)| *i < 3 || x.parse().map_or(true, |n: u32| !low.contains(&n)))
                .map(|(_, x)| *x)
                .collect();
            out.push(kept.join(" "));
            continue;
        }
        if ["a=rtpmap:", "a=fmtp:", "a=rtcp-fb:"].iter().any(|a| pt(l, a).is_some_and(|n| low.contains(&n))) {
            continue;
        }
        out.push(l.to_string());
    }
    out.join("\r\n")
}

/// The answer with the printer's ICE-TCP candidate at a port of this computer (`forward`: the
/// printer's port to one here), its other candidates left out. Unchanged where it has none.
pub fn fix_answer(sdp: &str, guest: &str, forward: &mut dyn FnMut(u16) -> Option<u16>) -> String {
    let passive = |l: &str| {
        let f: Vec<&str> = l.split(' ').collect();
        (l.starts_with("a=candidate:")
            && f.len() >= 8
            && f[2].eq_ignore_ascii_case("tcp")
            && f[4] == guest
            && l.contains(" tcptype passive"))
        .then(|| f[5].parse::<u16>().ok())
        .flatten()
    };
    if !sdp.split("\r\n").any(|l| passive(l).is_some()) {
        return sdp.to_string();
    }
    let mut out = Vec::new();
    for l in sdp.split("\r\n") {
        if !l.starts_with("a=candidate:") {
            out.push(l.to_string());
            continue;
        }
        let Some(port) = passive(l) else { continue };
        let Some(here) = forward(port) else { continue };
        let mut f: Vec<String> = l.split(' ').map(str::to_string).collect();
        f[4] = "127.0.0.1".into();
        f[5] = here.to_string();
        out.push(f.join(" "));
    }
    out.join("\r\n")
}

/// A body of the page's calls: base64 of {"type", "sdp"}, with `fix` applied to the sdp of one
/// of that type. None: not such a body.
fn fix_body(body: &[u8], kind: &str, fix: &mut dyn FnMut(&str) -> String) -> Option<Vec<u8>> {
    let text = std::str::from_utf8(body).ok()?.trim();
    let mut v: Value = serde_json::from_slice(&crate::sound::unbase64(text)?).ok()?;
    if v["type"] != kind {
        return None;
    }
    let sdp = v["sdp"].as_str()?.to_string();
    v["sdp"] = Value::String(fix(&sdp));
    Some(crate::lan::base64(v.to_string().as_bytes()).into_bytes())
}

// ---- HTTP, as much as the page needs passed through

struct Message {
    /// the first line, without its end
    start: String,
    /// the headers as they came, each without its line end
    headers: Vec<String>,
    body: Vec<u8>,
    /// the body ran to the end of the connection
    to_close: bool,
}

impl Message {
    fn header(&self, name: &str) -> Option<&str> {
        self.headers.iter().find_map(|h| {
            let (k, v) = h.split_once(':')?;
            k.trim().eq_ignore_ascii_case(name).then_some(v.trim())
        })
    }

    fn status(&self) -> u16 {
        self.start.split(' ').nth(1).and_then(|s| s.parse().ok()).unwrap_or(0)
    }

    /// As sent on: the body's length said (no chunks).
    fn bytes(&self) -> Vec<u8> {
        let mut out = format!("{}\r\n", self.start).into_bytes();
        for h in &self.headers {
            let name = h.split(':').next().unwrap_or("").trim();
            if !name.eq_ignore_ascii_case("content-length") && !name.eq_ignore_ascii_case("transfer-encoding") {
                out.extend_from_slice(h.as_bytes());
                out.extend_from_slice(b"\r\n");
            }
        }
        let bodiless = self.start.starts_with("HTTP/") && matches!(self.status(), 100..=199 | 204 | 304);
        if !bodiless && (!self.body.is_empty() || self.start.starts_with("HTTP/")) {
            out.extend_from_slice(format!("Content-Length: {}\r\n", self.body.len()).as_bytes());
        }
        out.extend_from_slice(b"\r\n");
        out.extend_from_slice(&self.body);
        out
    }
}

fn read_line(r: &mut impl BufRead) -> std::io::Result<Option<String>> {
    let mut line = Vec::new();
    if r.take(64 * 1024).read_until(b'\n', &mut line)? == 0 {
        return Ok(None);
    }
    while line.last().is_some_and(|b| *b == b'\n' || *b == b'\r') {
        line.pop();
    }
    Ok(Some(String::from_utf8_lossy(&line).into_owned()))
}

/// One request (`request`) or response; None at the end of the connection. `no_body`: the answer
/// to a HEAD.
fn read_message(r: &mut impl BufRead, request: bool, no_body: bool) -> std::io::Result<Option<Message>> {
    let Some(start) = read_line(r)? else { return Ok(None) };
    let mut headers = Vec::new();
    loop {
        match read_line(r)? {
            Some(l) if !l.is_empty() => headers.push(l),
            Some(_) => break,
            None => return Err(std::io::ErrorKind::UnexpectedEof.into()),
        }
    }
    let mut m = Message { start, headers, body: Vec::new(), to_close: false };
    let status = m.status();
    if no_body || (!request && matches!(status, 100..=199 | 204 | 304)) {
        return Ok(Some(m));
    }
    if m.header("transfer-encoding").is_some_and(|t| t.to_ascii_lowercase().contains("chunked")) {
        loop {
            let size = read_line(r)?.ok_or(std::io::ErrorKind::UnexpectedEof)?;
            let n = usize::from_str_radix(size.split(';').next().unwrap_or("").trim(), 16).map_err(|_| std::io::ErrorKind::InvalidData)?;
            if n == 0 {
                // (the trailers, to the empty line)
                while read_line(r)?.is_some_and(|l| !l.is_empty()) {}
                break;
            }
            let at = m.body.len();
            m.body.resize(at + n, 0);
            r.read_exact(&mut m.body[at..])?;
            read_line(r)?;
        }
    } else if let Some(n) = m.header("content-length").and_then(|n| n.parse::<usize>().ok()) {
        m.body.resize(n, 0);
        r.read_exact(&mut m.body)?;
    } else if !request {
        r.read_to_end(&mut m.body)?;
        m.to_close = true;
    }
    Ok(Some(m))
}

// ---- the forwards

/// The forwards on the printer's network, through its run's monitor.
struct Forwards {
    end: Endpoint,
    guest: String,
    log: PathBuf,
    qmp: Option<Qmp>,
    /// the page's port here, to the printer's 8000
    page: Option<u16>,
    /// each call's forwards, oldest first
    calls: VecDeque<Vec<u16>>,
}

impl Forwards {
    fn note(&self, line: &str) {
        let at = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
        if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(&self.log) {
            let _ = writeln!(f, "{at} {line}");
        }
    }

    /// A command of QEMU's human monitor; once more on a new connection where the old one is gone
    /// (the emulator started again: its forwards are gone with it).
    fn hmp(&mut self, line: &str) -> anyhow::Result<String> {
        for _ in 0..2 {
            if self.qmp.is_none() {
                self.qmp = Some(Qmp::connect(&self.end, Duration::from_secs(5))?);
                self.page = None;
                self.calls.clear();
            }
            let q = self.qmp.as_mut().expect("connected");
            match q.cmd("human-monitor-command", serde_json::json!({ "command-line": line })) {
                Ok(v) => return Ok(v.as_str().unwrap_or("").trim().to_string()),
                Err(_) => self.qmp = None,
            }
        }
        anyhow::bail!("the printer's emulator does not answer")
    }

    /// A port of this computer forwarded to the printer's `guest_port`.
    fn add(&mut self, guest_port: u16) -> anyhow::Result<u16> {
        for _ in 0..5 {
            let here = TcpListener::bind(("127.0.0.1", 0))?.local_addr()?.port();
            let said = self.hmp(&format!("hostfwd_add {NETDEV} tcp:127.0.0.1:{here}-{}:{guest_port}", self.guest))?;
            if said.is_empty() {
                return Ok(here);
            }
            self.note(&format!("hostfwd_add {here} -> {guest_port}: {said}"));
        }
        anyhow::bail!("no port of this computer could be forwarded to the printer's {guest_port}")
    }

    /// Whether the printer is on its network now: its Wi-Fi chip has joined a network (the T113
    /// machine's "wifi-aps"). A board without that has its network while its emulator runs; an
    /// emulator that does not answer (stopped, starting again) has none.
    fn network_up(&mut self) -> bool {
        for _ in 0..2 {
            if self.qmp.is_none() {
                match Qmp::connect(&self.end, Duration::from_secs(2)) {
                    Ok(q) => {
                        // (a new emulator: none of the old one's forwards)
                        self.qmp = Some(q);
                        self.page = None;
                        self.calls.clear();
                    }
                    Err(_) => return false,
                }
            }
            let q = self.qmp.as_mut().expect("connected");
            match q.cmd("qom-get", serde_json::json!({"path": "/machine", "property": "wifi-aps"})) {
                Ok(v) => return v.as_str().and_then(|w| serde_json::from_str::<Value>(w).ok()).is_none_or(|w| !w["joined"].is_null()),
                // (no such property: a board without a Wi-Fi chip of ours)
                Err(_) if q.cmd("query-status", serde_json::json!({})).is_ok() => return true,
                Err(_) => self.qmp = None,
            }
        }
        false
    }

    fn page(&mut self) -> anyhow::Result<u16> {
        if self.qmp.is_none() || self.page.is_none() {
            // (a new connection clears what the old emulator had)
            self.hmp("info version")?;
            let p = self.add(GUEST_PORT)?;
            self.page = Some(p);
        }
        Ok(self.page.expect("added"))
    }

    fn call(&mut self, ports: Vec<u16>) {
        self.calls.push_back(ports);
        while self.calls.len() > KEEP_CALLS {
            for p in self.calls.pop_front().unwrap_or_default() {
                let _ = self.hmp(&format!("hostfwd_remove {NETDEV} tcp:127.0.0.1:{p}"));
            }
        }
    }
}

// ---- the server

/// Serves the page's port on this computer (`port`, 127.0.0.1) for the printer whose run's
/// monitor is `end`, `guest` its address: in a thread of its own, for as long as this program
/// runs (a board that restarts keeps it; the forwards are made again on its new emulator).
/// While the printer is not on its network (its Wi-Fi has not joined one yet, its emulator is
/// starting again) nothing listens there: a browser's connection is refused at once, as when the
/// printer is off, instead of waiting for a printer that cannot answer. What it does is written
/// to `log`: the network coming and going, the calls, and connections that ended in trouble.
pub fn serve(end: Endpoint, port: u16, guest: String, log: PathBuf) -> anyhow::Result<()> {
    static SERVING: std::sync::OnceLock<()> = std::sync::OnceLock::new();
    if SERVING.get().is_some() {
        return Ok(());
    }
    // (the port is checked once here: a start that cannot have it says so)
    drop(TcpListener::bind(("127.0.0.1", port))?);
    let _ = SERVING.set(());
    let fw = Arc::new(Mutex::new(Forwards { end, guest, log, qmp: None, page: None, calls: VecDeque::new() }));
    std::thread::spawn(move || {
        fn lock(fw: &Mutex<Forwards>) -> std::sync::MutexGuard<'_, Forwards> {
            fw.lock().unwrap_or_else(|p| p.into_inner())
        }
        let mut listener: Option<TcpListener> = None;
        let mut asked = std::time::Instant::now() - Duration::from_secs(10);
        let mut was_up = None;
        loop {
            // the printer's network, looked at every second
            if asked.elapsed() >= Duration::from_secs(1) {
                asked = std::time::Instant::now();
                let up = lock(&fw).network_up();
                if up && listener.is_none() {
                    match TcpListener::bind(("127.0.0.1", port)).and_then(|l| l.set_nonblocking(true).map(|_| l)) {
                        Ok(l) => listener = Some(l),
                        Err(e) => lock(&fw).note(&format!("the page's port {port} could not be opened: {e}")),
                    }
                } else if !up {
                    listener = None;
                }
                if was_up != Some(up) {
                    was_up = Some(up);
                    lock(&fw).note(if up {
                        "the printer is on its network: the page's port takes connections"
                    } else {
                        "the printer is not on its network: the page's port refuses connections until it is"
                    });
                }
            }
            let Some(l) = &listener else {
                std::thread::sleep(Duration::from_millis(250));
                continue;
            };
            match l.accept() {
                Ok((c, _)) => {
                    let _ = c.set_nonblocking(false);
                    let fw = fw.clone();
                    std::thread::spawn(move || {
                        if let Err(e) = pass(c, &fw) {
                            // (a browser closes connections as it likes - a reload, a tab closed: not news)
                            let ordinary = e.downcast_ref::<std::io::Error>().is_some_and(|e| {
                                use std::io::ErrorKind::*;
                                matches!(e.kind(), ConnectionReset | ConnectionAborted | BrokenPipe | UnexpectedEof)
                            });
                            if !ordinary {
                                lock(&fw).note(&format!("a connection ended: {e}"));
                            }
                        }
                    });
                }
                Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => std::thread::sleep(Duration::from_millis(20)),
                Err(_) => std::thread::sleep(Duration::from_millis(250)),
            }
        }
    });
    Ok(())
}

/// One browser connection, passed through to the printer's page.
fn pass(c: TcpStream, fw: &Mutex<Forwards>) -> anyhow::Result<()> {
    let lock = || fw.lock().unwrap_or_else(|p| p.into_inner());
    let page = lock().page()?;
    let u = match TcpStream::connect(("127.0.0.1", page)) {
        Ok(u) => u,
        Err(_) => {
            // (the emulator started again since, without the page's forward: on the new one)
            let mut f = lock();
            f.qmp = None;
            TcpStream::connect(("127.0.0.1", f.page()?))?
        }
    };
    let _ = c.set_nodelay(true);
    let _ = u.set_nodelay(true);
    let (mut cw, mut uw) = (c.try_clone()?, u.try_clone()?);
    let (mut cr, mut ur) = (BufReader::new(c), BufReader::new(u));
    while let Some(mut req) = read_message(&mut cr, true, false)? {
        let mut offer = false;
        if req.start.starts_with("POST ") {
            if let Some(b) = fix_body(&req.body, "offer", &mut |s| fix_offer(s)) {
                req.body = b;
                offer = true;
            }
        }
        uw.write_all(&req.bytes())?;
        let head = req.start.starts_with("HEAD ");
        let Some(mut resp) = read_message(&mut ur, false, head)? else { break };
        if resp.status() == 101 {
            // (an upgrade - a WebSocket: passed through as it is from here)
            cw.write_all(&resp.bytes())?;
            let (mut from_c, mut to_c) = (cr, cw.try_clone()?);
            let t = std::thread::spawn(move || {
                let _ = std::io::copy(&mut from_c, &mut uw);
                let _ = uw.shutdown(std::net::Shutdown::Write);
            });
            let _ = std::io::copy(&mut ur, &mut to_c);
            let _ = to_c.shutdown(std::net::Shutdown::Write);
            let _ = t.join();
            return Ok(());
        }
        if offer {
            let mut made = Vec::new();
            let guest = lock().guest.clone();
            let fixed = fix_body(&resp.body, "answer", &mut |sdp| {
                fix_answer(sdp, &guest, &mut |p| {
                    let here = lock().add(p);
                    let f = lock();
                    match here {
                        Ok(h) => {
                            f.note(&format!("a call: the printer's ICE-TCP port {p} is 127.0.0.1:{h} here"));
                            made.push(h);
                            Some(h)
                        }
                        Err(e) => {
                            f.note(&format!("a call: the printer's ICE-TCP port {p} is not forwarded: {e}"));
                            None
                        }
                    }
                })
            });
            if let Some(b) = fixed {
                resp.body = b;
            }
            if !made.is_empty() {
                lock().call(made);
            }
        }
        cw.write_all(&resp.bytes())?;
        let close = resp.to_close
            || resp.header("connection").is_some_and(|v| v.eq_ignore_ascii_case("close"))
            || req.header("connection").is_some_and(|v| v.eq_ignore_ascii_case("close"));
        if close {
            break;
        }
    }
    let _ = cw.shutdown(std::net::Shutdown::Both);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    const OFFER: &str = "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96 97 108 109 116 117 39 40 45 46\r\nc=IN IP4 0.0.0.0\r\n\
        a=rtpmap:96 VP8/90000\r\na=rtpmap:97 rtx/90000\r\na=fmtp:97 apt=96\r\n\
        a=rtpmap:108 H264/90000\r\na=rtcp-fb:108 nack\r\na=fmtp:108 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f\r\n\
        a=rtpmap:109 rtx/90000\r\na=fmtp:109 apt=108\r\n\
        a=rtpmap:116 H264/90000\r\na=fmtp:116 packetization-mode=1;profile-level-id=4d001f\r\na=rtpmap:117 rtx/90000\r\na=fmtp:117 apt=116\r\n\
        a=rtpmap:39 H264/90000\r\na=rtcp-fb:39 nack pli\r\na=fmtp:39 level-asymmetry-allowed=1;packetization-mode=0;profile-level-id=4d001f\r\n\
        a=rtpmap:40 rtx/90000\r\na=fmtp:40 apt=39\r\na=rtpmap:45 AV1/90000\r\na=fmtp:45 level-idx=5;profile=0;tier=0\r\n";

    #[test]
    fn the_offer_loses_its_h264_payload_types_below_96_and_their_rtx_only() {
        let o = fix_offer(OFFER);
        assert!(o.contains("m=video 9 UDP/TLS/RTP/SAVPF 96 97 108 109 116 117 45 46\r\n"), "{o}");
        for gone in ["a=rtpmap:39 ", "a=rtcp-fb:39 ", "a=fmtp:39 ", "a=rtpmap:40 ", "a=fmtp:40 "] {
            assert!(!o.contains(gone), "{gone} in {o}");
        }
        for kept in ["a=rtpmap:108 H264", "a=fmtp:109 apt=108", "a=rtpmap:116 H264", "a=rtpmap:45 AV1", "a=fmtp:45 "] {
            assert!(o.contains(kept), "{kept} not in {o}");
        }
        // (the last H.264 is now one webrtc_local's RTP library knows: 116)
        let last = o.lines().rfind(|l| l.contains(" H264/")).unwrap();
        assert!(last.starts_with("a=rtpmap:116 "), "{last}");
        // an offer without such a type stays as it was
        let older = "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96 125\r\na=rtpmap:125 H264/90000\r\n";
        assert_eq!(fix_offer(older), older);
    }

    const ANSWER: &str = "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96 116\r\nc=IN IP4 0.0.0.0\r\na=setup:passive\r\n\
        a=candidate:1 1 UDP 2015363327 10.0.2.15 53992 typ host\r\n\
        a=candidate:2 1 TCP 1015021823 10.0.2.15 0 typ host tcptype active\r\n\
        a=candidate:3 1 TCP 1010827519 10.0.2.15 50725 typ host tcptype passive\r\n\
        a=candidate:4 1 UDP 2015363583 10.0.3.15 39249 typ host\r\n\
        a=candidate:5 1 TCP 1015022079 10.0.3.15 0 typ host tcptype active\r\n\
        a=candidate:6 1 TCP 1010827775 10.0.3.15 43207 typ host tcptype passive\r\n";

    #[test]
    fn the_answer_offers_the_printer_s_ice_tcp_port_here_and_nothing_else() {
        let mut asked = Vec::new();
        let a = fix_answer(ANSWER, "10.0.3.15", &mut |p| {
            asked.push(p);
            Some(45791)
        });
        assert_eq!(asked, vec![43207]);
        let c: Vec<&str> = a.lines().filter(|l| l.starts_with("a=candidate:")).collect();
        assert_eq!(c, vec!["a=candidate:6 1 TCP 1010827775 127.0.0.1 45791 typ host tcptype passive"]);
        assert!(a.contains("a=setup:passive\r\n") && a.ends_with("\r\n"), "{a}");
        // without such a candidate, or with no forward made: unchanged, or none
        assert_eq!(fix_answer(ANSWER, "10.0.9.15", &mut |_| Some(1)), ANSWER);
        assert!(!fix_answer(ANSWER, "10.0.3.15", &mut |_| None).contains("a=candidate:"));
    }

    #[test]
    fn a_call_s_body_is_base64_of_its_json() {
        let body = crate::lan::base64(br#"{"type":"offer","sdp":"v=0\r\nm=video 9 X 39\r\na=rtpmap:39 H264/90000\r\n"}"#);
        let fixed = fix_body(body.as_bytes(), "offer", &mut |s| fix_offer(s)).unwrap();
        let v: Value = serde_json::from_slice(&crate::sound::unbase64(std::str::from_utf8(&fixed).unwrap()).unwrap()).unwrap();
        assert_eq!(v["type"], "offer");
        assert_eq!(v["sdp"], "v=0\r\nm=video 9 X\r\n");
        assert!(fix_body(body.as_bytes(), "answer", &mut |s| s.to_string()).is_none(), "an offer is not an answer");
        assert!(fix_body(b"<html>", "offer", &mut |s| s.to_string()).is_none());
    }

    #[test]
    fn messages_are_read_with_their_length_their_chunks_or_to_the_end() {
        let mut r = std::io::Cursor::new(
            b"POST /call/webrtc_local HTTP/1.1\r\nContent-Length: 4\r\n\r\nabcdGET / HTTP/1.1\r\nHost: x\r\n\r\n".to_vec(),
        );
        let m = read_message(&mut r, true, false).unwrap().unwrap();
        assert_eq!((m.start.as_str(), m.body.as_slice()), ("POST /call/webrtc_local HTTP/1.1", &b"abcd"[..]));
        let g = read_message(&mut r, true, false).unwrap().unwrap();
        assert!(g.body.is_empty() && g.header("host") == Some("x"));
        assert!(read_message(&mut r, true, false).unwrap().is_none());
        assert_eq!(g.bytes(), b"GET / HTTP/1.1\r\nHost: x\r\n\r\n");

        let mut r =
            std::io::Cursor::new(b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2;x\r\nde\r\n0\r\n\r\n".to_vec());
        let m = read_message(&mut r, false, false).unwrap().unwrap();
        assert_eq!(m.body, b"abcde");
        assert_eq!(m.bytes(), b"HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nabcde");

        let mut r = std::io::Cursor::new(b"HTTP/1.0 200 OK\r\n\r\nall of it".to_vec());
        let m = read_message(&mut r, false, false).unwrap().unwrap();
        assert!(m.to_close && m.body == b"all of it");

        let mut r = std::io::Cursor::new(b"HTTP/1.1 304 Not Modified\r\nETag: 1\r\n\r\n".to_vec());
        let m = read_message(&mut r, false, false).unwrap().unwrap();
        assert_eq!(m.bytes(), b"HTTP/1.1 304 Not Modified\r\nETag: 1\r\n\r\n");
    }

    #[test]
    fn only_t113_boards_with_a_network_and_the_setting_on() {
        let model = |id: &str| crate::machine::model(id).unwrap();
        let b = crate::board::Board::of_model(&model("ender3-v4")).unwrap();
        let on = serde_json::json!({"network": "wifi", KEY: "on"});
        assert!(wanted(&b, &on));
        assert!(!wanted(&b, &serde_json::json!({"network": "wifi"})));
        assert!(!wanted(&b, &serde_json::json!({"network": "none", KEY: "on"})));
        let k1 = crate::board::Board::of_model(&model("k1c")).unwrap();
        assert!(!wanted(&k1, &serde_json::json!({"network": "wifi", KEY: "on"})));
        assert_eq!(guest_address("user,model=t113-wifi,net=10.0.3.0/24,dhcpstart=10.0.3.15"), "10.0.3.15");
        assert_eq!(guest_address("user"), "10.0.2.15");
    }
}
