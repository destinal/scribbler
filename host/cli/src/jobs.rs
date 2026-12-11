//! The commands for scripts and test jobs (`tools`: wait, run-test, logs, messages --follow) and
//! the snapshots of printers (`snapshot`: snapshot, snapshots, snapshot-import, snapshot-delete,
//! restore, create ... from=).

use anyhow::{anyhow, bail, Result};
use scribbler_core::machine::Machine;
use scribbler_core::snapshot::{self, Taking};
use scribbler_core::tools::{self, Outcome, Waiting, Want};
use std::io::IsTerminal;
use std::path::PathBuf;
use std::time::Duration;

/// --options' values by name (flags without a value: "").
type Opts = Vec<(String, String)>;

/// Words and --options: (the words, the options).
fn options(args: &[String], with_value: &[&str]) -> Result<(Vec<String>, Opts)> {
    let (mut words, mut opts) = (Vec::new(), Vec::new());
    let mut it = args.iter();
    while let Some(a) = it.next() {
        if let Some(name) = a.strip_prefix("--") {
            let (name, inline) = match name.split_once('=') {
                Some((n, v)) => (n, Some(v.to_string())),
                None => (name, None),
            };
            if with_value.contains(&name) {
                let Some(v) = inline.or_else(|| it.next().cloned()) else { bail!("--{name} needs a value") };
                opts.push((name.to_string(), v));
            } else {
                opts.push((name.to_string(), String::new()));
            }
        } else {
            words.push(a.clone());
        }
    }
    Ok((words, opts))
}

fn opt<'a>(opts: &'a [(String, String)], name: &str) -> Option<&'a str> {
    opts.iter().rev().find(|(n, _)| n == name).map(|(_, v)| v.as_str())
}

fn seconds(opts: &[(String, String)], name: &str) -> Result<Option<Duration>> {
    match opt(opts, name) {
        None => Ok(None),
        Some(v) => match snapshot::parse_duration(v) {
            Some(s) => Ok(Some(Duration::from_secs_f64(s))),
            None => bail!("--{name}: seconds, or as 90s, 40m, 1h30m"),
        },
    }
}

fn check(opts: &[(String, String)], known: &[&str]) -> Result<()> {
    for (n, _) in opts {
        if !known.contains(&n.as_str()) {
            bail!("unknown option --{n}");
        }
    }
    Ok(())
}

/// The commands' exit statuses: 0 done/reached, 1 timed out, 2 an error state; 3 it could not be done.
fn exit(code: i32) -> ! {
    use std::io::Write;
    let _ = std::io::stdout().flush();
    std::process::exit(code)
}

/// The printer's screen as its window shows it, width and height in pixels: the panel turned as
/// the printer's screen is mounted (the setting "rotate", else as built), where the board can turn
/// its picture; else the model's screen. (models.json's "screen" is the panel's own frame on some
/// models - the K2 family, the K3, the Creator 5 - and the window's on others.)
fn window_frame(m: &Machine) -> (f64, f64) {
    let mount = m.board().ok().and_then(|b| b.screen_mount());
    match mount {
        Some(mount) if m.board().is_ok_and(|b| b.serial_screen().is_none()) => {
            let turn = m.meta["settings"]["rotate"].as_i64().or(mount["as_built"].as_i64()).unwrap_or(0);
            let (pw, ph) = (mount["panel"][0].as_f64().unwrap_or(800.0), mount["panel"][1].as_f64().unwrap_or(480.0));
            if turn / 90 % 2 == 1 {
                (ph, pw)
            } else {
                (pw, ph)
            }
        }
        _ => {
            let model = m.model();
            (model["screen"][0].as_f64().unwrap_or(800.0), model["screen"][1].as_f64().unwrap_or(480.0))
        }
    }
}

