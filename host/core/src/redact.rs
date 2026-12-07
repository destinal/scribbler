//! Private details taken out of what goes into a printer report (report.rs): each value found gets
//! a stand-in by kind and number (`<lan-ip-1>`, `<serial-2>`), the same stand-in for the same
//! value in every file of the bundle, so the logs still line up. The values are kept only in
//! memory, in the `Redactor`, and never written.
//!
//! Only what is listed here is looked for, in this order: (1) this computer's home folder, the
//! printers' folder and the temporary folder in every spelling, the user's name, this computer's
//! name; (2) tokens and keys; (3) Wi-Fi names and passwords; (4) serial numbers; (5) MAC
//! addresses; (6) IP addresses (all but loopback, 0.0.0.0, broadcast and the emulators' own
//! networks 10.0.2.0/24 and 10.0.3.0/24); (7) e-mail addresses. Left as they are: printer ids and
//! names, model names, firmware versions, G-code file names, ports on 127.0.0.1, chip addresses
//! and registers, programs' SHA-256s.

use regex::{Regex, RegexBuilder};
use serde_json::Value;
use std::collections::BTreeMap;
use std::sync::OnceLock;

/// The kinds, in the order they are looked for, and what each is in words.
pub const KINDS: [(&str, &str); 12] = [
    ("scribbler", "the printers' folder"),
    ("tmp", "the temporary folder"),
    ("home", "your home folder"),
    ("user", "your user name"),
    ("host", "this computer's name"),
    ("token", "tokens and keys"),
    ("wifi", "Wi-Fi names and passwords"),
    ("serial", "serial numbers"),
    ("mac", "MAC addresses"),
    ("lan-ip", "addresses on your network"),
    ("ip", "other addresses"),
    ("email", "e-mail addresses"),
];

/// Kinds whose stand-in has no number: there is one of each.
fn single(kind: &str) -> bool {
    matches!(kind, "scribbler" | "tmp" | "home" | "user" | "host" | "email")
}

/// What this computer is: the values looked for by rule 1.
#[derive(Clone, Debug, Default)]
pub struct Env {
    /// the home folder ("/home/someone", "C:\Users\someone", "/Users/someone")
    pub home: Option<String>,
    /// the user's names (USER, USERNAME, LOGNAME, the home folder's last part)
    pub users: Vec<String>,
    pub host: Option<String>,
    /// the printers' folder (paths::work)
    pub work: Option<String>,
    /// the temporary folder, each spelling (macOS: /var/folders/... and /private/var/folders/...)
    pub tmp: Vec<String>,
    /// paths are compared without case (Windows, macOS)
    pub fold_case: bool,
}

