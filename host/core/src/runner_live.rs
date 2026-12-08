//! A chip's emulator started - at the printer's start, and anew while it runs (a chip switched
//! between emulated and simulated: `liveswap`). Part of runner.rs (`mod live`).
use super::*;

/// What every chip's emulator of a run is started with.
pub(super) struct Starting<'a> {
    pub m: &'a Machine,
    pub desc: &'a Value,
    pub fw: &'a Path,
    pub run: &'a Path,
    pub slow: &'a [(&'static str, String)],
}

/// The chip's emulator started as the printer's settings say (the hardware file's run modes,
/// `hw::netlist::run::settings`), until it answers: (it, whether the chip is simulated).
/// `rejoin`: the printer runs already - the shared World is kept as it is, not set as at a start
/// (qemu/hw/arm/chip_rejoin.c.inc), and the chip's earlier messages stay in its .err file.
pub(super) fn start_chip(s: &Starting, c: &Chip, ends: &mut Endpoints, rejoin: bool) -> Result<(Child, bool)> {
    let (m, desc, fw, run) = (s.m, s.desc, s.fw, s.run);
    let board = m.board()?;
    let kernel = match &c.stand_in_as {
        // the boot loader says the file's name: the stand-in under a name of the chip's own
        Some(name) => {
            std::fs::copy(fw.join(&c.firmware), run.join(name)).with_context(|| format!("the stand-in firmware of chip \"{}\"", c.name))?;
            run.join(name)
        }
        None => fw.join(&c.firmware),
    };
    let flash = chip_flash(&board, &m.dir, c);
    let kernel = flash.as_ref().filter(|f| f.file.is_file()).map(|f| f.file.clone()).unwrap_or(kernel);
    let mut cmd = emulator("qemu-system-arm", run)?;
    // an attached chip whose attachment says how it runs (probes.rs: an Eddy's kind=): that, whatever the chips setting
    // (a printer that runs from its hardware file: how each chip runs is the file's to say - `hw::netlist::run`)
    let mut settings = crate::hw::netlist::run::settings(m);
    if let Some(kind) = desc["mcus"]
        .as_array()
        .into_iter()
        .flatten()
        .find(|d| d["name"] == c.name.as_str() && d["attached"].is_string())
        .and_then(|d| d["kind"].as_str())
    {
        settings[format!("chip.{}", c.name)] =
            serde_json::json!(if kind == crate::simchips::SIMULATED { crate::simchips::SIMULATED } else { crate::simchips::EMULATED });
    }
    let simulated = crate::simchips::simulated(&settings, &c.name);
    // simulated with the dictionary of a file chosen for it (`simdict`): its copy is what the emulator reads for
    // the dictionary; the chip's flash file stays its boot loader's to write, as before
    let kernel = match crate::simchips::dict_of(&settings, &c.name) {
        Some(rel) => match crate::simdict::file_of(&m.dir, rel).filter(|f| f.is_file()) {
            Some(f) => f,
            None => bail!(
                "chip \"{}\" is to be {}, and that file's copy ({rel}) is not in the printer's folder: choose the file again \
                           (dict=FILE), or set the chip emulated",
                c.name,
                crate::simdict::said(rel)
            ),
        },
        None => kernel,
    };
    let mut args = chip_args_with(&board, &settings, c, &kernel, ends, flash.as_ref());
    if rejoin {
        if let Some(a) = args.iter_mut().find(|a| a.to_string_lossy().starts_with("printer-boards,")) {
            a.push(",rejoin=on");
        }
    }
    let err = run.join(format!("{}.err", c.name));
    let err = if rejoin { std::fs::OpenOptions::new().create(true).append(true).open(&err)? } else { File::create(&err)? };
    cmd.args(args)
        .args(crate::attach::chip_args(m, &c.name, ends))
        .envs(s.slow.iter().map(|(k, v)| (*k, v.as_str())))
        .env("SCRIBBLER_CLOCK_FILE", run.join("clock"))
        .stdout(Stdio::null())
        .stderr(err);
    ends.save()?;
    let mut child = cmd.spawn().with_context(|| format!("starting the emulator of chip \"{}\"", c.name))?;
    let mut up = || -> Result<()> {
        if c.n == 0 && !rejoin {
            wait_for("the mainboard's chip", 30, &mut child, || {
                std::fs::metadata(run.join("world")).map(|md| md.len() > 0).unwrap_or(false)
            })?;
        }
        let qmp = ends.get(&format!("{}-qmp", c.name));
        wait_for(&format!("chip \"{}\"", c.name), 30, &mut child, || Qmp::connect(&qmp, Duration::from_secs(1)).is_ok())
    };
    if let Err(e) = up() {
        let _ = child.kill();
        let _ = child.wait();
        return Err(e);
    }
    Ok((child, simulated))
}

