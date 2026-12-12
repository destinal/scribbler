//! Downloads: one HTTP agent for all of them (with the proxy the environment or the window names),
//! and a download that goes on where it stopped after a cut (an HTTP Range request on the kept
//! `.part` file), is checked as a whole at the end (size, MD5, SHA-256: what is known of the file),
//! can be cancelled (nocry's cancel flag, `nocry_core::events::cancel`) and reports its progress
//! about four times a second, as JSON to a sink the window sets (`set_sink`).
//!
//! Nothing of this computer or its user is sent: a generic User-Agent, no cookies.

use anyhow::{bail, Context, Result};
use serde_json::{json, Value};
use std::io::{Read, Seek, Write};
use std::path::{Path, PathBuf};
use std::sync::{Arc, RwLock};
use std::time::{Duration, Instant};

/// The User-Agent of scribbler's own downloads.
pub const AGENT: &str = "scribbler (printer emulator)";

/// The proxy downloads go through: SCRIBBLER_PROXY, else HTTPS_PROXY / ALL_PROXY as the
/// environment names them, else on Windows and macOS the system's (Internet Options; System
/// Settings > Network), read once. None: straight. NO_PROXY's hosts skip it (`proxy_for`).
pub fn proxy() -> Option<String> {
    ["SCRIBBLER_PROXY", "HTTPS_PROXY", "https_proxy", "ALL_PROXY", "all_proxy"]
        .iter()
        .find_map(|k| std::env::var(k).ok().filter(|v| !v.trim().is_empty()))
        .map(|v| v.trim().to_string())
        .or_else(|| {
            static SYSTEM: std::sync::OnceLock<Option<String>> = std::sync::OnceLock::new();
            SYSTEM.get_or_init(system_proxy).clone()
        })
}

/// The system's proxy for https, where the system has one this program can read.
fn system_proxy() -> Option<String> {
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        let out = std::process::Command::new("reg")
            .args(["query", r"HKCU\Software\Microsoft\Windows\CurrentVersion\Internet Settings"])
            // (no console window flashing up over the launcher: CREATE_NO_WINDOW)
            .creation_flags(0x0800_0000)
            .output()
            .ok()?;
        return windows_proxy(&String::from_utf8_lossy(&out.stdout));
    }
    #[cfg(target_os = "macos")]
    {
        let out = std::process::Command::new("/usr/sbin/scutil").arg("--proxy").output().ok()?;
        return macos_proxy(&String::from_utf8_lossy(&out.stdout));
    }
    #[allow(unreachable_code)]
    None
}

/// Of `reg query ...\Internet Settings`: ProxyServer while ProxyEnable is 1 ("host:port", or the
/// https entry of "http=h:p;https=h:p").
pub fn windows_proxy(text: &str) -> Option<String> {
    let value = |name: &str| {
        text.lines()
            .map(str::trim)
            .find(|l| l.split_whitespace().next() == Some(name))
            .and_then(|l| l.split_whitespace().nth(2))
            .map(str::to_string)
    };
    if value("ProxyEnable").as_deref() != Some("0x1") {
        return None;
    }
    let server = value("ProxyServer")?;
    let pick = if server.contains('=') {
        server
            .split(';')
            .find_map(|p| p.strip_prefix("https="))
            .or_else(|| server.split(';').find_map(|p| p.strip_prefix("http=")))?
            .to_string()
    } else {
        server
    };
    Some(if pick.contains("://") { pick } else { format!("http://{pick}") })
}

/// Of `scutil --proxy`: the https proxy while HTTPSEnable is 1.
pub fn macos_proxy(text: &str) -> Option<String> {
    let value =
        |name: &str| text.lines().find_map(|l| l.trim().strip_prefix(name)?.trim_start().strip_prefix(':').map(|v| v.trim().to_string()));
    if value("HTTPSEnable").as_deref() != Some("1") {
        return None;
    }
    let host = value("HTTPSProxy")?;
    Some(match value("HTTPSPort") {
        Some(port) => format!("http://{host}:{port}"),
        None => format!("http://{host}"),
    })
}