/// `touch ID X Y [--hold SECONDS] [--frame WxH]`: a finger on the printer's screen, as a touch in
/// its window. X, Y in the screen's pixels as the window shows it (`window_frame`). With --hold it
/// stays down that long - also across the printer's own restart, and from the moment a printer
/// just switched on first listens, which is how a boot loader that looks for a held screen is told
/// (nocryboot's way into its rescue system). --frame: X, Y in a W x H frame of one's own, scaled
/// onto the window's: 480x800 is the frame the K2 family's, the K3's and the Creator 5's taps were
/// given in before they took the window's, for scripts written then.
pub fn touch(args: &[String]) -> Result<()> {
    let (words, opts) = options(&args[1..], &["hold", "frame"])?;
    check(&opts, &["hold", "frame"])?;
    let (Some(id), Some(x), Some(y)) =
        (words.first(), words.get(1).and_then(|w| w.parse::<f64>().ok()), words.get(2).and_then(|w| w.parse::<f64>().ok()))
    else {
        bail!("touch ID X Y [--hold SECONDS] [--frame WxH]   (X, Y: pixels of the screen as its window shows it)")
    };
    let hold = seconds(&opts, "hold")?.unwrap_or(Duration::from_millis(250));
    let m = Machine::open(id)?;
    // (a touch screen with a processor of its own, the Plus 4's: the touches are its panel's, emulated or simulated)
    let panel = m.board().is_ok_and(|b| b.serial_screen().is_some()) && scribbler_core::serial_screen::mode(&m.meta["settings"]) != "off";
    let (w, h) = match opt(&opts, "frame") {
        Some(f) => f
            .split_once('x')
            .and_then(|(w, h)| Some((w.parse::<f64>().ok()?, h.parse::<f64>().ok()?)))
            .filter(|(w, h)| *w >= 1.0 && *h >= 1.0)
            .ok_or_else(|| anyhow!("touch: --frame WxH, as in 480x800"))?,
        None => window_frame(&m),
    };
    if !(0.0..w).contains(&x) || !(0.0..h).contains(&y) {
        bail!("touch: the screen is {w} x {h}; {x}, {y} is not on it");
    }
    // a printer switched on a moment ago: its emulator answers within a few seconds. The emulator's QMP socket takes
    // one client at a time, so it is held only to send: the finger goes down, the socket is free for the hold (a
    // screenshot, the window's own touches), and a new connection lifts the finger.
    let qmp_end = if panel { scribbler_core::serial_screen::QMP } else { "pad-qmp" };
    let connect = |within: Duration| -> Result<scribbler_core::qmp::Qmp> {
        let began = std::time::Instant::now();
        loop {
            let end = m.endpoints().find(qmp_end);
            match end.map(|e| scribbler_core::qmp::Qmp::connect(&e, Duration::from_secs(2))) {
                Some(Ok(q)) => return Ok(q),
                _ if began.elapsed() > within => bail!("the printer does not answer (is it switched on?)"),
                _ => std::thread::sleep(Duration::from_millis(50)),
            }
        }
    };
    let at = |v: f64, size: f64| ((v * 32768.0 / size) as i64).clamp(0, 32767);
    let button = |down: bool| serde_json::json!({"events": [{"type": "btn", "data": {"button": "left", "down": down}}]});
    {
        let mut q = connect(Duration::from_secs(15))?;
        q.cmd(
            "input-send-event",
            serde_json::json!({"events": [{"type": "abs", "data": {"axis": "x", "value": at(x, w)}}, {"type": "abs", "data": {"axis": "y", "value": at(y, h)}}]}),
        )?;
        q.cmd("input-send-event", button(true))?;
    }
    std::thread::sleep(hold);
    connect(Duration::from_secs(15))?.cmd("input-send-event", button(false))?;
    Ok(())
}

pub fn wait(args: &[String]) -> Result<()> {
    let r = (|| -> Result<i32> {
        let (words, opts) = options(&args[1..], &["timeout", "grace"])?;
        check(&opts, &["timeout", "grace", "quiet"])?;
        let (Some(id), Some(state)) = (words.first(), words.get(1)) else {
            bail!("wait ID {} [--timeout SECONDS] [--grace SECONDS]", tools::WANTS)
        };
        let want: Want = state.parse()?;
        Machine::open(id)?;
        let mut w = Waiting::default();
        w.timeout = seconds(&opts, "timeout")?.unwrap_or(w.timeout);
        w.grace = seconds(&opts, "grace")?.unwrap_or(w.grace);
        let quiet = opt(&opts, "quiet").is_some();
        let began = std::time::Instant::now();
        let o = tools::wait(id, want, w, &mut |s| {
            if !quiet {
                eprintln!("{:>7.1}s  {}", began.elapsed().as_secs_f64(), s.line())
            }
        })?;
        match &o {
            Outcome::Reached(s) => println!("{state}: {}", s.line()),
            Outcome::TimedOut(s) => println!("timed out after {}: {}", snapshot::say_duration(w.timeout.as_secs_f64()), s.line()),
            Outcome::Failed(why, _) => println!("error: {why}"),
        }
        Ok(o.code())
    })();
    match r {
        Ok(code) => exit(code),
        Err(e) => {
            eprintln!("scribbler: {e:#}");
            exit(3)
        }
    }
}