impl Env {
    /// This computer's.
    pub fn system() -> Env {
        let var = |k: &str| std::env::var(k).ok().filter(|v| !v.trim().is_empty());
        let home = var("HOME").or_else(|| var("USERPROFILE"));
        let mut users: Vec<String> = ["USER", "USERNAME", "LOGNAME"].iter().filter_map(|k| var(k)).collect();
        if let Some(last) = home.as_deref().and_then(|h| h.trim_end_matches(['/', '\\']).rsplit(['/', '\\']).next()) {
            users.push(last.to_string());
        }
        users.sort();
        users.dedup();
        let mut tmp = vec![std::env::temp_dir().to_string_lossy().trim_end_matches(['/', '\\']).to_string()];
        if let Ok(real) = std::fs::canonicalize(std::env::temp_dir()) {
            let r = real.to_string_lossy().trim_end_matches(['/', '\\']).trim_start_matches(r"\\?\").to_string();
            if !tmp.contains(&r) {
                tmp.push(r);
            }
        }
        let work = Some(crate::paths::work().to_string_lossy().to_string());
        Env { home, users, host: host_name(), work, tmp, fold_case: cfg!(any(windows, target_os = "macos")) }
    }
}

#[cfg(unix)]
fn host_name() -> Option<String> {
    let mut buf = [0u8; 256];
    // SAFETY: the buffer is ours and its length given
    let r = unsafe { libc::gethostname(buf.as_mut_ptr() as *mut libc::c_char, buf.len()) };
    if r != 0 {
        return None;
    }
    let n = buf.iter().position(|&b| b == 0).unwrap_or(buf.len());
    let h = String::from_utf8_lossy(&buf[..n]).to_string();
    let short = h.split('.').next().unwrap_or("").to_string();
    (!short.is_empty()).then_some(short)
}

#[cfg(not(unix))]
fn host_name() -> Option<String> {
    std::env::var("COMPUTERNAME").ok().filter(|h| !h.is_empty())
}

/// Words a user or computer name may be that are not private (and would take out too much).
const COMMON: [&str; 34] = [
    "user",
    "users",
    "admin",
    "root",
    "home",
    "test",
    "tester",
    "printer",
    "guest",
    "default",
    "public",
    "owner",
    "pi",
    "ubuntu",
    "debian",
    "fedora",
    "arch",
    "linux",
    "mint",
    "klipper",
    "moonraker",
    "mainsail",
    "fluidd",
    "creality",
    "scribbler",
    "nocry",
    "local",
    "localhost",
    "desktop",
    "laptop",
    "computer",
    "machine",
    "server",
    "build",
];

/// The common words and the models' ids and names, lower case; the four-part firmware versions the
/// models' files name (they look like addresses).
fn common_words() -> (Vec<String>, Vec<String>) {
    static KEPT: OnceLock<(Vec<String>, Vec<String>)> = OnceLock::new();
    KEPT.get_or_init(|| {
        let mut w: Vec<String> = COMMON.iter().map(|s| s.to_string()).collect();
        let models = crate::machine::models();
        for m in models.as_array().into_iter().flatten() {
            w.extend(["id", "name"].iter().filter_map(|k| m[*k].as_str()).map(str::to_lowercase));
        }
        let mut v = Vec::new();
        versions_in(&models, &mut v);
        v.sort();
        v.dedup();
        (w, v)
    })
    .clone()
}

fn versions_in(x: &Value, out: &mut Vec<String>) {
    match x {
        Value::String(s) => out.extend(rules().ipv4.find_iter(s).map(|m| m.as_str().to_string())),
        Value::Array(a) => a.iter().for_each(|y| versions_in(y, out)),
        Value::Object(o) => o.values().for_each(|y| versions_in(y, out)),
        _ => {}
    }
}

fn re(p: &str) -> Regex {
    RegexBuilder::new(p).size_limit(1 << 24).build().expect("a redaction pattern")
}

struct Rules {
    jwt: Regex,
    pem: Regex,
    json_secret: Regex,
    ini_secret: Regex,
    url_secret: Regex,
    authorization: Regex,
    wifi: Regex,
    ssid: Regex,
    by_id: Regex,
    serial_key: Regex,
    mac: Regex,
    ipv4: Regex,
    ipv6: Regex,
    email: Regex,
    standin: Regex,
}

const SECRET: &str = r"token|api_?key|secret|password|passwd|auth|cookie|session|bearer|private_key|access_key";
const SERIAL_KEY: &str = r"(?:^|_)(?:sn|serial(?:_?number)?|uuid|device_?id|cpu_?id|chip_?id|hw_?id)$";

fn rules() -> &'static Rules {
    static R: OnceLock<Rules> = OnceLock::new();
    R.get_or_init(|| Rules {
        jwt: re(r"eyJ[A-Za-z0-9_-]{5,}\.[A-Za-z0-9_-]{5,}\.[A-Za-z0-9_-]{5,}"),
        pem: re(r"(?s)-----BEGIN [A-Z0-9 ]+-----.*?-----END [A-Z0-9 ]+-----"),
        json_secret: re(&format!(r#"(?i)("[A-Za-z0-9_.\-]*(?:{SECRET})[A-Za-z0-9_.\-]*"\s*:\s*")((?:[^"\\]|\\.)+)(")"#)),
        ini_secret: re(&format!(r"(?im)^([ \t]*[A-Za-z0-9_.\-]*(?:{SECRET})[A-Za-z0-9_.\-]*[ \t]*[:=][ \t]*)([^ \t\r\n][^\r\n]*?)([ \t]*\r?$)")),
        url_secret: re(r"(?i)([?&](?:access_token|token|api_?key|apikey|password|auth|key)=)([^&\s\x22'#]+)()"),
        authorization: re(r"(?i)(authorization:[ \t]*(?:bearer[ \t]+|basic[ \t]+|token[ \t]+)?|\bbearer[ \t]+)([A-Za-z0-9._~+/=\-]{6,})()"),
        wifi: re(r#"(?i)((?:\bpsk|wpa_passphrase|802-11-wireless-security\.psk)[ \t]*[=:][ \t]*"?)([^"\s]+)("?)"#),
        ssid: re(r#"(?im)((?:\bssid[ \t]*[=:][ \t]*"?)|(?:"ssid"[ \t]*:[ \t]*"))([^"\r\n]+?)("|[ \t]*\r?$)"#),
        by_id: re(r"(usb-[^\s/\x22']+_)([A-Za-z0-9]{8,})(-if[0-9]{2})"),
        serial_key: re(r#"(?im)\b((?:[a-z0-9]+_)?(?:sn|serial(?:_?number)?|uuid|canbus_uuid|device_?id|cpu_?id|chip_?id|hw_?id)"?[ \t]*[:=][ \t]*"?)([A-Za-z0-9][A-Za-z0-9\-]{5,})("?)"#),
        mac: re(r"(?i)\b[0-9a-f]{2}(?::[0-9a-f]{2}){5}\b|\b[0-9a-f]{2}(?:-[0-9a-f]{2}){5}\b"),
        ipv4: re(r"\b(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})\b"),
        ipv6: re(r"(?i)[0-9a-f:]*::?[0-9a-f:]+(?:%[A-Za-z0-9]+)?"),
        email: re(r"[A-Za-z0-9._%+\-]+@[A-Za-z0-9\-]+(?:\.[A-Za-z0-9\-]+)*\.[A-Za-z]{2,}"),
        standin: re(r"<(?:scribbler|tmp|home|user|host|token|wifi|serial|mac|lan-ip|ip|email)(?:-\d+)?>"),
    })
}

/// A file's text as it will be saved, and how much of each kind was taken out of it.
#[derive(Clone, Debug, Default)]
pub struct Redacted {
    pub text: String,
    pub counts: BTreeMap<String, usize>,
}

/// One per bundle: the values found and their stand-ins (in memory only).
pub struct Redactor {
    /// (kind, the value as found - lower case where case does not matter), numbered in order
    seen: Vec<(String, String)>,
    /// rule 1's patterns for this computer, made once: (kind, pattern, how)
    own: Vec<(String, Regex, Own)>,
    /// dotted numbers that are firmware versions the models' files name ("1.3.3.5"), not addresses
    versions: Vec<String>,
    /// a JSON value under a version's key ("version", "mcu_version", "firmware_version"): no addresses in it
    in_version_field: bool,
    pub totals: BTreeMap<String, usize>,
}

/// How a pattern of rule 1 is used.
#[derive(Clone, Copy)]
enum Own {
    /// a folder: the whole match, where it is a whole folder name
    Folder,
    /// a word: the whole match
    Word,
    /// a user name in a path position: the match from its group 2 on
    InPath,
}

impl Redactor {
    pub fn new(env: Env) -> Redactor {
        let mut own: Vec<(String, Regex, Own)> = Vec::new();
        let mut folders: Vec<(&str, &String)> = env.work.iter().map(|w| ("scribbler", w)).collect();
        folders.extend(env.tmp.iter().map(|w| ("tmp", w)));
        folders.extend(env.home.iter().map(|w| ("home", w)));
        for (kind, path) in folders {
            if path.trim_matches(['/', '\\']).chars().count() < 2 {
                continue;
            }
            for spelling in spellings(path) {
                let fold = env.fold_case || spelling.contains('\\') || spelling.contains(':');
                own.push((
                    kind.to_string(),
                    RegexBuilder::new(&regex::escape(&spelling)).case_insensitive(fold).build().expect("a folder"),
                    Own::Folder,
                ));
            }
        }
        // the Windows short form of the home folder (C:\Users\SOMEON~1)
        for u in &env.users {
            let stem: String = u.chars().filter(|c| c.is_ascii_alphanumeric()).take(6).collect();
            if stem.len() >= 2 && u.chars().count() > 8 {
                own.push((
                    "home".into(),
                    re(&format!(r"(?i)\b[a-z]:(?:\\\\|\\|/)users(?:\\\\|\\|/){}~[0-9]", regex::escape(&stem))),
                    Own::Word,
                ));
            }
        }
        let (words, versions) = common_words();
        for u in &env.users {
            if u.chars().count() >= 4 && !words.contains(&u.to_lowercase()) {
                own.push(("user".into(), re(&format!(r"(?i)\b{}\b", regex::escape(u))), Own::Word));
            } else if !u.is_empty() && !matches!(u.to_lowercase().as_str(), "root" | "user") {
                own.push((
                    "user".into(),
                    re(&format!(r"(?i)(/home/|/Users/|\\Users\\|\\\\Users\\\\|/var/home/|scribbler-)({})\b", regex::escape(u))),
                    Own::InPath,
                ));
            }
        }
        if let Some(h) = env.host.as_ref().filter(|h| h.chars().count() >= 3 && !words.contains(&h.to_lowercase())) {
            own.push(("host".into(), re(&format!(r"(?i)\b{}\b", regex::escape(h))), Own::Word));
        }
        Redactor { seen: Vec::new(), own, versions, in_version_field: false, totals: BTreeMap::new() }
    }

    /// The stand-in of a value of a kind: the same one for the same value.
    fn standin(&mut self, kind: &str, value: &str) -> String {
        if single(kind) {
            return format!("<{kind}>");
        }
        let key = if matches!(kind, "mac" | "lan-ip" | "ip") { value.to_ascii_lowercase() } else { value.to_string() };
        let n = match self.seen.iter().filter(|(k, _)| k == kind).position(|(_, v)| *v == key) {
            Some(i) => i + 1,
            None => {
                self.seen.push((kind.to_string(), key));
                self.seen.iter().filter(|(k, _)| k == kind).count()
            }
        };
        format!("<{kind}-{n}>")
    }

    /// A text with the private values in it replaced.
    pub fn text(&mut self, input: &str) -> Redacted {
        let mut counts = BTreeMap::new();
        let text = self.redact(input, &mut counts);
        for (k, n) in &counts {
            *self.totals.entry(k.clone()).or_default() += n;
        }
        Redacted { text, counts }
    }

    /// A JSON document: keys known to be private have their values replaced whole, every other
    /// string as text. It stays valid JSON.
    pub fn json(&mut self, v: &Value) -> (Value, BTreeMap<String, usize>) {
        let mut counts = BTreeMap::new();
        let out = self.walk(v, None, &mut counts);
        for (k, n) in &counts {
            *self.totals.entry(k.clone()).or_default() += n;
        }
        (out, counts)
    }

    fn redact(&mut self, input: &str, counts: &mut BTreeMap<String, usize>) -> String {
        let mut t = input.to_string();
        // 1. the folders, the user, this computer
        for (kind, p, how) in self.own.clone() {
            t = match how {
                // (whole folder names only: "/home/ab" is not the start of "/home/abc", nor "/var/tmp" a "/tmp")
                Own::Folder => self.sub_if_at(&t, &p, &kind, counts, |s, a, b| {
                    let name = |c: char| c.is_alphanumeric() || c == '_' || c == '-';
                    !s[..a].chars().next_back().is_some_and(|c| name(c) || c == '.')
                        && !s[b..].chars().next().is_some_and(name)
                        && !(s[b..].starts_with('.') && s[b + 1..].chars().next().is_some_and(char::is_alphanumeric))
                }),
                Own::Word => self.sub_if_at(&t, &p, &kind, counts, |_, _, _| true),
                Own::InPath => self.sub_if(&t, &p, 2, &kind, counts, |_| true),
            };
        }
        // 2. tokens and keys
        let r = rules();
        t = self.sub_if_at(&t, &r.pem, "token", counts, |_, _, _| true);
        t = self.sub_if_at(&t, &r.jwt, "token", counts, |_, _, _| true);
        for p in [&r.authorization, &r.json_secret, &r.ini_secret, &r.url_secret] {
            t = self.sub_if(&t, p, 2, "token", counts, |_| true);
        }
        // 3. Wi-Fi: passwords, and networks' names but scribbler's own public ones
        t = self.sub_if(&t, &r.wifi, 2, "wifi", counts, |_| true);
        t = self.sub_if(&t, &r.ssid, 2, "wifi", counts, |v| !matches!(v.trim(), "scribbler" | "scribbler-open" | ""));
        // 4. serial numbers
        t = self.sub_if(&t, &r.by_id, 2, "serial", counts, |_| true);
        t = self.sub_if(&t, &r.serial_key, 2, "serial", counts, |_| true);
        // 5. MAC addresses (not inside a longer run of hex and colons)
        t = self.sub_if_at(&t, &r.mac, "mac", counts, |s, a, b| {
            let near = |c: Option<char>| c.is_some_and(|c| c == ':' || c == '-' || c.is_ascii_hexdigit());
            !near(s[..a].chars().next_back()) && !near(s[b..].chars().next())
        });
        // 6. IP addresses
        t = self.ipv4(&t, counts);
        t = self.ipv6(&t, counts);
        // 7. e-mail addresses
        self.sub_if_at(&t, &r.email, "email", counts, |_, _, _| true)
    }

    fn walk(&mut self, v: &Value, key: Option<&str>, counts: &mut BTreeMap<String, usize>) -> Value {
        let kind_of_key = key.and_then(key_kind);
        match v {
            Value::String(s) if kind_of_key.is_some() && !s.is_empty() && !rules().standin.is_match(s) => {
                let k = kind_of_key.unwrap();
                *counts.entry(k.to_string()).or_default() += 1;
                Value::String(self.standin(k, s))
            }
            Value::Number(n) if kind_of_key == Some("serial") => {
                *counts.entry("serial".to_string()).or_default() += 1;
                Value::String(self.standin("serial", &n.to_string()))
            }
            Value::String(s) => {
                self.in_version_field = key.is_some_and(version_key);
                let out = self.redact(s, counts);
                self.in_version_field = false;
                Value::String(out)
            }
            Value::Array(a) => Value::Array(a.iter().map(|x| self.walk(x, key, counts)).collect()),
            Value::Object(o) => {
                let mut m = serde_json::Map::new();
                for (k, x) in o {
                    let value = self.walk(x, Some(k), counts);
                    m.insert(self.redact(k, counts), value);
                }
                Value::Object(m)
            }
            other => other.clone(),
        }
    }

    /// Whole matches replaced where `keep` says so.
    fn sub_if_at(
        &mut self,
        t: &str,
        p: &Regex,
        kind: &str,
        counts: &mut BTreeMap<String, usize>,
        keep: impl Fn(&str, usize, usize) -> bool,
    ) -> String {
        let mut out = String::with_capacity(t.len());
        let mut last = 0;
        for m in p.find_iter(t) {
            if !keep(t, m.start(), m.end()) || inside_standin(t, m.start()) {
                continue;
            }
            out.push_str(&t[last..m.start()]);
            out.push_str(&self.standin(kind, m.as_str()));
            *counts.entry(kind.to_string()).or_default() += 1;
            last = m.end();
        }
        out.push_str(&t[last..]);
        out
    }

    /// Group `g` of each match replaced where `keep` says so of its value.
    fn sub_if(
        &mut self,
        t: &str,
        p: &Regex,
        g: usize,
        kind: &str,
        counts: &mut BTreeMap<String, usize>,
        keep: impl Fn(&str) -> bool,
    ) -> String {
        let mut out = String::with_capacity(t.len());
        let mut last = 0;
        for c in p.captures_iter(t) {
            let Some(v) = c.get(g) else { continue };
            if v.as_str().is_empty() || !keep(v.as_str()) || rules().standin.is_match(v.as_str()) {
                continue;
            }
            out.push_str(&t[last..v.start()]);
            out.push_str(&self.standin(kind, v.as_str()));
            *counts.entry(kind.to_string()).or_default() += 1;
            last = v.end();
        }
        out.push_str(&t[last..]);
        out
    }

    fn ipv4(&mut self, t: &str, counts: &mut BTreeMap<String, usize>) -> String {
        let mut out = String::with_capacity(t.len());
        let mut last = 0;
        for c in rules().ipv4.captures_iter(t) {
            let m = c.get(0).unwrap();
            let o: Vec<u32> = (1..=4).map(|i| c[i].parse().unwrap_or(999)).collect();
            if o.iter().any(|&x| x > 255) {
                continue;
            }
            if self.in_version_field || is_version(&t[..m.start()], &t[m.end()..]) {
                continue;
            }
            let Some(kind) = ipv4_kind(&o) else { continue };
            if self.versions.iter().any(|v| v == m.as_str()) {
                continue;
            }
            out.push_str(&t[last..m.start()]);
            out.push_str(&self.standin(kind, m.as_str()));
            *counts.entry(kind.to_string()).or_default() += 1;
            last = m.end();
        }
        out.push_str(&t[last..]);
        out
    }

    fn ipv6(&mut self, t: &str, counts: &mut BTreeMap<String, usize>) -> String {
        let mut out = String::with_capacity(t.len());
        let mut last = 0;
        for m in rules().ipv6.find_iter(t) {
            let s = m.as_str();
            let bare = s.split('%').next().unwrap_or(s);
            // (two groups at least, and not the end of a word: "std::vector" is no address)
            let word = t[..m.start()].chars().next_back().is_some_and(|c| c.is_alphanumeric() || c == '_' || c == '.');
            if bare.matches(':').count() < 2
                || bare.split(':').filter(|g| !g.is_empty()).count() < 2
                || word
                || inside_standin(t, m.start())
            {
                continue;
            }
            let Ok(a) = bare.parse::<std::net::Ipv6Addr>() else { continue };
            if a.is_loopback() || a.is_unspecified() || a.to_ipv4_mapped().is_some() {
                continue;
            }
            let seg = a.segments()[0];
            let kind = if seg & 0xfe00 == 0xfc00 || seg & 0xffc0 == 0xfe80 { "lan-ip" } else { "ip" };
            out.push_str(&t[last..m.start()]);
            out.push_str(&self.standin(kind, bare));
            out.push_str(&s[bare.len()..]);
            *counts.entry(kind.to_string()).or_default() += 1;
            last = m.end();
        }
        out.push_str(&t[last..]);
        out
    }
}

/// The kind of a JSON key whose value is private as a whole.
pub fn key_kind(key: &str) -> Option<&'static str> {
    static SECRET_KEY: OnceLock<Regex> = OnceLock::new();
    static SERIAL: OnceLock<Regex> = OnceLock::new();
    let k = key.to_ascii_lowercase();
    if matches!(k.as_str(), "ssid" | "psk" | "wpa_passphrase" | "wifi_password") {
        return Some("wifi");
    }
    if SERIAL.get_or_init(|| re(&format!("(?i){SERIAL_KEY}"))).is_match(&k) || k == "canbus_uuid" {
        return Some("serial");
    }
    if SECRET_KEY.get_or_init(|| re(&format!("(?i){SECRET}"))).is_match(&k) {
        return Some("token");
    }
    None
}

/// A key whose value is a version: "version", "mcu_version", "firmware_version", "fw_ver", "Git version".
fn version_key(key: &str) -> bool {
    let k = key.to_ascii_lowercase();
    k.contains("version")
        || k == "ver"
        || k.ends_with("_ver")
        || k.starts_with("ver_")
        || k == "firmware"
        || k == "fw"
        || k.ends_with("_fw")
}

/// Whether a dotted quad between `before` and `after` is a version, not an address: right after a
/// letter, a dot, a "-", or the word "version", "ver" or "v" (with ":", "=", quotes or spaces
/// between: "Git version: '1.3.0.40'", "version = 7.45.98.118"); or followed by more dotted
/// digits, or by a build's suffix ("1.3.0.40-5-g6977eaff", "-dirty").
fn is_version(before: &str, after: &str) -> bool {
    static WORD: OnceLock<Regex> = OnceLock::new();
    static SUFFIX: OnceLock<Regex> = OnceLock::new();
    if before.chars().next_back().is_some_and(|c| c.is_ascii_alphabetic() || c == '.' || c == '-') {
        return true;
    }
    let mut from = before.len().saturating_sub(40);
    while !before.is_char_boundary(from) {
        from += 1;
    }
    let tail = &before[from..];
    if WORD.get_or_init(|| re(r#"(?i)\b(?:version|ver|v)[\s:='"]*$"#)).is_match(tail) {
        return true;
    }
    let head: String = after.chars().take(24).collect();
    (head.starts_with('.') && head[1..].starts_with(|c: char| c.is_ascii_digit()))
        || SUFFIX.get_or_init(|| re(r"^(?:-\d+)?-g[0-9a-f]{4,}|^-dirty|^-rc\d|^-beta|^-alpha")).is_match(&head)
}

/// Whether the place is within a stand-in already put in ("<lan-ip-1>").
fn inside_standin(t: &str, at: usize) -> bool {
    // (a stand-in is short: only the last few characters are looked at)
    let mut from = at.saturating_sub(24);
    while !t.is_char_boundary(from) {
        from -= 1;
    }
    let open = t[from..at].rfind('<').map(|o| o + from);
    let close = t[from..at].rfind('>').map(|c| c + from);
    match open {
        Some(o) if close.is_none_or(|c| c < o) => rules().standin.find(&t[o..]).is_some_and(|m| m.start() == 0 && o + m.end() > at),
        _ => false,
    }
}

/// An IPv4 address's kind: None for what is left (loopback, 0.0.0.0, broadcast, a netmask, the
/// emulators' own networks).
fn ipv4_kind(o: &[u32]) -> Option<&'static str> {
    let masks = [0, 128, 192, 224, 240, 248, 252, 254, 255];
    if o[0] == 127 || o.iter().all(|&x| x == 0) || o.iter().all(|&x| x == 255) || (o[0] == 255 && o.iter().all(|x| masks.contains(x))) {
        return None;
    }
    if o[0] == 10 && o[1] == 0 && (o[2] == 2 || o[2] == 3) {
        return None; // the emulators' user networks: the same on every computer
    }
    let private = o[0] == 10
        || (o[0] == 172 && (16..32).contains(&o[1]))
        || (o[0] == 192 && o[1] == 168)
        || (o[0] == 100 && (64..128).contains(&o[1]))
        || (o[0] == 169 && o[1] == 254);
    Some(if private { "lan-ip" } else { "ip" })
}

/// A folder's spellings: as given, with "/" and "\", JSON-escaped "\\" (a "file://" URL and a
/// "\\?\" prefix keep their own beginnings around the stand-in).
fn spellings(path: &str) -> Vec<String> {
    let p = path.trim_end_matches(['/', '\\']).trim_start_matches(r"\\?\");
    let mut v = vec![p.to_string(), p.replace('\\', "/"), p.replace('/', "\\"), p.replace('\\', "\\\\").replace('/', "\\\\")];
    // (longest first: the JSON-escaped one before the plain one it contains)
    v.sort_by_key(|s| std::cmp::Reverse(s.len()));
    v.dedup();
    v
}

/// The stand-ins in a text, as segments: [{"t": text}, {"t": "<lan-ip-1>", "kind": "lan-ip"}, ...].
pub fn segments(text: &str) -> Vec<Value> {
    let mut out = Vec::new();
    let mut last = 0;
    for m in rules().standin.find_iter(text) {
        if m.start() > last {
            out.push(serde_json::json!({"t": &text[last..m.start()]}));
        }
        let kind = m.as_str().trim_matches(['<', '>']).trim_end_matches(|c: char| c.is_ascii_digit()).trim_end_matches('-');
        out.push(serde_json::json!({"t": m.as_str(), "kind": kind}));
        last = m.end();
    }
    if last < text.len() {
        out.push(serde_json::json!({"t": &text[last..]}));
    }
    out
}

#[cfg(test)]
mod tests;