/// The proxy as it may be shown: without a user name or password in it.
pub fn proxy_shown() -> Option<String> {
    proxy().map(|p| without_password(&p))
}

/// "http://proxy.example:3128" of "http://user:secret@proxy.example:3128".
pub fn without_password(p: &str) -> String {
    match p.rsplit_once('@') {
        Some((before, host)) => format!("{}{host}", before.split_once("://").map(|(s, _)| format!("{s}://")).unwrap_or_default()),
        None => p.to_string(),
    }
}

/// An agent for one download or question to `url`: `read` is how long the server may be silent.
/// It goes through the proxy unless NO_PROXY names the URL's host (`proxy_for`). The agent follows
/// redirects the same way: the URL first asked decides.
pub fn agent(url: &str, read: Duration) -> ureq::Agent {
    let mut b = ureq::AgentBuilder::new().user_agent(AGENT).timeout_connect(Duration::from_secs(30)).timeout_read(read);
    if let Some(p) = proxy_for(url).and_then(|p| ureq::Proxy::new(p).ok()) {
        b = b.proxy(p);
    }
    b.build()
}

/// The proxy for `url`: `proxy()`, unless NO_PROXY (or no_proxy) says to reach its host directly.
pub fn proxy_for(url: &str) -> Option<String> {
    let skip = ["NO_PROXY", "no_proxy"].iter().find_map(|k| std::env::var(k).ok().filter(|v| !v.trim().is_empty()));
    match skip {
        Some(list) if bypasses(&list, url) => None,
        _ => proxy(),
    }
}

/// Whether a NO_PROXY list says `url` is reached directly, as curl and most programs read it:
/// entries separated by commas (or spaces), case ignored; `*` alone: every host; a name matches
/// itself and every name under it (`example.com` and `.example.com` both match `dl.example.com`,
/// not `badexample.com`; a leading `*.` is read as `.`); an IP address matches itself, a network
/// in CIDR form (`10.0.0.0/8`, `fd00::/8`) every address in it; `name:port` only that port.
pub fn bypasses(no_proxy: &str, url: &str) -> bool {
    let Some((host, port)) = host_port(url) else { return false };
    let ip: Option<std::net::IpAddr> = host.parse().ok();
    no_proxy.split([',', ' ', '\t', '\n']).map(str::trim).filter(|e| !e.is_empty()).any(|entry| {
        if entry == "*" {
            return true;
        }
        let entry = entry.to_ascii_lowercase();
        // "name:port", "[v6]:port", "[v6]", a bare IPv6 address (several ':'), "net/bits"
        let (name, want_port) = match entry.strip_prefix('[') {
            Some(rest) => match rest.split_once(']') {
                Some((a, p)) => (a.to_string(), p.strip_prefix(':').and_then(|p| p.parse::<u16>().ok())),
                None => (rest.to_string(), None),
            },
            None if entry.matches(':').count() == 1 => {
                let (a, p) = entry.split_once(':').unwrap();
                (a.to_string(), p.parse::<u16>().ok())
            }
            None => (entry.clone(), None),
        };
        if want_port.is_some_and(|p| p != port) {
            return false;
        }
        if let (Some(ip), Some((net, bits))) = (ip, name.split_once('/')) {
            return match (net.parse::<std::net::IpAddr>(), bits.parse::<u32>()) {
                (Ok(net), Ok(bits)) => in_network(ip, net, bits),
                _ => false,
            };
        }
        if let Ok(e) = name.parse::<std::net::IpAddr>() {
            return ip == Some(e);
        }
        let name = name.trim_start_matches('*').trim_start_matches('.').trim_end_matches('.');
        !name.is_empty() && (host == name || host.strip_suffix(name).is_some_and(|before| before.ends_with('.')))
    })
}

