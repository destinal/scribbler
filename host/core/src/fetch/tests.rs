use super::*;
use std::io::{BufRead, BufReader};
use std::net::TcpListener;
use std::sync::Mutex;

/// How the test server answers one connection.
#[derive(Clone, Copy)]
struct Answer {
    /// answer a Range request with 206 and the rest (else 200 and the whole)
    range: bool,
    /// close the connection after this many bytes of the body (a cut)
    cut: Option<usize>,
    /// after this many bytes of the body, wait this long before the rest
    pause: Option<(usize, u64)>,
}

const WHOLE: Answer = Answer { range: true, cut: None, pause: None };

/// A server on 127.0.0.1 that answers its connections in turn as told (the last answer for any
/// more), keeping each request's Range header ("" for none).
fn serve(body: Vec<u8>, answers: Vec<Answer>) -> (String, Arc<Mutex<Vec<String>>>) {
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let url = format!("http://127.0.0.1:{}/file.bin", l.local_addr().unwrap().port());
    let seen = Arc::new(Mutex::new(Vec::new()));
    let seen2 = seen.clone();
    std::thread::spawn(move || {
        for (i, conn) in l.incoming().enumerate() {
            let Ok(mut c) = conn else { return };
            let a = answers[i.min(answers.len() - 1)];
            let mut r = BufReader::new(c.try_clone().unwrap());
            let mut range = String::new();
            loop {
                let mut line = String::new();
                if r.read_line(&mut line).unwrap_or(0) == 0 || line.trim().is_empty() {
                    break;
                }
                if let Some(v) = line.to_ascii_lowercase().strip_prefix("range:") {
                    range = v.trim().to_string();
                }
            }
            seen2.lock().unwrap().push(range.clone());
            let from: usize = range.strip_prefix("bytes=").and_then(|v| v.trim_end_matches('-').parse().ok()).unwrap_or(0);
            let (head, part) = if a.range && from > 0 {
                (
                    format!(
                        "HTTP/1.1 206 Partial Content\r\nContent-Length: {}\r\nContent-Range: bytes {from}-{}/{}\r\nConnection: close\r\n\r\n",
                        body.len() - from,
                        body.len() - 1,
                        body.len()
                    ),
                    &body[from..],
                )
            } else {
                (format!("HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", body.len()), &body[..])
            };
            let _ = c.write_all(head.as_bytes());
            let mut sent = 0;
            while sent < part.len() {
                let mut n = (part.len() - sent).min(4096);
                if let Some(cut) = a.cut {
                    if sent >= cut {
                        break;
                    }
                    n = n.min(cut - sent);
                }
                if let Some((at, ms)) = a.pause {
                    if sent < at && sent + n >= at {
                        n = at - sent;
                        let _ = c.write_all(&part[sent..sent + n]);
                        sent += n;
                        let _ = c.flush();
                        std::thread::sleep(Duration::from_millis(ms));
                        continue;
                    }
                }
                if c.write_all(&part[sent..sent + n]).is_err() {
                    break;
                }
                sent += n;
            }
            let _ = c.flush();
            let _ = c.shutdown(std::net::Shutdown::Both);
        }
    });
    (url, seen)
}

