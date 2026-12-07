//! A printer's run (`scribbler run ID`) is started so that it outlives the program that started
//! it - the launcher, `scribbler start`, a window - however that program ends, and so that it is
//! not ended along with that program by anything that ends a group of processes:
//!
//! - **Linux under systemd:** in a scope of its own (`systemd-run --user --scope`). A program
//!   started from the desktop's menu runs in a unit of its own (KDE: `app-scribbler@….service`,
//!   KillMode=control-group): stopping or restarting that unit, a service of the user's included,
//!   sends SIGTERM to every process in its cgroup - the printers' runs and emulators were there.
//!   In a scope of their own they are not; they still end at the user manager's end (host
//!   shutdown, a logout without lingering), with SIGTERM, which the run takes as "switch off".
//!   Where there is no systemd user manager (or `SCRIBBLER_NO_SCOPE` is set), started as below.
//! - **Unix:** a process group of its own (nothing sent to the starting program's group, a
//!   terminal's Ctrl+C or hang-up included, reaches it); no parent-death signal is asked for.
//! - **Windows:** no console window, a process group of its own (a console's Ctrl+C / close is
//!   not sent to it), and out of the job the starting program may be in (a job that kills its
//!   processes when it is closed would take the printer with it), where that job lets it out.
//!
//! What is left to tie a run to the program that started it is the run's standard input, when
//! that program asks for it (`Machine::start_tied`, runner::tied).

use std::path::Path;
use std::process::{Child, Command};

/// The command that runs `program args…` detached as above; set up its standard streams, its
/// environment and folder on it, then start it with `spawn`. `what` names it to the user
/// (systemd's list of units: "scribbler printer k1c").
pub fn command(program: &Path, args: &[&str], what: &str) -> Command {
    // (systemd-run reads "$" in a command as its own: a run with one in its words is started without a scope)
    #[cfg(target_os = "linux")]
    if scopes() && !program.to_string_lossy().contains('$') && !args.iter().any(|a| a.contains('$')) {
        let mut c = Command::new("systemd-run");
        c.args(scope_args(what, &unique()));
        c.arg(program).args(args);
        set_group(&mut c);
        return c;
    }
    let _ = what;
    let mut c = Command::new(program);
    c.args(args);
    set_group(&mut c);
    c
}

/// systemd-run's words before the program: a scope that is forgotten once it has ended.
pub fn scope_args(what: &str, unique: &str) -> Vec<String> {
    let name: String = what.chars().map(|c| if c.is_ascii_alphanumeric() || c == '-' || c == '_' { c } else { '-' }).collect();
    vec![
        "--user".into(),
        "--scope".into(),
        "--quiet".into(),
        "--collect".into(),
        format!("--unit={name}-{unique}"),
        format!("--description={what}"),
        "--".into(),
    ]
}

/// Starts it. Windows: out of the caller's job where the job allows it, else in it.
pub fn spawn(cmd: &mut Command) -> std::io::Result<Child> {
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        cmd.creation_flags(WINDOWS_FLAGS | CREATE_BREAKAWAY_FROM_JOB);
        if let Ok(c) = cmd.spawn() {
            return Ok(c);
        }
        // (a job that does not let its processes out: the start fails with "access denied")
        cmd.creation_flags(WINDOWS_FLAGS);
    }
    cmd.spawn()
}

#[cfg(windows)]
const WINDOWS_FLAGS: u32 = 0x0800_0000 | 0x0000_0200; // CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP
#[cfg(windows)]
const CREATE_BREAKAWAY_FROM_JOB: u32 = 0x0100_0000;

fn set_group(c: &mut Command) {
    #[cfg(unix)]
    {
        use std::os::unix::process::CommandExt;
        c.process_group(0);
    }
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        c.creation_flags(WINDOWS_FLAGS);
    }
    let _ = c;
}

/// A part of the scope's name no other start has: this process and the time.
fn unique() -> String {
    let t = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default();
    format!("{}-{}{:03}", std::process::id(), t.as_secs(), t.subsec_millis())
}