/// Whether `ip` lies in the network `net`/`bits` (both IPv4 or both IPv6).
fn in_network(ip: std::net::IpAddr, net: std::net::IpAddr, bits: u32) -> bool {
    use std::net::IpAddr::{V4, V6};
    match (ip, net) {
        (V4(a), V4(n)) if bits <= 32 => {
            let mask = if bits == 0 { 0 } else { u32::MAX << (32 - bits) };
            u32::from(a) & mask == u32::from(n) & mask
        }
        (V6(a), V6(n)) if bits <= 128 => {
            let mask = if bits == 0 { 0 } else { u128::MAX << (128 - bits) };
            u128::from(a) & mask == u128::from(n) & mask
        }
        _ => false,
    }
}

/// The host (lower case, IPv6 without brackets, no trailing dot) and port (the scheme's if not
/// given) of an http(s) URL.
fn host_port(url: &str) -> Option<(String, u16)> {
    let (scheme, rest) = url.split_once("://")?;
    let default = match scheme.to_ascii_lowercase().as_str() {
        "https" => 443,
        "http" => 80,
        _ => return None,
    };
    let auth = rest.split(['/', '?', '#']).next()?.rsplit('@').next()?;
    let (host, port) = match auth.strip_prefix('[') {
        Some(v6) => {
            let (h, after) = v6.split_once(']')?;
            (h, after.strip_prefix(':'))
        }
        None => match auth.split_once(':') {
            Some((h, p)) => (h, Some(p)),
            None => (auth, None),
        },
    };
    let port = match port {
        Some(p) if !p.is_empty() => p.parse().ok()?,
        _ => default,
    };
    let host = host.trim_end_matches('.').to_ascii_lowercase();
    (!host.is_empty()).then_some((host, port))
}

type Sink = Arc<dyn Fn(&Value) + Send + Sync>;
static SINK: RwLock<Option<Sink>> = RwLock::new(None);

/// Where the progress of downloads goes as JSON ({"kind": "progress", "file", "done", "total",
/// "rate", "left_s", "resumed_at"}); None: nocry's progress events (the terminal's line).
pub fn set_sink(f: Option<Sink>) {
    *SINK.write().unwrap() = f;
}

fn progress(v: Value) {
    let sink = SINK.read().unwrap().clone();
    match sink {
        Some(f) => f(&v),
        None => {
            let note = match (v["rate"].as_f64(), v["left_s"].as_f64()) {
                (Some(r), Some(l)) if r > 0.0 => format!("  {:.1} MB/s  {} left", r / 1e6, crate::snapshot::say_duration(l)),
                _ => String::new(),
            };
            nocry_core::events::progress(
                v["file"].as_str().unwrap_or("downloading"),
                v["done"].as_u64().unwrap_or(0),
                v["total"].as_u64().unwrap_or(0),
                &note,
            )
        }
    }
}

/// Asks the running download (or nocry's long work: writing an image) to stop at its next safe point.
pub fn cancel() {
    nocry_core::events::cancel();
}

/// Said before a job that may be cancelled: an earlier cancel is forgotten.
pub fn reset_cancel() {
    nocry_core::events::reset_cancel();
}

/// What a file must be to be kept.
#[derive(Clone, Debug, Default)]
pub struct Want {
    /// bytes; 0: not known
    pub size: u64,
    pub md5: Option<String>,
    pub sha256: Option<String>,
}

impl Want {
    /// In words, for a plan or a message: "size and MD5".
    pub fn words(&self) -> String {
        let mut w = Vec::new();
        if self.size > 0 {
            w.push("size");
        }
        if self.md5.is_some() {
            w.push("MD5");
        }
        if self.sha256.is_some() {
            w.push("SHA-256");
        }
        if w.is_empty() {
            "nothing to verify against".into()
        } else if w.len() == 1 {
            w[0].into()
        } else {
            format!("{} and {}", w[..w.len() - 1].join(", "), w[w.len() - 1])
        }
    }
}

/// "local" of a plan's file that is on this computer but has no path to show (the factory package,
/// of which only the boot area is kept).
pub const ALREADY: &str = "already downloaded";