fn temp(name: &str) -> PathBuf {
    let d = std::env::temp_dir().join(format!("scribbler-fetch-{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}

fn body() -> Vec<u8> {
    (0..300_000u32).map(|i| (i * 7 + i / 251) as u8).collect()
}

fn want_of(b: &[u8]) -> Want {
    use sha2::Digest as _;
    let hex = |x: &[u8]| x.iter().map(|y| format!("{y:02x}")).collect::<String>();
    Want { size: b.len() as u64, md5: Some(hex(&md5::Md5::digest(b))), sha256: Some(hex(&sha2::Sha256::digest(b))) }
}

/// All in one test, one after the other: the cancel flag is the whole program's.
#[test]
fn downloads_go_on_after_a_cut() {
    let b = body();
    let want = want_of(&b);
    let quiet = |_: &str| {};

    // whole, at once
    let d = temp("whole");
    let (url, seen) = serve(b.clone(), vec![WHOLE]);
    let got = resumable(&url, &d.join("f.bin"), &want, &quiet).unwrap();
    assert_eq!(std::fs::read(&got).unwrap(), b);
    assert!(!part_of(&got).exists());
    assert_eq!(*seen.lock().unwrap(), vec![""]);
    // there and as wanted: not asked again
    resumable(&url, &d.join("f.bin"), &want, &quiet).unwrap();
    assert_eq!(seen.lock().unwrap().len(), 1);

    // a cut at 40 %, then on from there with Range
    let d = temp("cut");
    let cut = b.len() * 4 / 10;
    let (url, seen) = serve(b.clone(), vec![Answer { cut: Some(cut), ..WHOLE }, WHOLE]);
    let said = Mutex::new(Vec::new());
    let got = resumable(&url, &d.join("f.bin"), &want, &|l| said.lock().unwrap().push(l.to_string())).unwrap();
    assert_eq!(std::fs::read(&got).unwrap(), b);
    assert_eq!(*seen.lock().unwrap(), vec![String::new(), format!("bytes={cut}-")]);
    assert!(said.lock().unwrap().iter().any(|l| l.contains("Resuming f.bin")), "{:?}", said.lock().unwrap());

    // a .part left by an earlier run: gone on with
    let d = temp("left");
    std::fs::write(part_of(&d.join("f.bin")), &b[..1000]).unwrap();
    let (url, seen) = serve(b.clone(), vec![WHOLE]);
    resumable(&url, &d.join("f.bin"), &want, &quiet).unwrap();
    assert_eq!(*seen.lock().unwrap(), vec!["bytes=1000-"]);

    // a server that does not go on where it stopped: from the start, and still right
    let d = temp("norange");
    let (url, seen) = serve(b.clone(), vec![Answer { cut: Some(cut), range: false, pause: None }, Answer { range: false, ..WHOLE }]);
    let got = resumable(&url, &d.join("f.bin"), &want, &quiet).unwrap();
    assert_eq!(std::fs::read(&got).unwrap(), b);
    assert_eq!(seen.lock().unwrap()[1], format!("bytes={cut}-"));

    // cut every time: given up after the tries, the .part kept for the next time
    let d = temp("gone");
    let (url, seen) = serve(b.clone(), vec![Answer { cut: Some(1000), range: false, pause: None }]);
    assert!(resumable(&url, &d.join("f.bin"), &want, &quiet).is_err());
    assert_eq!(seen.lock().unwrap().len(), TRIES as usize);
    assert!(part_of(&d.join("f.bin")).exists() && !d.join("f.bin").exists());

    // the wrong file (another hash, or another size): refused, nothing kept
    let d = temp("wrong");
    let (url, _) = serve(b.clone(), vec![WHOLE]);
    let other = Want { sha256: Some("0".repeat(64)), ..want.clone() };
    let e = resumable(&url, &d.join("f.bin"), &other, &quiet).unwrap_err();
    assert!(format!("{e:#}").contains("SHA-256"), "{e:#}");
    assert!(!d.join("f.bin").exists() && !part_of(&d.join("f.bin")).exists());
    let (url, _) = serve(b.clone(), vec![WHOLE]);
    let bigger = Want { size: b.len() as u64 + 5, md5: None, sha256: None };
    assert!(resumable(&url, &d.join("g.bin"), &bigger, &quiet).is_err());

    // progress as JSON to the sink, about four times a second, and once at the end
    let d = temp("progress");
    let (url, _) = serve(b.clone(), vec![Answer { pause: Some((100_000, 600)), ..WHOLE }]);
    let lines = Arc::new(Mutex::new(Vec::<Value>::new()));
    let l2 = lines.clone();
    set_sink(Some(Arc::new(move |v: &Value| l2.lock().unwrap().push(v.clone()))));
    resumable(&url, &d.join("f.bin"), &want, &quiet).unwrap();
    set_sink(None);
    let got = lines.lock().unwrap().clone();
    let last = got.last().unwrap();
    assert!(last["end"] == true && last["done"] == b.len() as u64 && last["total"] == b.len() as u64, "{got:?}");
    assert!(got.iter().any(|v| v["end"] == false && v["done"].as_u64().unwrap() >= 100_000), "{got:?}");

    // cancelled mid-way: stopped, the .part kept; the next run goes on from there
    let d = temp("cancel");
    let (url, seen) = serve(b.clone(), vec![Answer { pause: Some((50_000, 1500)), ..WHOLE }, WHOLE]);
    let t = std::thread::spawn(|| {
        std::thread::sleep(Duration::from_millis(500));
        nocry_core::events::cancel();
    });
    let e = resumable(&url, &d.join("f.bin"), &want, &quiet).unwrap_err();
    t.join().unwrap();
    nocry_core::events::reset_cancel();
    assert_eq!(e.to_string(), "cancelled");
    let kept = std::fs::metadata(part_of(&d.join("f.bin"))).unwrap().len();
    assert!(kept >= 50_000 && kept < b.len() as u64, "{kept}");
    resumable(&url, &d.join("f.bin"), &want, &quiet).unwrap();
    assert_eq!(seen.lock().unwrap()[1], format!("bytes={kept}-"));
    assert_eq!(std::fs::read(d.join("f.bin")).unwrap(), b);

    for n in ["whole", "cut", "left", "norange", "gone", "wrong", "progress", "cancel"] {
        let _ = std::fs::remove_dir_all(std::env::temp_dir().join(format!("scribbler-fetch-{n}-{}", std::process::id())));
    }
}

#[test]
fn the_proxy_is_shown_without_its_password() {
    assert_eq!(without_password("http://user:secret@proxy.example:3128"), "http://proxy.example:3128");
    assert_eq!(without_password("proxy.example:3128"), "proxy.example:3128");
}

#[test]
fn a_want_in_words() {
    assert_eq!(Want::default().words(), "nothing to verify against");
    assert_eq!(Want { size: 3, md5: Some("x".into()), sha256: None }.words(), "size and MD5");
    assert_eq!(Want { size: 3, md5: Some("x".into()), sha256: Some("y".into()) }.words(), "size, MD5 and SHA-256");
}

#[test]
fn a_download_is_shown_by_its_own_name() {
    assert_eq!(shown_name(Path::new("/d/fd5ef4b38a5ac1e0cf2aec6847137f77_KE_ota.img")), "KE_ota.img");
    assert_eq!(shown_name(Path::new("/d/Ender-3_V3_KE.img")), "Ender-3_V3_KE.img");
}

#[test]
fn the_systems_proxy_is_read() {
    let reg = "\nHKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings\n    ProxyEnable    REG_DWORD    0x1\n    ProxyServer    REG_SZ    proxy.example:3128\n";
    assert_eq!(windows_proxy(reg).as_deref(), Some("http://proxy.example:3128"));
    assert_eq!(windows_proxy(&reg.replace("0x1", "0x0")), None);
    let both = reg.replace("proxy.example:3128", "http=a.example:80;https=b.example:443");
    assert_eq!(windows_proxy(&both).as_deref(), Some("http://b.example:443"));
    let mac = "<dictionary> {\n  HTTPEnable : 0\n  HTTPSEnable : 1\n  HTTPSPort : 8080\n  HTTPSProxy : proxy.example\n}\n";
    assert_eq!(macos_proxy(mac).as_deref(), Some("http://proxy.example:8080"));
    assert_eq!(macos_proxy(&mac.replace("HTTPSEnable : 1", "HTTPSEnable : 0")), None);
}

#[test]
fn the_tested_version_and_a_files_version() {
    let m = serde_json::json!({"proven": "Re-tested 2026-12-01 (1.1.0.12, from this program): boot. Earlier (2026-11-28): 1.1.0.9."});
    assert_eq!(tested_version(&m).as_deref(), Some("1.1.0.12"));
    // models.json's own field comes first (three parts are fine there)
    let m = serde_json::json!({"tested_version": "2.3.3", "proven": "Seen with 1.1.0.9."});
    assert_eq!(tested_version(&m).as_deref(), Some("2.3.3"));
    assert_eq!(tested_version(&serde_json::json!({})), None);
    assert_eq!(version_in("Ender-3_V3_KE_F005_ota_img_V1.1.0.17.img").as_deref(), Some("1.1.0.17"));
    assert_eq!(version_in("NEBULA_ota_img_V8.1.1.0.29.img").as_deref(), Some("8.1.1.0.29"));
    assert_eq!(version_in("printer.img"), None);
}

#[test]
fn no_proxy_names_the_hosts_reached_directly() {
    let url = "https://download.example.com/fw/update.bin";
    // a name: itself and every name under it, with or without a leading dot or "*."
    for list in ["example.com", ".example.com", "*.example.com", "download.example.com", "EXAMPLE.COM.", "other.org, example.com"] {
        assert!(bypasses(list, url), "{list}");
    }
    assert!(bypasses("example.com", "https://example.com/"));
    // not a name that only ends the same way, nor another name
    for list in ["ample.com", "wnload.example.com", "example.org", "", " , ", "com.example"] {
        assert!(!bypasses(list, url), "{list}");
    }
    assert!(!bypasses("example.com", "https://badexample.com/"));
    // "*" alone: everything; spaces as separators too
    assert!(bypasses("*", url));
    assert!(bypasses("localhost example.com", url));
    // a port: only that port (the scheme's when the URL gives none)
    assert!(bypasses("example.com:443", url));
    assert!(!bypasses("example.com:8443", url));
    assert!(bypasses("example.com:8080", "http://dl.example.com:8080/a"));
    assert!(bypasses("example.com:80", "http://dl.example.com/a"));
    // a user name in the URL is not the host
    assert!(!bypasses("example.com", "https://example.com@evil.test/"));
    // IP addresses: the address itself, or a network
    assert!(bypasses("192.168.1.10", "http://192.168.1.10:7125/x"));
    assert!(!bypasses("192.168.1.1", "http://192.168.1.10/x"));
    assert!(bypasses("10.0.0.0/8,192.168.0.0/16", "http://192.168.4.2/x"));
    assert!(!bypasses("10.0.0.0/8", "http://11.0.0.1/x"));
    assert!(bypasses("0.0.0.0/0", "http://11.0.0.1/x"));
    assert!(bypasses("::1", "http://[::1]:8080/x"));
    assert!(bypasses("[::1]:8080", "http://[::1]:8080/x"));
    assert!(bypasses("fd00::/8", "https://[fd12:3456::1]/x"));
    assert!(!bypasses("fd00::/8", "https://[fe80::1]/x"));
    // a network does not match a name, an IPv4 network not an IPv6 address
    assert!(!bypasses("10.0.0.0/8", url));
    assert!(!bypasses("0.0.0.0/0", "https://[::1]/"));
    // not an http(s) URL: nothing to decide
    assert!(!bypasses("*", "ftp://example.com/"));
}

#[test]
fn every_working_model_names_the_version_it_was_tested_with_where_the_maker_numbers_them() {
    let models: Vec<Value> = serde_json::from_str(include_str!("../models.json")).unwrap();
    for m in &models {
        if let Some(v) = m.get("tested_version") {
            let v = v.as_str().unwrap_or_default();
            assert!(!v.is_empty() && v.split('.').all(|p| p.parse::<u64>().is_ok()), "{}: {v}", m["id"]);
            assert_eq!(m["state"], "works", "{}: a tested version on a model that isn't marked works", m["id"]);
        }
        // a model fetched as one named file: that file is the tested one
        if let Some(file) = m["firmware"]["fetch"]["file"].as_str().filter(|_| m.get("tested_version").is_some()) {
            if let Some(v) = version_in(file) {
                assert_eq!(Some(v), tested_version(m), "{}", m["id"]);
            }
        }
    }
    for id in ["k1c", "ender3-v3-ke", "snapmaker-u1", "k2", "k3", "hi"] {
        assert!(models.iter().any(|m| m["id"] == id && m["tested_version"].is_string()), "{id}");
    }
}