fn messages_of(m: &Machine, since: f64) -> Result<serde_json::Value> {
    tools::klipper_messages(m, since)
}

pub fn run_test(args: &[String]) -> Result<()> {
    let r = (|| -> Result<i32> {
        let known = ["timeout", "grace", "logs", "start", "gcode", "fault", "faults", "expect", "within"];
        let (words, opts) = options(&args[1..], &known)?;
        check(&opts, &known)?;
        let (Some(id), Some(file)) = (words.first(), words.get(1)) else {
            bail!("run-test ID FILE.gcode [--timeout SECONDS] [--logs DIR] [--start \"START_PRINT ...\"] [--gcode CMD]... [--fault \"PART=KIND --at WHEN\"]... [--faults PLAN.json] [--expect TEXT|usual --within TIME]")
        };
        let t = tools::Test {
            file: PathBuf::from(file),
            timeout: seconds(&opts, "timeout")?,
            grace: seconds(&opts, "grace")?,
            logs: opt(&opts, "logs").map(PathBuf::from),
            start: opt(&opts, "start").map(str::to_string),
            before: opts.iter().filter(|(n, _)| n == "gcode").map(|(_, v)| v.clone()).collect(),
            faults: test_faults(id, &opts)?,
        };
        let began = std::time::Instant::now();
        let result = tools::run_test(id, &t, Some(&messages_of), &mut |l| eprintln!("{:>7.1}s  {l}", began.elapsed().as_secs_f64()))?;
        println!("{}", serde_json::to_string_pretty(&result)?);
        Ok(match result["state"].as_str().unwrap_or("") {
            "complete" | "fault-caught" => 0,
            "timeout" | "not-ready" => 1,
            _ => 2,
        })
    })();
    match r {
        Ok(code) => exit(code),
        Err(e) => {
            eprintln!("scribbler: {e:#}");
            exit(3)
        }
    }
}

/// run-test's --fault (any number), --faults PLAN, --expect, --within (`faults::TestFaults`).
fn test_faults(id: &str, opts: &[(String, String)]) -> Result<scribbler_core::faults::TestFaults> {
    use scribbler_core::faults;
    let mut list = Vec::new();
    for (_, line) in opts.iter().filter(|(n, _)| n == "fault") {
        list.push(faults::fault_line(line)?);
    }
    if let Some(plan) = opt(opts, "faults") {
        let p = PathBuf::from(plan);
        let p = if p.exists() { p } else { Machine::open(id)?.dir.join(faults::PLANS).join(plan) };
        list.extend(faults::plan_read(&p)?);
    }
    if !list.is_empty() {
        faults::plan_check(&faults::parts_of(&Machine::open(id)?), &list)?;
    }
    let expect = opt(opts, "expect").map(str::to_string);
    if expect.is_some() && list.is_empty() {
        bail!("--expect goes with --fault or --faults");
    }
    let within = match opt(opts, "within") {
        None => 60.0,
        Some(v) => snapshot::parse_duration(v).ok_or_else(|| anyhow::anyhow!("--within: seconds, or as 90s, 2m"))?,
    };
    Ok(faults::TestFaults { faults: list, expect, within })
}

pub fn logs(args: &[String]) -> Result<()> {
    let (Some(id), Some(dir)) = (args.get(1), args.get(2)) else { bail!("logs ID DIR") };
    let m = Machine::open(id)?;
    let manifest = tools::collect_logs(&m, std::path::Path::new(dir), Some(&messages_of))?;
    for (name, f) in manifest["files"].as_object().into_iter().flatten() {
        println!("{name:<28} {:>10} bytes  {}", f["bytes"], f["from"].as_str().unwrap_or(""));
    }
    for (name, why) in manifest["missing"].as_object().into_iter().flatten() {
        println!("{name:<28} missing: {}", why.as_str().unwrap_or(""));
    }
    Ok(())
}

fn print_message(m: &serde_json::Value) {
    let mark = if m["type"] == "command" { "> " } else { "" };
    println!("{mark}{}", m["message"].as_str().unwrap_or(""));
}

/// A message, and under it scribbler's own line where a chip's crash explains it ("# scribbler: ...";
/// Klipper's files are not changed: `log` stays raw).
fn print_annotated(m: &Machine, a: &mut scribbler_core::crash::Annotator, x: &serde_json::Value) {
    print_message(x);
    if let Some(note) = a.note(m, x["message"].as_str().unwrap_or(""), x["time"].as_f64()) {
        println!("# scribbler: {note}");
    }
}