/// A download's name as shown: nocry keeps "<md5>_<file>", the name is the file's.
pub fn shown_name(dest: &Path) -> String {
    let n = dest.file_name().map(|f| f.to_string_lossy().to_string()).unwrap_or_default();
    match n.split_once('_') {
        Some((h, rest)) if h.len() == 32 && h.bytes().all(|b| b.is_ascii_hexdigit()) && !rest.is_empty() => rest.to_string(),
        _ => n,
    }
}

/// A plan file's source and check, as shown: "From Creality's file server · latest version (1.1.0.17)
/// · size and MD5 verified" (once on this computer; before, "verified after download").
pub fn source_words(f: &Value) -> String {
    let from = f["from"].as_str().unwrap_or("");
    let check = f["check"].as_str().unwrap_or("");
    if check.is_empty() {
        return from.to_string();
    }
    let when = if f["local"].is_string() { "verified" } else { "verified after download" };
    match check.split_once(" (") {
        Some((a, b)) => format!("{from} · {a} {when} ({b}"),
        None => format!("{from} · {check} {when}"),
    }
}

/// The firmware version a model was tested with: its "tested_version" (models.json), else the
/// first version (1.2.3.4, four parts or more) its "proven" text names.
pub fn tested_version(model: &Value) -> Option<String> {
    model["tested_version"]
        .as_str()
        .filter(|v| !v.trim().is_empty())
        .map(|v| v.trim().to_string())
        .or_else(|| model["proven"].as_str().and_then(|p| version_re().find(p)).map(|m| m.as_str().to_string()))
}

/// The version (1.2.3.4) in a firmware file's name: the last one in it.
pub fn version_in(file: &str) -> Option<String> {
    version_re().find_iter(file).last().map(|m| m.as_str().to_string())
}

fn version_re() -> &'static regex::Regex {
    static RE: std::sync::OnceLock<regex::Regex> = std::sync::OnceLock::new();
    RE.get_or_init(|| regex::Regex::new(r"\d+(?:\.\d+){3,}").unwrap())
}

/// Where a plan file stands: "saved in FOLDER", "already downloaded", "to download", "nothing to
/// download" (scribbler's own), "not on this computer yet" (a file you provide).
pub fn state_words(f: &Value) -> String {
    if f["role"] == "adbd" {
        return "nothing to download".into();
    }
    match f["local"].as_str() {
        Some(ALREADY) => ALREADY.into(),
        Some(p) => format!("saved in {}", Path::new(p).parent().map(|d| d.display().to_string()).unwrap_or_default()),
        None if f["fetch"] == true => "to download".into(),
        None => "not on this computer yet".into(),
    }
}

/// A file's MD5 and SHA-256, as hexadecimal text.
pub fn sums(path: &Path) -> Result<(String, String)> {
    use sha2::Digest as _;
    let mut f = std::fs::File::open(path)?;
    let (mut m, mut s) = (md5::Md5::new(), sha2::Sha256::new());
    let mut buf = vec![0u8; 1 << 20];
    loop {
        let n = f.read(&mut buf)?;
        if n == 0 {
            break;
        }
        m.update(&buf[..n]);
        s.update(&buf[..n]);
    }
    let hex = |b: &[u8]| b.iter().map(|x| format!("{x:02x}")).collect::<String>();
    Ok((hex(&m.finalize()), hex(&s.finalize())))
}

/// Whether a file is what is wanted: None when it is, else what differs (in words).
pub fn differs(path: &Path, want: &Want) -> Result<Option<String>> {
    let len = std::fs::metadata(path)?.len();
    if want.size > 0 && len != want.size {
        return Ok(Some(format!("it's {len} bytes, expected {}", want.size)));
    }
    if want.md5.is_none() && want.sha256.is_none() {
        return Ok(None);
    }
    let (md5, sha) = sums(path)?;
    if let Some(w) = &want.md5 {
        if !w.eq_ignore_ascii_case(&md5) {
            return Ok(Some(format!("MD5 is {md5}, expected {w}")));
        }
    }
    if let Some(w) = &want.sha256 {
        if !w.eq_ignore_ascii_case(&sha) {
            return Ok(Some(format!("SHA-256 is {sha}, expected {w}")));
        }
    }
    Ok(None)
}