fn kind(simulated: bool) -> &'static str {
    if simulated {
        crate::simchips::SIMULATED
    } else {
        crate::simchips::EMULATED
    }
}

/// The chips `asked` (the description's names) stopped and started anew as their settings say
/// now, one after the other, on the same lines (the taps keep the board's side of a serial line:
/// `tap`). `children[i]` is `chips[i]`'s emulator; `simulated` the names of the simulated chips.
pub(super) fn switch(
    s: &Starting,
    chips: &[Chip],
    asked: &[String],
    ends: &mut Endpoints,
    children: &mut [Child],
    simulated: &mut Vec<String>,
) -> Result<Vec<String>> {
    // the settings as they are now (the change was written just before the ask)
    let now = Machine::open(&s.m.id)?;
    let s = Starting { m: &now, ..*s };
    let mut lines = Vec::new();
    for name in asked {
        let Some(i) = chips.iter().position(|c| &c.name == name) else {
            bail!("this run has no chip \"{name}\"");
        };
        let c = &chips[i];
        let was = simulated.contains(name);
        // the old one goes: asked to quit, made to after a few seconds
        let q = ends.get(&format!("{}-qmp", c.name));
        let _ = crate::qmp::ask(&q, "quit", serde_json::json!({}));
        let since = Instant::now();
        while children[i].try_wait()?.is_none() {
            if since.elapsed() > Duration::from_secs(5) {
                let _ = children[i].kill();
                let _ = children[i].wait();
                break;
            }
            std::thread::sleep(Duration::from_millis(50));
        }
        let (child, sim) = start_chip(&s, c, ends, true)
            .with_context(|| format!("chip \"{name}\" was stopped and could not be started again as {}", kind(!was)))?;
        children[i] = child;
        simulated.retain(|n| n != name);
        if sim {
            simulated.push(name.clone());
        }
        lines.push(if sim == was {
            format!("chip \"{name}\": started again as {} (it was {} already)", kind(sim), kind(was))
        } else {
            format!("chip \"{name}\": {} now (it was {})", kind(sim), kind(was))
        });
    }
    Ok(lines)
}