/// `messages ID [--follow]`: what Klipper said (Moonraker's store; else, live through our adb, what
/// comes in a few seconds), then with --follow what comes, until the printer is off.
pub fn messages(id: &str, follow: bool) -> Result<()> {
    let m = Machine::open(id)?;
    let mut last = 0.0;
    let mut notes = scribbler_core::crash::Annotator::default();
    let first = tools::klipper_messages(&m, 0.0)?;
    let show = |v: &serde_json::Value, last: &mut f64, notes: &mut scribbler_core::crash::Annotator| {
        for x in v["messages"].as_array().into_iter().flatten() {
            print_annotated(&m, notes, x);
            *last = x["time"].as_f64().unwrap_or(*last);
        }
    };
    show(&first, &mut last, &mut notes);
    if first["via"] != "moonraker" && !follow {
        // live only: what comes in a little while
        std::thread::sleep(Duration::from_secs(5));
        show(&tools::klipper_messages(&m, last)?, &mut last, &mut notes);
        return Ok(());
    }
    if follow {
        tools::follow_messages(id, last, &messages_of, &mut |x| print_annotated(&m, &mut notes, x), &|| false)?;
    }
    Ok(())
}

/// `report ID [FILE.zip] [--list]`: the printer report (scribbler_core::report); --list: what would go in and what was
/// taken out, nothing written.
pub fn report(m: &Machine, args: &[String]) -> Result<()> {
    let list = args.iter().any(|a| a == "--list");
    let file = args.iter().find(|a| !a.starts_with("--"));
    if let Some(a) = args.iter().find(|a| a.starts_with("--") && *a != "--list") {
        bail!("report ID [FILE.zip] [--list]: not \"{a}\"");
    }
    let p = scribbler_core::report::preview(m, &serde_json::json!({"refresh": true}))?;
    let size = |n: &serde_json::Value| scribbler_core::report::size_words(n.as_u64().unwrap_or(0) as usize);
    for f in p["files"].as_array().into_iter().flatten() {
        let kinds: Vec<String> = f["kinds"].as_object().into_iter().flatten().map(|(k, n)| format!("{k} {n}")).collect();
        let taken = if kinds.is_empty() { String::new() } else { format!("  taken out: {}", kinds.join(", ")) };
        let cut = f["cut"].as_str().map(|c| format!("  ({c})")).unwrap_or_default();
        eprintln!("{:<44} {:>10}{cut}{taken}", f["name"].as_str().unwrap_or(""), size(&f["bytes"]));
    }
    for x in p["missing"].as_array().into_iter().flatten() {
        eprintln!("{:<44} not in it: {}", x["name"].as_str().unwrap_or(""), x["why"].as_str().unwrap_or(""));
    }
    let kinds = &p["kinds"];
    let taken: Vec<String> =
        p["taken_out"].as_object().into_iter().flatten().map(|(k, n)| format!("{} {n}", kinds[k].as_str().unwrap_or(k))).collect();
    eprintln!("taken out: {}", if taken.is_empty() { "nothing found".to_string() } else { taken.join(", ") });
    eprintln!(
        "about {} packed; only the kinds listed in README.txt are looked for - read the files before you share them",
        size(&p["packed_estimate"])
    );
    if list {
        return Ok(());
    }
    let w = scribbler_core::report::write(m, &serde_json::json!({"to": file}))?;
    println!("{}", w["file"].as_str().unwrap_or(""));
    Ok(())
}

// ---- freeze and thaw

/// The default safety timeout: a frozen printer resumes by itself this long after `freeze`, so it
/// never stays frozen if the tool or this command goes away.
const FREEZE_TIMEOUT: Duration = Duration::from_secs(120);

/// `thaw ID`: resume a frozen printer's emulators. Idempotent - safe to run on one already running.
pub fn thaw(args: &[String]) -> Result<()> {
    let Some(id) = args.get(1) else { bail!("thaw ID") };
    let m = Machine::open(id)?;
    if tools::frozen_until(&m).is_none() {
        // no marker: either never frozen, or already thawed. Resume anyway, in case a marker was lost.
        if let Err(e) = tools::thaw(&m) {
            println!("{id} is already running ({e:#})");
            return Ok(());
        }
    } else {
        tools::thaw(&m)?;
    }
    println!("{id} is running again (its virtual clock is advancing)");
    Ok(())
}