/// Whether runs are started in scopes of their own: asked once of systemd (a scope made and
/// ended at once), at most 5 seconds.
#[cfg(target_os = "linux")]
pub fn scopes() -> bool {
    static OK: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *OK.get_or_init(|| {
        if std::env::var_os("SCRIBBLER_NO_SCOPE").is_some() || !Path::new("/run/systemd/system").is_dir() {
            return false;
        }
        let mut c = Command::new("systemd-run");
        c.args(scope_args("scribbler-probe", &unique())).arg("true");
        c.stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
        let Ok(mut child) = c.spawn() else { return false };
        let until = std::time::Instant::now() + std::time::Duration::from_secs(5);
        loop {
            match child.try_wait() {
                Ok(Some(st)) => return st.success(),
                Ok(None) if std::time::Instant::now() < until => std::thread::sleep(std::time::Duration::from_millis(20)),
                _ => {
                    let _ = child.kill();
                    let _ = child.wait();
                    return false;
                }
            }
        }
    })
}

#[cfg(not(target_os = "linux"))]
pub fn scopes() -> bool {
    false
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn scope_names_are_units_names() {
        let a = scope_args("scribbler printer k1c-test.2", "12-345");
        assert_eq!(a[4], "--unit=scribbler-printer-k1c-test-2-12-345");
        assert_eq!(a[5], "--description=scribbler printer k1c-test.2");
        assert_eq!(a.last().map(String::as_str), Some("--"));
        assert!(a.contains(&"--scope".to_string()) && a.contains(&"--user".to_string()) && a.contains(&"--collect".to_string()));
    }

    /// The cgroup a process is in (Linux): the line of the unified hierarchy.
    #[cfg(target_os = "linux")]
    fn cgroup(pid: u32) -> String {
        std::fs::read_to_string(format!("/proc/{pid}/cgroup"))
            .unwrap_or_default()
            .lines()
            .find(|l| l.starts_with("0::"))
            .unwrap_or("")
            .to_string()
    }

    /// A program started this way is in a scope of its own, not in this test's cgroup, and is
    /// still this program's child (its standard input a pipe of ours, its process id the
    /// program's): what a stop or restart of the starting program's unit cannot reach.
    #[cfg(target_os = "linux")]
    #[test]
    fn a_run_is_out_of_the_starting_programs_cgroup() {
        if !scopes() {
            eprintln!("no systemd user manager here: nothing to see");
            return;
        }
        let mut c = command(Path::new("/bin/cat"), &[], "scribbler test detach");
        c.stdin(std::process::Stdio::piped()).stdout(std::process::Stdio::piped());
        let mut child = spawn(&mut c).unwrap();
        // (systemd-run has made the scope and become cat once its cgroup is that scope)
        let until = std::time::Instant::now() + std::time::Duration::from_secs(10);
        let mut theirs = cgroup(child.id());
        while !theirs.contains("/scribbler-test-detach-") && std::time::Instant::now() < until {
            std::thread::sleep(std::time::Duration::from_millis(20));
            theirs = cgroup(child.id());
        }
        let ours = cgroup(std::process::id());
        assert!(theirs.contains("/scribbler-test-detach-"), "{theirs}");
        assert_ne!(theirs, ours);
        use std::io::Write;
        child.stdin.take().unwrap().write_all(b"k\n").unwrap();
        let out = child.wait_with_output().unwrap();
        assert!(out.status.success());
        assert_eq!(String::from_utf8_lossy(&out.stdout).trim(), "k");
    }

    /// Unix: a process group of its own, so that a signal to the starter's group passes it by.
    #[cfg(target_os = "linux")]
    #[test]
    fn a_run_has_a_process_group_of_its_own() {
        // (cat's own /proc/self/stat: "PID (cat) STATE PPID PGRP ...")
        let mut c = command(Path::new("/bin/cat"), &["/proc/self/stat"], "scribbler test group");
        c.stdout(std::process::Stdio::piped());
        let child = spawn(&mut c).unwrap();
        let pid = child.id();
        let out = child.wait_with_output().unwrap();
        let stat = String::from_utf8_lossy(&out.stdout).to_string();
        let after = stat.rsplit_once(") ").map(|(_, r)| r).unwrap_or("");
        let pgid: u32 = after.split_whitespace().nth(2).unwrap().parse().unwrap();
        // (its own group, which it leads; with systemd-run before it, the same process)
        assert_eq!(pgid, pid);
        assert_ne!(pgid, unsafe { libc::getpgrp() } as u32);
    }
}