/// A serial line between the board (`pad`, accepted by the tap) and a chip's emulator, until the
/// board's side goes: bytes each way, each written down (`out`, as `tap` does). When the chip's
/// emulator goes (stopped to be started anew) the board's side stays - a UART has wires, not a
/// connection - and the line is taken up with the new one as soon as it answers; what the board
/// sends meanwhile reaches no chip, as on a board whose chip is held in reset.
pub(super) fn line(pad: Box<dyn Stream>, chip: &Endpoint, out: &std::sync::mpsc::Sender<String>, t0: Instant) {
    use std::sync::atomic::AtomicBool;
    use std::sync::{Arc, Mutex};
    let Ok(pad_w) = pad.try_clone_box() else { return };
    // the first time as before: the board's bytes wait until the chip's emulator is connected
    let first = loop {
        match chip.connect() {
            Ok(s) => break s,
            Err(_) => std::thread::sleep(Duration::from_millis(200)),
        }
    };
    let Ok(w) = first.try_clone_box() else { return };
    let to_chip: Arc<Mutex<Option<Box<dyn Stream>>>> = Arc::new(Mutex::new(Some(w)));
    let gone = Arc::new(AtomicBool::new(false));
    let from_chip = {
        let (to_chip, gone, out, chip) = (to_chip.clone(), gone.clone(), out.clone(), chip.clone());
        std::thread::spawn(move || {
            let mut pad_w = pad_w;
            let mut buf = [0u8; 4096];
            let mut first = Some(first);
            while !gone.load(Ordering::SeqCst) {
                let mut mcu = match first.take() {
                    Some(m) => m,
                    None => {
                        let Ok(mcu) = chip.connect() else {
                            std::thread::sleep(Duration::from_millis(200));
                            continue;
                        };
                        let Ok(w) = mcu.try_clone_box() else { continue };
                        *to_chip.lock().unwrap() = Some(w);
                        mcu
                    }
                };
                // (the board's side went while this one was being connected: `gone` is set before the board's side takes the chip's away)
                if gone.load(Ordering::SeqCst) {
                    mcu.shutdown();
                    break;
                }
                loop {
                    let n = match mcu.read(&mut buf) {
                        Ok(0) | Err(_) => break,
                        Ok(n) => n,
                    };
                    if pad_w.write_all(&buf[..n]).is_err() {
                        gone.store(true, Ordering::SeqCst);
                        break;
                    }
                    let _ = out.send(format!("{:.6} < {}\n", t0.elapsed().as_secs_f64(), crate::proto::hex(&buf[..n])));
                }
                if let Some(w) = to_chip.lock().unwrap().take() {
                    w.shutdown();
                }
                mcu.shutdown();
            }
            pad_w.shutdown();
        })
    };
    let mut pad = pad;
    let mut buf = [0u8; 4096];
    loop {
        let n = match pad.read(&mut buf) {
            Ok(0) | Err(_) => break,
            Ok(n) => n,
        };
        if let Some(w) = to_chip.lock().unwrap().as_mut() {
            let _ = w.write_all(&buf[..n]);
        }
        let _ = out.send(format!("{:.6} > {}\n", t0.elapsed().as_secs_f64(), crate::proto::hex(&buf[..n])));
    }
    gone.store(true, Ordering::SeqCst);
    if let Some(w) = to_chip.lock().unwrap().take() {
        w.shutdown();
    }
    pad.shutdown();
    let _ = from_chip.join();
}

#[cfg(all(test, unix))]
mod tests {
    use super::*;

    #[test]
    fn a_serial_line_outlives_its_chips_emulator() {
        let dir = std::env::temp_dir().join(format!("liveswap-line-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let (pad_end, chip_end) = (Endpoint::Unix(dir.join("pad.sock")), Endpoint::Unix(dir.join("chip.sock")));
        let chip = chip_end.listen().unwrap();
        tap(pad_end.clone(), chip_end.clone(), dir.join("tap.log"), true).unwrap();
        let mut board = pad_end.connect().unwrap();
        board.set_timeout(Some(Duration::from_secs(10))).unwrap();
        let mut first = chip.accept().unwrap();
        first.set_timeout(Some(Duration::from_secs(10))).unwrap();
        let mut buf = [0u8; 3];
        board.write_all(b"one").unwrap();
        first.read_exact(&mut buf).unwrap();
        assert_eq!(&buf, b"one");
        first.write_all(b"ok1").unwrap();
        board.read_exact(&mut buf).unwrap();
        assert_eq!(&buf, b"ok1");
        // the chip's emulator goes; a new one comes up on the same socket, and the board's side was never closed
        drop(first);
        drop(chip);
        let chip = chip_end.listen().unwrap();
        let mut second = chip.accept().unwrap();
        second.set_timeout(Some(Duration::from_secs(10))).unwrap();
        second.write_all(b"ok2").unwrap();
        board.read_exact(&mut buf).unwrap();
        assert_eq!(&buf, b"ok2");
        board.write_all(b"two").unwrap();
        second.read_exact(&mut buf).unwrap();
        assert_eq!(&buf, b"two");
        let _ = std::fs::remove_dir_all(&dir);
    }
}