/// Holds the freeze until the safety timeout, the marker being cleared (another `thaw`), or - on a
/// terminal - a line on standard input. Returns when it is time to resume.
fn hold_frozen(m: &Machine, id: &str, timeout: Duration) {
    let rx = std::io::stdin().is_terminal().then(|| {
        let (tx, rx) = std::sync::mpsc::channel();
        std::thread::spawn(move || {
            let _ = std::io::stdin().read_line(&mut String::new());
            let _ = tx.send(());
        });
        rx
    });
    let began = std::time::Instant::now();
    while began.elapsed() < timeout {
        if tools::frozen_until(m).is_none() {
            return; // another `scribbler thaw` resumed it
        }
        if rx.as_ref().is_some_and(|rx| rx.try_recv().is_ok()) {
            return; // the user pressed Enter
        }
        std::thread::sleep(Duration::from_millis(250));
    }
    eprintln!("freeze: the {} safety timeout passed; resuming {id}", snapshot::say_duration(timeout.as_secs_f64()));
}

/// `freeze ID [--timeout SECONDS] [-- COMMAND ...]`: pause a running printer's whole virtual clock
/// (board and every chip together) so an external tool can attach to Klipper without the emulated
/// chips timing out ("Timer too close", "Lost communication"), then resume it. scribbler installs
/// nothing in the guest and attaches nothing itself - the user attaches their own tool (see
/// docs/klipper-hooking.md). With a `-- COMMAND`, it freezes, runs the command (the tool's attach),
/// then thaws whether the command succeeds or fails. Without one, it holds the freeze until the
/// safety timeout (default 120 s, `--timeout`), the user presses Enter, or another `scribbler thaw
/// ID` resumes it. It always thaws before returning, on success or on error.
pub fn freeze(args: &[String]) -> Result<()> {
    let (head, cmd): (&[String], Option<Vec<String>>) = match args.iter().position(|a| a == "--") {
        Some(i) => (&args[..i], Some(args[i + 1..].to_vec())),
        None => (args, None),
    };
    let (words, opts) = options(&head[1..], &["timeout"])?;
    check(&opts, &["timeout"])?;
    let Some(id) = words.first() else { bail!("freeze ID [--timeout SECONDS] [-- COMMAND ...]") };
    let m = Machine::open(id)?;
    let timeout = seconds(&opts, "timeout")?.unwrap_or(FREEZE_TIMEOUT);

    let paused = tools::freeze(&m, timeout)?;
    eprintln!("frozen: {paused} emulators paused; {id}'s whole virtual clock is stopped");

    // from here, resume on every path (success, error, or the command failing)
    let result = (|| -> Result<Option<i32>> {
        match &cmd {
            Some(cmd) if !cmd.is_empty() => {
                eprintln!("running: {}", cmd.join(" "));
                let status =
                    std::process::Command::new(&cmd[0]).args(&cmd[1..]).status().map_err(|e| anyhow!("running {}: {e}", cmd[0]))?;
                Ok(Some(status.code().unwrap_or(1)))
            }
            _ => {
                eprintln!(
                    "attach your tool now; auto-thaws in {}, or press Enter / run `scribbler thaw {id}` to resume now",
                    snapshot::say_duration(timeout.as_secs_f64())
                );
                hold_frozen(&m, id, timeout);
                Ok(None)
            }
        }
    })();

    // resume unless another `scribbler thaw` already did (the marker is then gone)
    let thawed = if tools::frozen_until(&m).is_some() { tools::thaw(&m) } else { Ok(()) };
    match &thawed {
        Ok(()) => eprintln!("thawed: {id} is running again"),
        Err(e) => eprintln!("scribbler: thaw failed: {e:#} - run `scribbler thaw {id}`"),
    }
    thawed?;
    match result? {
        Some(code) if code != 0 => bail!("the command exited with status {code} ({id} was thawed)"),
        _ => Ok(()),
    }
}

// ---- snapshots

fn taking(opts: &[(String, String)]) -> Result<Taking> {
    Ok(Taking {
        note: opt(opts, "note").map(str::to_string),
        took: seconds(opts, "took")?.map(|d| d.as_secs_f64()),
        speedups: opt(opts, "speedups").map(str::to_string),
    })
}

fn said(meta: &serde_json::Value) {
    println!(
        "snapshot {} of a {} ({}), {}, {}",
        meta["name"].as_str().unwrap_or(""),
        meta["model_name"].as_str().unwrap_or("?"),
        meta["date"].as_str().unwrap_or(""),
        snapshot::human_bytes(meta["bytes"].as_u64().unwrap_or(0)),
        meta["copy"].as_str().unwrap_or("")
    );
}