/// The `.part` file beside a download.
pub fn part_of(dest: &Path) -> PathBuf {
    let mut s = dest.as_os_str().to_os_string();
    s.push(".part");
    PathBuf::from(s)
}

/// Tries of one download after a cut (each goes on where the last stopped).
const TRIES: u32 = 3;

/// Downloads `url` to `dest`, kept only if it is as wanted. A copy already at `dest` that checks
/// out is used as it is; a `.part` left by a cut is gone on with (Range), else started afresh. A cut
/// is tried again twice, from where it stopped; after that the `.part` stays for the next try. A
/// file that does not check out at the end is thrown away. Cancel: `nocry_core::events::cancel`.
pub fn resumable(url: &str, dest: &Path, want: &Want, say: &dyn Fn(&str)) -> Result<PathBuf> {
    if !(url.starts_with("https://") || cfg!(test) && url.starts_with("http://127.0.0.1:")) {
        bail!("won't download from a non-HTTPS address");
    }
    let file = shown_name(dest);
    if dest.is_file() {
        match differs(dest, want)? {
            None => {
                say(&format!("{file} is already downloaded"));
                return Ok(dest.to_path_buf());
            }
            Some(_) => {
                let _ = std::fs::remove_file(dest);
            }
        }
    }
    if let Some(d) = dest.parent() {
        std::fs::create_dir_all(d)?;
    }
    let part = part_of(dest);
    let mut last_err = None;
    for attempt in 1..=TRIES {
        nocry_core::events::check_cancelled()?;
        match once(url, &part, &file, want, say) {
            Ok(()) => {
                last_err = None;
                break;
            }
            Err(e) if is_cut(&e) && !cancelled(&e) && attempt < TRIES => {
                say(&format!("Download of {file} interrupted ({e:#}); resuming"));
                std::thread::sleep(Duration::from_secs(2));
                last_err = Some(e);
            }
            Err(e) => {
                if !is_cut(&e) {
                    let _ = std::fs::remove_file(&part);
                }
                return Err(e);
            }
        }
    }
    if let Some(e) = last_err {
        return Err(e);
    }
    say(&format!("Verifying {file}…"));
    if let Some(why) = differs(&part, want)? {
        let _ = std::fs::remove_file(&part);
        bail!("the downloaded {file} doesn't match the expected file ({why}), so it was deleted");
    }
    std::fs::rename(&part, dest)?;
    Ok(dest.to_path_buf())
}

/// An error worth going on from (the connection, a read, a cancel kept apart): the `.part` is kept.
#[derive(Debug)]
struct Cut(String);

impl std::fmt::Display for Cut {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for Cut {}

fn is_cut(e: &anyhow::Error) -> bool {
    e.chain().any(|c| c.downcast_ref::<Cut>().is_some()) || cancelled(e)
}

/// The user's cancel (nocry's flag): the `.part` is kept, nothing is tried again.
fn cancelled(e: &anyhow::Error) -> bool {
    e.to_string() == "cancelled"
}

/// One request: the rest of the file after what `part` has, appended (or the whole, afresh).
fn once(url: &str, part: &Path, file: &str, want: &Want, say: &dyn Fn(&str)) -> Result<()> {
    let have = std::fs::metadata(part).map(|m| m.len()).unwrap_or(0);
    if want.size > 0 && have == want.size {
        return Ok(());
    }
    if want.size > 0 && have > want.size {
        let _ = std::fs::remove_file(part);
        return once(url, part, file, want, say);
    }
    let mut req = agent(url, Duration::from_secs(60)).get(url);
    if have > 0 {
        req = req.set("Range", &format!("bytes={have}-"));
    }
    let resp = match req.call() {
        Ok(r) => r,
        // the server has no bytes after these: the file is whole (or the part is wrong: checked at the end)
        Err(ureq::Error::Status(416, _)) if have > 0 => return Ok(()),
        Err(ureq::Error::Status(code, r)) => bail!("{file}: the server replied {code} {}", r.status_text()),
        Err(ureq::Error::Transport(t)) => return Err(anyhow::Error::new(Cut(format!("couldn't reach the server for {file}: {t}")))),
    };
    let ranged = resp.status() == 206 && resp.header("Content-Range").is_some_and(|r| r.starts_with(&format!("bytes {have}-")));
    let start = if ranged { have } else { 0 };
    if have > 0 {
        if ranged {
            say(&format!("Resuming {file} at {} MB", have / 1_000_000));
        } else {
            say(&format!("The server can't resume downloads, so {file} starts over"));
        }
    }
    let total = resp.header("Content-Length").and_then(|l| l.parse::<u64>().ok()).map(|l| l + start).unwrap_or(want.size).max(want.size);
    let mut out = std::fs::OpenOptions::new().create(true).write(true).truncate(false).open(part)?;
    out.set_len(start)?;
    out.seek(std::io::SeekFrom::Start(start))?;
    let mut rd = resp.into_reader();
    let mut buf = vec![0u8; 256 * 1024];
    let (t0, mut last) = (Instant::now(), Instant::now() - Duration::from_secs(1));
    let mut done = start;
    let tell = |done: u64, final_: bool| {
        let rate = (done - start) as f64 / t0.elapsed().as_secs_f64().max(0.001);
        let left = if rate > 0.0 && total > done { Some((total - done) as f64 / rate) } else { None };
        progress(json!({"kind": "progress", "file": file, "done": done, "total": total, "rate": rate, "left_s": left,
                        "resumed_at": (start > 0).then_some(start), "end": final_}));
    };
    loop {
        if let Err(e) = nocry_core::events::check_cancelled() {
            out.flush()?;
            return Err(e);
        }
        let n = match rd.read(&mut buf) {
            Ok(n) => n,
            Err(e) => {
                out.flush()?;
                return Err(anyhow::Error::new(Cut(format!("download of {file} interrupted: {e}"))));
            }
        };
        if n == 0 {
            break;
        }
        out.write_all(&buf[..n])?;
        done += n as u64;
        if want.size > 0 && done > want.size {
            bail!("{file}: the server sent more than its {} bytes", want.size);
        }
        if last.elapsed() >= Duration::from_millis(250) {
            last = Instant::now();
            tell(done, false);
        }
    }
    out.sync_all().context("saving the download")?;
    tell(done, true);
    if want.size > 0 && done < want.size {
        return Err(anyhow::Error::new(Cut(format!("download of {file} ended early ({done} of {} bytes)", want.size))));
    }
    Ok(())
}

// ---- a model's firmware: what making a printer of it needs, fetched ahead (the wizard's step 3, `scribbler fetch`)

/// What making a printer of `model` would fetch or take: {"model", "name", "files": [{"role":
/// "update" | "factory" | "adbd" | "supplied", "file", "from", "host", "url", "size", "check",
/// "tested", "local", "fetch", "detail", and for an update "version" and "tested_version" when known}], "where", "fetch_bytes"}. `online`: ask Creality's catalogue which update
/// is the newest, for the models that take the newest (else that one is "asked when fetched").
pub fn plan(model: &Value, online: bool) -> Result<Value> {
    use crate::firmware::{find, strings};
    use nocry_core::catalog;
    let fw = &model["firmware"];
    let f = &fw["fetch"];
    let name = model["name"].as_str().unwrap_or("printer");
    let maker = model["maker"].as_str().unwrap_or("its maker");
    let mut files: Vec<Value> = Vec::new();
    let at = |p: Option<PathBuf>| p.map(|p| p.display().to_string());
    // the update (or package) itself: on this computer, where `create` looks for it
    let local = if crate::ocfs::is_variant(model) { crate::ocfs::find_package(model) } else { find(&strings(&fw["files"])) };
    let item = |file: &str, from: String, url: &str, size: Option<u64>, check: &str, tested: bool| {
        json!({"role": "update", "file": file, "from": from, "host": crate::doctor::host_of(url), "url": (!url.is_empty()).then_some(url),
               "size": size.filter(|s| *s > 0), "check": check, "tested": tested, "local": at(local.clone()), "fetch": local.is_none()})
    };
    if let Some(key) = f.as_str() {
        let c = catalog::load(Some(&catalog::default_data_dir()));
        let (_, x) = catalog::find(&c, key, "latest")?;
        let mut it = item(
            &x.file,
            format!("From {maker}'s file server · latest version ({})", x.version),
            &x.url,
            Some(x.size),
            "size and MD5",
            false,
        );
        it["version"] = json!(x.version);
        files.push(it);
    } else if crate::ocfs::is_variant(model) && !crate::ocfs::published(model) {
        // an OCFS package named before its release is published: no SHA-256 to check it by, so never downloaded
        files.push(json!({"role": "supplied", "file": local.as_ref().and_then(|p| p.file_name()).map(|n| n.to_string_lossy().to_string())
            .or_else(|| f["file"].as_str().map(str::to_string)).unwrap_or_else(|| strings(&fw["files"]).join(", ")),
            "from": format!("You provide this file: it is {}", crate::ocfs::NOT_PUBLISHED), "host": null, "url": null, "size": null, "check": "",
            "tested": false, "local": at(local.clone()), "fetch": false}));
    } else if let (Some(url), Some(file)) = (f["url"].as_str(), f["file"].as_str()) {
        let check = match (f["sha256"].is_string(), f["description"].is_string()) {
            (true, true) => "size and SHA-256 (also in the maker's description)",
            (true, false) => "size and SHA-256",
            _ => "size and MD5",
        };
        let from = if crate::ocfs::is_variant(model) {
            "From the project's GitHub releases".to_string()
        } else {
            format!("From {maker}'s file server · the version scribbler was tested with")
        };
        files.push(item(file, from, url, f["size"].as_u64(), check, true));
    } else if let (Some(series), Some(internal)) = (f["series"].as_str(), f["internal"].as_str()) {
        let newest = if online && local.is_none() {
            crate::firmware::newest_listed(&crate::firmware::creality_search(series)?, internal, f["prefix"].as_str().unwrap_or(""))
        } else {
            None
        };
        match newest {
            Some((url, file, size)) => {
                files.push(item(&file, format!("From {maker}'s file server · latest version"), &url, Some(size), "size and MD5", false))
            }
            None => files.push(item(
                local
                    .as_ref()
                    .and_then(|p| p.file_name())
                    .map(|f| f.to_string_lossy().to_string())
                    .as_deref()
                    .unwrap_or("the latest update Creality lists"),
                format!("From {maker}'s file server · latest version (looked up when downloading)"),
                "https://file2-cdn.creality.com/",
                None,
                "size and MD5",
                false,
            )),
        }
    } else {
        // a maker that publishes nothing to fetch: the user's file
        let pats = strings(&fw["files"]);
        files.push(json!({"role": "supplied", "file": if pats.is_empty() { "a copy of the printer's eMMC".to_string() } else { pats.join(", ") },
            "from": "You provide this file", "host": null, "url": null, "size": null, "check": "", "tested": false, "local": at(local.clone()), "fetch": false}));
    }
    // the family's factory package (the Ingenic printers: an update has no partition table or boot loader)
    if let Some(fam) = crate::firmware::family(model) {
        let own = local.as_ref().is_some_and(|p| p.extension().is_some_and(|e| e == "ingenic"));
        let boot = find(&strings(&fw["boot"]));
        let src = &nocry_core::boards::family(fam).boot;
        let need = !own && boot.is_none() && crate::firmware::factory_package_needed(fam);
        files.push(json!({"role": "factory", "file": src.file, "from": "From Creality's GitHub releases, shared by the whole printer family · provides the boot loader and partition table",
            "host": crate::doctor::host_of(src.url), "url": src.url, "size": src.size, "check": "boot area (SHA-256)", "tested": true,
            "local": if own { at(local.clone()) } else if boot.is_some() { at(boot) } else if need { None } else { Some(ALREADY.to_string()) },
            "fetch": need}));
    }
    // scribbler's adb service, which comes with this program
    if crate::developer::access(model)["adb"] == true {
        if let Ok(p) = crate::developer::find_adbd(model, None) {
            files.push(json!({"role": "adbd", "file": p.file_name().map(|f| f.to_string_lossy().to_string()), "from": "Included with scribbler · the printer's adb service",
                "host": null, "url": null, "size": std::fs::metadata(&p).ok().map(|m| m.len()), "check": "", "tested": true, "local": at(Some(p)), "fetch": false}));
        }
    }
    // an update with a version: the one scribbler was tested with, or which it is next to
    let tested = tested_version(model);
    for f in files.iter_mut().filter(|f| f["role"] == "update") {
        if !f["version"].is_string() {
            if let Some(v) = f["file"].as_str().and_then(version_in) {
                f["version"] = json!(v);
            }
        }
        if let Some(t) = &tested {
            f["tested_version"] = json!(t);
            if f["version"] == json!(t) {
                f["tested"] = json!(true);
            }
        }
    }
    for f in files.iter_mut() {
        f["detail"] = json!(source_words(f));
    }
    let fetch_bytes: u64 = files.iter().filter(|x| x["fetch"] == true).filter_map(|x| x["size"].as_u64()).sum();
    Ok(json!({"model": model["id"], "name": name, "files": files, "where": fw["where"], "fetch_bytes": fetch_bytes,
              "folder": crate::paths::firmware_dirs()[0].display().to_string(), "proxy": proxy_shown()}))
}

/// Fetches what making a printer of `model` needs and is not on this computer yet (its update, and for the
/// Ingenic printers the family's factory package, its boot area checked and kept). The files.
pub fn fetch_model(model: &Value, say: &dyn Fn(&str)) -> Result<Vec<PathBuf>> {
    let mut got =
        vec![if crate::ocfs::is_variant(model) { crate::ocfs::package_for(model, say)? } else { crate::firmware::for_model(model, say)? }];
    if let Some(fam) = crate::firmware::family(model) {
        let own = got[0].extension().is_some_and(|e| e == "ingenic");
        let boot = crate::firmware::find(&crate::firmware::strings(&model["firmware"]["boot"]));
        if !own && boot.is_none() && crate::firmware::factory_package_needed(fam) {
            let src = &nocry_core::boards::family(fam).boot;
            let data = crate::paths::cache().join("factory");
            say(&format!("Downloading the printer family's factory package {} (for the boot loader and partition table)", src.file));
            let dest = nocry_core::catalog::cached_path(&data.join("firmware"), src.url, src.file);
            got.push(resumable(src.url, &dest, &Want { size: src.size, ..Default::default() }, say)?);
            nocry_core::catalog::boot_area(&data, fam)?;
            say("Boot area verified (SHA-256) and saved");
        }
    }
    Ok(got)
}

/// A file the user gives for `model`: when it has the name of the file this program knows (the
/// model's fetched update), it is checked against what is known of it. {"known": bool, "differs":
/// why or null, "expected": {"file", "size"}}.
pub fn check_own(model: &Value, path: &Path) -> Result<Value> {
    let f = &model["firmware"]["fetch"];
    let name = path.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default();
    let (Some(file), Some(url)) = (f["file"].as_str(), f["url"].as_str()) else {
        return Ok(json!({"known": false, "differs": null, "expected": null}));
    };
    // nocry's cache keeps "<md5>_<file>"
    if name != file && !name.ends_with(&format!("_{file}")) {
        return Ok(json!({"known": false, "differs": null, "expected": {"file": file, "size": f["size"]}}));
    }
    let want = Want {
        size: f["size"].as_u64().unwrap_or(0),
        md5: nocry_core::catalog::url_md5(url),
        sha256: f["sha256"].as_str().map(str::to_string),
    };
    Ok(json!({"known": true, "differs": differs(path, &want)?, "expected": {"file": file, "size": f["size"], "check": want.words()}}))
}

#[cfg(test)]
mod tests;