pub fn snapshot(args: &[String]) -> Result<()> {
    let (words, opts) = options(&args[1..], &["note", "took", "speedups"])?;
    check(&opts, &["note", "took", "speedups"])?;
    let (Some(id), Some(name)) = (words.first(), words.get(1)) else {
        bail!("snapshot ID NAME [--note TEXT] [--took DURATION] [--speedups TEXT]")
    };
    let meta = snapshot::take(&Machine::open(id)?, name, &taking(&opts)?, &|l| eprintln!("{l}"))?;
    said(&meta);
    Ok(())
}

pub fn snapshot_import(args: &[String]) -> Result<()> {
    let (words, opts) = options(&args[1..], &["note", "took", "speedups"])?;
    check(&opts, &["note", "took", "speedups"])?;
    let (Some(dir), Some(name)) = (words.first(), words.get(1)) else {
        bail!("snapshot-import FOLDER NAME [--note TEXT] [--took DURATION] [--speedups TEXT]")
    };
    let meta = snapshot::import(std::path::Path::new(dir), name, &taking(&opts)?, &|l| eprintln!("{l}"))?;
    said(&meta);
    Ok(())
}

pub fn snapshots(args: &[String]) -> Result<()> {
    let all = snapshot::list();
    if args.iter().any(|a| a == "--json") {
        println!("{}", serde_json::to_string_pretty(&all)?);
        return Ok(());
    }
    if all.is_empty() {
        println!("no snapshots yet (scribbler snapshot ID NAME; they are kept in {})", snapshot::root().display());
    }
    for s in &all {
        println!(
            "{:<28} {:<5} {:<14} {}  saves {:<8} {}",
            s["name"].as_str().unwrap_or(""),
            s["kind"].as_str().unwrap_or(""),
            s["model_name"].as_str().unwrap_or("?"),
            s["date"].as_str().unwrap_or(""),
            s["took"].as_str().unwrap_or("?"),
            s["note"].as_str().unwrap_or("")
        );
    }
    Ok(())
}

pub fn snapshot_delete(args: &[String]) -> Result<()> {
    let Some(name) = args.get(1) else { bail!("snapshot-delete NAME") };
    snapshot::delete(name)
}

pub fn restore(args: &[String]) -> Result<()> {
    let (words, opts) = options(&args[1..], &[])?;
    check(&opts, &["yes"])?;
    let (Some(id), Some(name)) = (words.first(), words.get(1)) else { bail!("restore ID SNAPSHOT --yes") };
    let m = Machine::open(id)?;
    if opt(&opts, "yes").is_none() {
        bail!("this replaces the printer's storage, flash and settings with the snapshot's; add --yes");
    }
    snapshot::restore(&m, name, &|l| println!("{l}"))?;
    println!("{} now matches the snapshot {name}", m.id);
    Ok(())
}

/// `create NAME from=SNAPSHOT [key=value ...]`: the key=values are settings (as `set`).
pub fn create_from(args: &[String], settings: impl Fn(&[String]) -> serde_json::Value) -> Result<()> {
    let Some(name) = args.get(1) else { bail!("create NAME from=SNAPSHOT [setting=value ...]") };
    let from = args[2..].iter().find_map(|a| a.strip_prefix("from=")).unwrap_or("");
    let rest: Vec<String> = args[2..].iter().filter(|a| !a.starts_with("from=")).cloned().collect();
    if let Some(w) = rest.iter().find(|a| !a.contains('=')) {
        bail!("{w}: a printer made from a snapshot is of the snapshot's model; only settings (key=value) may follow");
    }
    let id = snapshot::create_from(name, from, &settings(&rest), &|l| println!("{l}"))?;
    println!("made: {id}");
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn option_words() {
        let a: Vec<String> = ["k1c", "print-done", "--timeout", "90", "--quiet", "--grace=5"].iter().map(|s| s.to_string()).collect();
        let (w, o) = options(&a, &["timeout", "grace"]).unwrap();
        assert_eq!(w, ["k1c", "print-done"]);
        assert_eq!(opt(&o, "timeout"), Some("90"));
        assert_eq!(opt(&o, "grace"), Some("5"));
        assert_eq!(opt(&o, "quiet"), Some(""));
        assert_eq!(seconds(&o, "timeout").unwrap(), Some(Duration::from_secs(90)));
        assert!(options(&["--timeout".to_string()], &["timeout"]).is_err());
        assert!(check(&o, &["timeout"]).is_err());
    }
}
