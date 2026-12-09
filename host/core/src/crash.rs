//! A controller chip that crashed, made visible: found while the printer runs, explained, and
//! written down - without changing what the chip does. The chip stays locked up or keeps
//! resetting exactly as a real one would; nothing here resets, re-flashes or restarts it.
//!
//! - `Watch` (ticked by the run, runner.rs, beside `flashhist::Watch`): once a second each chip
//!   that runs its program in an emulator of its own is asked its `chip-ctl` (and, on an RP2040,
//!   its `chip-fault`). A lockup (`dead=`), or 3 or more resets of the chip's or the board's
//!   making within 20 s of chip time (a loop), is diagnosed (`diagnose`, pure) from the
//!   emulator's snapshot (`chip-fault`, crashvis FORMAT.md), the program file and the chip's
//!   flash history, and written: the run's `chip-crash.json` (what the window, the list and the
//!   CLI read: no more questions to the emulators), a crash report in the printer's folder
//!   (`crash-reports/<UTC>_<chip>.txt`, `report_text`, the last 20 kept), and a line in the
//!   run's log.
//! - `annotation`: a line of Klipper's that a crash explains ("Lost communication with MCU
//!   'mcu'") and the words that go under it, wherever scribbler shows Klipper's lines. Klipper's
//!   own files are never changed.
//!
//! An emulator built before the snapshot (no `chip-fault`, chip-ctl without `fault=`): the
//! lockup's PC alone, with the program file, and the words say what was not reported.

use anyhow::Result;
use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use crate::machine::Machine;
use crate::qmp::Endpoint;

/// The run's record of its crashed chips, in the run's folder.
pub const FILE: &str = "chip-crash.json";
/// The alerts the user dismissed in this run (`dismiss`), beside it: the keys (`alert_key`) of their records.
pub const DISMISSED: &str = "chip-crash-dismissed.json";
/// The crash reports, in the printer's folder.
pub const REPORTS: &str = "crash-reports";
/// How many crash reports a printer keeps.
pub const KEEP: usize = 20;
/// A reset loop: this many resets not asked from here ...
pub const LOOP_RESETS: usize = 3;
/// ... within this much of the chip's time.
pub const LOOP_MS: u64 = 20_000;
const OLD_EMULATOR: &str = "not reported by this emulator build";

// ---- the emulator's words

/// chip-ctl's line, the parts read here.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Ctl {
    pub dead: bool,
    pub pc: Option<u32>,
    pub fault: bool,
    pub reset_why: Option<String>,
    pub resets_20s: Option<u64>,
    pub resets: Option<u64>,
    /// in its boot loader (`loader=` other than none): being flashed, or waiting for a flasher
    pub in_loader: bool,
}

fn word<'a>(said: &'a str, key: &str) -> Option<&'a str> {
    said.split_whitespace().find_map(|w| w.strip_prefix(key).and_then(|r| r.strip_prefix('=')))
}

fn hex(s: &str) -> Option<u32> {
    let s = s.trim();
    s.strip_prefix("0x").or(s.strip_prefix("0X")).map_or_else(|| s.parse().ok(), |h| u32::from_str_radix(h, 16).ok())
}

impl Ctl {
    pub fn parse(said: &str) -> Ctl {
        Ctl {
            dead: word(said, "dead").is_some(),
            pc: word(said, "pc").and_then(hex),
            fault: word(said, "fault") == Some("1"),
            reset_why: word(said, "reset_why").map(str::to_string),
            resets_20s: word(said, "resets_20s").and_then(|v| v.parse().ok()),
            resets: word(said, "resets").and_then(|v| v.parse().ok()),
            in_loader: word(said, "loader").is_some_and(|v| v != "none"),
        }
    }
}

/// The 8 words an exception entry stacks.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Frame {
    pub r0: u32,
    pub r1: u32,
    pub r2: u32,
    pub r3: u32,
    pub r12: u32,
    pub lr: u32,
    pub pc: u32,
    pub xpsr: u32,
}

/// The processor's state when it locked up: the emulator's snapshot (`chip-fault`'s `lockup`),
/// or only the PC (an older emulator build: `from_emulator` false).
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Lockup {
    pub from_emulator: bool,
    pub chip_ms: Option<u64>,
    pub kind: Option<u32>,
    pub exc: Option<u32>,
    /// kind 1: the exception it was taking when the fault came
    pub taking: Option<u32>,
    pub cause: Option<String>,
    pub pc: Option<u32>,
    pub sp: Option<u32>,
    pub lr: Option<u32>,
    pub xpsr: Option<u32>,
    pub active: Option<u32>,
    pub vtor: Option<u32>,
    pub cfsr: Option<u32>,
    pub hfsr: Option<u32>,
    pub mmfar: Option<u32>,
    pub bfar: Option<u32>,
    pub shcsr: Option<u32>,
    pub frame: Option<Frame>,
    pub pc_half: Option<u32>,
    pub vec_sp: Option<u32>,
    pub vec_reset: Option<u32>,
    pub vec_hardfault: Option<u32>,
    pub vec_active: Option<u32>,
}

fn n32(v: &Value) -> Option<u32> {
    v.as_u64().and_then(|n| u32::try_from(n).ok())
}

impl Lockup {
    /// From `chip-fault`'s `lockup` object.
    pub fn from_fault(l: &Value) -> Option<Lockup> {
        if !l.is_object() {
            return None;
        }
        let f = &l["frame"];
        let frame = f.is_object().then(|| Frame {
            r0: n32(&f["r0"]).unwrap_or(0),
            r1: n32(&f["r1"]).unwrap_or(0),
            r2: n32(&f["r2"]).unwrap_or(0),
            r3: n32(&f["r3"]).unwrap_or(0),
            r12: n32(&f["r12"]).unwrap_or(0),
            lr: n32(&f["lr"]).unwrap_or(0),
            pc: n32(&f["pc"]).unwrap_or(0),
            xpsr: n32(&f["xpsr"]).unwrap_or(0),
        });
        Some(Lockup {
            from_emulator: true,
            chip_ms: l["chip_ms"].as_u64(),
            kind: n32(&l["kind"]),
            exc: n32(&l["exc"]),
            taking: n32(&l["taking"]),
            cause: l["cause"].as_str().map(str::to_string),
            pc: n32(&l["pc"]),
            sp: n32(&l["sp"]),
            lr: n32(&l["lr"]),
            xpsr: n32(&l["xpsr"]),
            active: n32(&l["active"]),
            vtor: n32(&l["vtor"]),
            cfsr: n32(&l["cfsr"]),
            hfsr: n32(&l["hfsr"]),
            mmfar: n32(&l["mmfar"]),
            bfar: n32(&l["bfar"]),
            shcsr: n32(&l["shcsr"]),
            frame,
            pc_half: n32(&l["pc_half"]),
            vec_sp: n32(&l["vec_sp"]),
            vec_reset: n32(&l["vec_reset"]),
            vec_hardfault: n32(&l["vec_hardfault"]),
            vec_active: n32(&l["vec_active"]),
        })
    }

    /// From chip-ctl's `pc=` alone.
    pub fn from_pc(pc: Option<u32>) -> Lockup {
        Lockup { pc, ..Lockup::default() }
    }

    fn cfsr_has(&self, bit: u32) -> bool {
        self.cfsr.is_some_and(|c| c & bit != 0)
    }
}

// ---- the registers in words

const CFSR_BITS: [(u32, &str, &str); 20] = [
    (0, "IACCVIOL", "an instruction fetched from a place that may not run"),
    (1, "DACCVIOL", "a data access to a place it may not touch"),
    (3, "MUNSTKERR", "unstacking on an exception's return failed"),
    (4, "MSTKERR", "pushing onto the stack failed"),
    (5, "MLSPERR", "stacking the FP registers failed"),
    (7, "MMARVALID", "MMFAR holds the address"),
    (8, "IBUSERR", "an instruction fetch failed on the bus"),
    (9, "PRECISERR", "a data access failed on the bus (BFAR has the address)"),
    (10, "IMPRECISERR", "a data access failed on the bus (the address is unknown)"),
    (11, "UNSTKERR", "unstacking on an exception's return failed on the bus"),
    (12, "STKERR", "pushing onto the stack failed on the bus"),
    (13, "LSPERR", "stacking the FP registers failed on the bus"),
    (15, "BFARVALID", "BFAR holds the address"),
    (16, "UNDEFINSTR", "an undefined instruction"),
    (17, "INVSTATE", "a jump to an address without the Thumb bit (a bad address)"),
    (18, "INVPC", "a bad exception return"),
    (19, "NOCP", "a coprocessor instruction with no coprocessor"),
    (20, "STKOF", "the stack ran past its limit"),
    (24, "UNALIGNED", "an unaligned access"),
    (25, "DIVBYZERO", "a division by zero"),
];
const HFSR_BITS: [(u32, &str, &str); 3] = [
    (1, "VECTTBL", "a vector could not be read"),
    (30, "FORCED", "a configurable fault escalated to HardFault"),
    (31, "DEBUGEVT", "a debug event"),
];

fn bits(v: Option<u32>, table: &[(u32, &'static str, &'static str)]) -> Vec<(&'static str, &'static str)> {
    let v = v.unwrap_or(0);
    table.iter().filter(|(b, _, _)| v & (1 << b) != 0).map(|(_, n, w)| (*n, *w)).collect()
}

fn cause_words(name: &str) -> &'static str {
    CFSR_BITS.iter().find(|(_, n, _)| *n == name).map(|(_, _, w)| *w).unwrap_or(match name {
        "BKPT" => "a breakpoint instruction",
        "SVC" => "a supervisor call",
        _ => "a fault",
    })
}

/// An exception's name by its number.
pub fn exception(n: u32) -> String {
    match n {
        0 => "thread mode".into(),
        1 => "Reset".into(),
        2 => "NMI".into(),
        3 => "HardFault".into(),
        4 => "MemManage".into(),
        5 => "BusFault".into(),
        6 => "UsageFault".into(),
        7 => "SecureFault".into(),
        11 => "SVCall".into(),
        12 => "DebugMonitor".into(),
        14 => "PendSV".into(),
        15 => "SysTick".into(),
        n if n >= 16 => format!("IRQ {}", n - 16),
        n => format!("exception {n}"),
    }
}

fn h(v: u32) -> String {
    format!("0x{v:08x}")
}

fn oh(v: Option<u32>) -> Value {
    v.map(|v| json!(h(v))).unwrap_or(Value::Null)
}

/// A number with thin groups of three: 16 384.
pub fn grouped(n: u64) -> String {
    let s = n.to_string();
    let mut out = String::new();
    for (i, c) in s.chars().enumerate() {
        if i > 0 && (s.len() - i).is_multiple_of(3) {
            out.push(' ');
        }
        out.push(c);
    }
    out
}

fn kind_words(kind: Option<u32>) -> (&'static str, &'static str) {
    match kind {
        Some(1) => ("taking-exception", "a fault while taking an exception"),
        Some(2) => ("in-handler", "a fault inside the HardFault or NMI handler"),
        Some(3) => ("fp-stacking", "a fault while stacking the FP registers"),
        _ => ("unknown", OLD_EMULATOR),
    }
}

// ---- the program

/// The program the chip runs, placed where it is in the chip's flash.
#[derive(Clone, Debug, Default)]
pub struct Program {
    /// relative to the printer's folder, "/" separators
    pub file: String,
    pub data: Vec<u8>,
    pub base: u32,
    pub partial: bool,
    pub sha256: String,
}

fn sha256(data: &[u8]) -> String {
    use sha2::{Digest, Sha256};
    Sha256::digest(data).iter().map(|b| format!("{b:02x}")).collect()
}

/// Flash address ranges the chips here have (where code can be): STM32/GD32/N32/AT32's at
/// 0x08000000, the RP2040's XIP at 0x10000000.
fn in_flash_space(a: u32) -> bool {
    (0x0800_0000..0x0c00_0000).contains(&a) || (0x1000_0000..0x1100_0000).contains(&a) || a < 0x0010_0000
}

impl Program {
    pub fn new(file: &str, data: Vec<u8>, base: u32, partial: bool) -> Program {
        let sha256 = sha256(&data);
        Program { file: file.to_string(), data, base, partial, sha256 }
    }

    pub fn written(&self) -> usize {
        crate::flashhist::written_len(&self.data)
    }

    fn word(&self, a: u32) -> Option<u32> {
        let o = a.checked_sub(self.base)? as usize;
        self.data.get(o..o + 4).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }

    /// The vector table's word `i` (0 the initial SP, 1 reset, 3 HardFault ...), as the file has it.
    fn vector(&self, i: u32) -> Option<u32> {
        self.word(self.base + 4 * i)
    }

    /// Erased flash at `a`: in the program's flash, past what the file has written, or 0xFFFF there.
    pub fn erased(&self, a: u32) -> bool {
        let a = a & !1;
        let Some(o) = a.checked_sub(self.base) else { return false };
        if !in_flash_space(a) || o >= 0x0400_0000 {
            return false;
        }
        let o = o as usize;
        o >= self.written() || self.data.get(o..o + 2).is_some_and(|b| b == [0xff, 0xff])
    }

    /// Bytes into the program.
    fn offset(&self, a: u32) -> Option<u64> {
        (a & !1).checked_sub(self.base).map(u64::from)
    }

    fn whole_flash_erased(&self) -> bool {
        self.written() == 0
    }

    /// The handlers of its vector table (index, address) that point into erased flash: of the
    /// first 16 and the interrupts' up to where the written part ends.
    pub fn vectors_erased(&self) -> Vec<(u32, u32)> {
        let n = (self.written() / 4).clamp(16, 256) as u32;
        (1..n)
            .filter_map(|i| self.vector(i).map(|v| (i, v)))
            .filter(|&(_, v)| v != 0 && v & 1 == 1 && (v == 0xffff_ffff || self.erased(v)))
            .collect()
    }
}

/// Where a program file's first byte is in the chip's flash, when the emulator did not say
/// (VTOR): the highest 1 KiB step below its handlers that leaves room for its vector table.
pub fn guess_base(data: &[u8], family: &str) -> u32 {
    let flash = if family.starts_with("rp2040") { 0x1000_0000 } else { 0x0800_0000 };
    let words: Vec<u32> = data.chunks_exact(4).take(64).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]])).collect();
    let handlers: Vec<u32> =
        words.iter().skip(1).copied().filter(|&v| v & 1 == 1 && v != 0xffff_ffff && v >= flash && v < flash + 0x0100_0000).collect();
    let Some(&low) = handlers.iter().min() else { return flash };
    let room = (low & !1).saturating_sub(0x40);
    if room < flash {
        return flash;
    }
    flash + ((room - flash) & !0x3ff).min(0x0001_0000)
}

// ---- the diagnosis

/// A program the file may be the beginning of: a history entry's or the firmware package's.
#[derive(Clone, Debug, Default)]
pub struct Known {
    /// its entry in the chip's flash history (1-based); None: the package's file, not in the history
    pub entry: Option<usize>,
    pub stamp: Option<String>,
    pub date: Option<String>,
    pub version: Option<String>,
    pub how: Option<String>,
    pub sha256: String,
    pub data: Vec<u8>,
    /// "history" or "package"
    pub from: &'static str,
}

/// What the file was meant to be.
#[derive(Clone, Debug, PartialEq)]
pub struct Expected {
    /// index into the `known` given
    pub index: usize,
    /// the file is its beginning (the rest erased)
    pub prefix: bool,
}

/// The program the file is the beginning of (the newest such), else the newest whole one of the
/// history that is not the file itself.
pub fn expected(p: &Program, known: &[Known]) -> Option<Expected> {
    if let Some(i) = known.iter().enumerate().rev().find(|(_, k)| crate::flashhist::strict_prefix(&p.data, &k.data)).map(|(i, _)| i) {
        return Some(Expected { index: i, prefix: true });
    }
    known
        .iter()
        .enumerate()
        .rev()
        .find(|(_, k)| k.from == "history" && k.sha256 != p.sha256)
        .map(|(i, _)| Expected { index: i, prefix: false })
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Diagnosis {
    /// partial-program | empty-flash | fault-in-handler | unknown
    pub diagnosis: &'static str,
    pub evidence: Vec<&'static str>,
    /// the handler whose first instruction is erased (exception number)
    pub handler: Option<u32>,
    /// an erased address it ran into, not a handler's start
    pub jump_to: Option<u32>,
    /// a call through a word of erased flash (the stacked PC 0xfffffffe)
    pub through_erased: bool,
    /// vectors (index, address) in erased flash
    pub vectors_erased: Vec<(u32, u32)>,
    /// the address of a bad data access
    pub bad_access: Option<u32>,
}

impl Diagnosis {
    pub fn has(&self, e: &str) -> bool {
        self.evidence.contains(&e)
    }
}

/// Where a stack can be: the chips' SRAM regions (their sizes differ: MSTKERR says the rest).
fn ram(a: u32) -> bool {
    (0x2000_0000..0x3000_0000).contains(&a) || (0x1000_0000..0x1001_0000).contains(&a)
}

/// Why a chip locked up, from what the emulator saw (`l`), the program it runs (`p`, placed at
/// its address) and whether that program is a whole one (`whole`: its SHA-256 is a history
/// entry's or the package's). Pure: the rules of DESIGN 2.4, in their order; the first that
/// holds names it, every one that holds is in the evidence.
pub fn diagnose(l: &Lockup, p: Option<&Program>, whole: bool) -> Diagnosis {
    let mut d = Diagnosis { diagnosis: "unknown", ..Diagnosis::default() };
    let named = |d: &mut Diagnosis, what: &'static str, ev: &'static str| {
        if d.diagnosis == "unknown" {
            d.diagnosis = what;
        }
        if !d.evidence.contains(&ev) {
            d.evidence.push(ev);
        }
    };
    let erased = |a: u32| p.is_some_and(|p| p.erased(a));
    let vec = |emu: Option<u32>, i: u32| emu.or_else(|| p.and_then(|p| p.vector(i)));
    let vec_hardfault = vec(l.vec_hardfault, 3);
    let active = l.active.filter(|&a| a > 0);
    let vec_active = l.vec_active.or_else(|| active.and_then(|a| p.and_then(|p| p.vector(a))));
    // 1. the handler it locked up in is erased: its first instruction (the emulator's halfword, else the file)
    if let Some(pc) = l.pc {
        let pc_erased = match l.pc_half {
            Some(half) => half == 0xffff,
            None => erased(pc),
        };
        let entry_of =
            [(active, vec_active), (Some(3), vec_hardfault)].into_iter().find_map(|(n, v)| v.filter(|v| v & !1 == pc & !1).and(n));
        if pc_erased {
            match entry_of {
                Some(n) => {
                    d.handler = Some(n);
                    named(&mut d, "partial-program", "handler-erased");
                }
                None => d.jump_to = Some(pc),
            }
        }
    }
    // 2. a vector in erased flash: the reset, the HardFault, the active exception's
    let vec_reset = vec(l.vec_reset, 1);
    let empty = l.vec_sp == Some(0xffff_ffff) && l.vec_reset == Some(0xffff_ffff) || p.is_some_and(|p| p.whole_flash_erased());
    let mut bad_vectors: Vec<(u32, u32)> = Vec::new();
    for (i, v) in [(1, vec_reset), (3, vec_hardfault), (active.unwrap_or(0), vec_active)] {
        if let Some(v) = v.filter(|&v| i > 0 && (v == 0xffff_ffff || erased(v))) {
            if !bad_vectors.iter().any(|(j, _)| *j == i) {
                bad_vectors.push((i, v));
            }
        }
    }
    if let Some(p) = p {
        for (i, v) in p.vectors_erased() {
            if !bad_vectors.iter().any(|(j, _)| *j == i) {
                bad_vectors.push((i, v));
            }
        }
    }
    if empty {
        named(&mut d, "empty-flash", "vector-erased");
    } else if bad_vectors.iter().any(|(i, _)| [1, 3].contains(i) || Some(*i) == active) {
        named(&mut d, "partial-program", "vector-erased");
    }
    d.vectors_erased = bad_vectors;
    // 3. a jump into erased flash: a call through a word read from erased flash, or the stacked PC or LR, or the PC, there
    if let Some(f) = l.frame {
        if f.pc >= 0xffff_fffe {
            d.through_erased = true;
            named(&mut d, "partial-program", "jump-erased");
        } else if erased(f.pc) || erased(f.lr) {
            d.jump_to = d.jump_to.or(Some(if erased(f.pc) { f.pc } else { f.lr }));
            named(&mut d, "partial-program", "jump-erased");
        }
    }
    if d.jump_to.is_some() {
        named(&mut d, "partial-program", "jump-erased");
    }
    // 4. otherwise: a fault inside the fault handler - the program's own
    let stack = l.cfsr_has(1 << 4)
        || l.cfsr_has(1 << 12)
        || l.cfsr_has(1 << 20)
        || l.cause.as_deref() == Some("STKOF")
        || (l.from_emulator && l.sp.is_some_and(|sp| !ram(sp.wrapping_sub(4)) || l.frame.is_none()));
    let code_there = l.pc.is_some_and(|pc| !erased(pc)) && l.pc_half != Some(0xffff);
    let not_code = code_there
        && (l.cfsr_has(1 << 16)
            || l.cfsr_has(1 << 17)
            || l.cfsr_has(1)
            || matches!(l.cause.as_deref(), Some("UNDEFINSTR" | "INVSTATE" | "IACCVIOL")));
    let bad = (l.cfsr_has(1 << 9) && l.cfsr_has(1 << 15))
        .then_some(l.bfar)
        .flatten()
        .or_else(|| (l.cfsr_has(1 << 1) && l.cfsr_has(1 << 7)).then_some(l.mmfar).flatten());
    let program_whole = p.is_some_and(|p| !p.partial && (whole || (p.vectors_erased().is_empty() && !p.whole_flash_erased())));
    if d.diagnosis == "unknown" && (p.is_some() || l.from_emulator) {
        if stack {
            named(&mut d, "fault-in-handler", "stack");
        }
        if not_code && !stack {
            named(&mut d, "fault-in-handler", "not-code");
        }
        if let Some(a) = bad.filter(|_| !stack) {
            d.bad_access = Some(a);
            named(&mut d, "fault-in-handler", "bad-access");
        }
        if d.diagnosis == "unknown" {
            d.diagnosis = "fault-in-handler";
        }
    }
    if d.diagnosis == "fault-in-handler" && program_whole {
        d.evidence.push("program-whole");
    }
    if p.is_some_and(|p| p.partial) {
        d.evidence.push("partial-mark");
    }
    if !l.from_emulator {
        d.evidence.push("old-emulator");
    }
    d
}

// ---- reset loops

/// A reset loop: resets of the chip's own or the board's making, at least `LOOP_RESETS` within
/// `LOOP_MS` of chip time; `host` resets and the start are never part of one.
#[derive(Clone, Debug, PartialEq)]
pub struct Loop {
    pub count: usize,
    /// the cause most of them had: program, loader, pin, power
    pub why: String,
    /// seconds between them, on average
    pub every: Option<f64>,
    /// they came after lockups: the chip locks up and is reset again
    pub after_lockup: bool,
}

/// The ring's resets within the chip's last `LOOP_MS` that a loop is made of (not the start, none from here).
fn recent(fault: &Value) -> Vec<&Value> {
    let Some(now) = fault["chip_ms"].as_u64() else { return Vec::new() };
    fault["resets"]
        .as_array()
        .into_iter()
        .flatten()
        .filter(|r| {
            r["chip_ms"].as_u64().is_some_and(|t| t + LOOP_MS >= now) && r["by"] != "host" && r["why"] != "start" && r["why"] != "host"
        })
        .collect()
}

pub fn recent_resets(fault: &Value) -> usize {
    recent(fault).len()
}

/// From `chip-fault` (its `chip_ms` and the ring).
pub fn loop_of(fault: &Value) -> Option<Loop> {
    let ring = recent(fault);
    if ring.len() < LOOP_RESETS {
        return None;
    }
    let mut counts: Vec<(String, usize)> = Vec::new();
    for r in &ring {
        let w = r["why"].as_str().unwrap_or("program").to_string();
        match counts.iter_mut().find(|(k, _)| *k == w) {
            Some((_, n)) => *n += 1,
            None => counts.push((w, 1)),
        }
    }
    counts.sort_by(|a, b| b.1.cmp(&a.1));
    let times: Vec<u64> = ring.iter().filter_map(|r| r["chip_ms"].as_u64()).collect();
    let every = (times.len() >= 2).then(|| (times[times.len() - 1] - times[0]) as f64 / 1000.0 / (times.len() - 1) as f64);
    Some(Loop {
        count: ring.len(),
        why: counts[0].0.clone(),
        every,
        after_lockup: ring.iter().filter(|r| r["after_lockup"] == true).count() * 2 > ring.len(),
    })
}

/// The ring as the record keeps it: [{"t": chip seconds, "why", "by", "after_lockup"}], oldest first.
fn ring(fault: &Value) -> Value {
    json!(fault["resets"].as_array().into_iter().flatten().map(|r| json!({
        "t": r["chip_ms"].as_u64().map(|t| (t as f64 / 100.0).round() / 10.0), "why": r["why"], "by": r["by"], "after_lockup": r["after_lockup"]
    })).collect::<Vec<_>>())
}

// ---- the record and its words

/// What is known of the chip and the printer, for the record's words.
#[derive(Clone, Debug, Default)]
pub struct Chip {
    pub name: String,
    pub klipper_name: String,
    pub family: String,
    pub board: Option<String>,
    pub printer: Value,
}

pub fn part_of(family: &str) -> Option<String> {
    (!family.is_empty()).then(|| family.to_ascii_uppercase())
}

fn maker(family: &str) -> &'static str {
    let f = family.to_ascii_lowercase();
    if f.starts_with("gd32") {
        "GigaDevice "
    } else if f.starts_with("stm32") {
        "ST "
    } else if f.starts_with("n32") {
        "Nations "
    } else if f.starts_with("at32") {
        "Artery "
    } else if f.starts_with("rp2040") {
        "Raspberry Pi "
    } else {
        ""
    }
}

/// A board's id as words: "main" -> "mainboard", "eboard_board" -> "eboard", "nozzle" -> "nozzle board".
pub fn board_words(id: &str) -> String {
    let w = id.strip_suffix("_board").or_else(|| id.strip_suffix("-board")).unwrap_or(id).replace(['_', '-'], " ");
    match w.as_str() {
        "main" => "mainboard".into(),
        _ if w.ends_with("board") => w,
        _ => format!("{w} board"),
    }
}

/// "The mainboard's chip (GD32H737)".
fn who(r: &Value) -> String {
    let part = r["part"].as_str().map(|p| format!(" ({p})")).unwrap_or_default();
    match r["board"].as_str() {
        Some(b) if b.to_ascii_lowercase().starts_with("the ") => format!("{b}'s chip{part}"),
        Some(b) => format!("The {b}'s chip{part}"),
        None => format!("Chip \"{}\"{part}", r["klipper_name"].as_str().unwrap_or("")),
    }
}

/// "14:02:31 UTC".
pub fn clock(t: f64) -> String {
    crate::flashhist::date(t).0.get(11..).unwrap_or("").to_string()
}

fn utc_name(t: f64) -> String {
    crate::flashhist::date(t).1 + "Z"
}

/// Whether Klipper is what talks to the chips, as far as is known: it has spoken of this crash or
/// answered when the crash was found, or the printer runs the system on its disk (whose Klipper
/// may not be up yet). Not so: a system of the user's own (`set ID kernel=FILE`) on which no
/// Klipper answered - a rescue or flashing tool, say. A record without these facts (an older one): Klipper.
pub fn klipper_runs(r: &Value) -> bool {
    r["klipper"]["message"].is_string() || r["klipper_answers"] == true || r["own_system"] != true
}

fn k_said(r: &Value) -> String {
    let k = r["klipper_name"].as_str().unwrap_or("mcu");
    match r["klipper"]["message"].as_str() {
        Some(m) => format!("Klipper reports this as \"{m}\"."),
        // (a chip Klipper never had - dead from power-on, or a reset loop: its start cannot connect)
        None if r["kind"] == "loop" || r["klipper_had_it"] == false => {
            format!("Klipper will report this as \"mcu '{k}': Unable to connect\".")
        }
        None => format!("Klipper will report this as \"Lost communication with MCU '{k}'\"."),
    }
}

fn expected_words(e: &Value) -> String {
    let what = match (e["entry"].as_u64(), e["from"].as_str()) {
        (Some(n), _) => format!("flash history entry {n}"),
        (None, _) => "the firmware package's own program".to_string(),
    };
    match e["version"].as_str() {
        Some(v) => format!("{what}, {v}"),
        None => what,
    }
}

/// The words of a record from its facts: title, words, short, more, fix, rows. Re-run when a
/// fact comes later (Klipper's word).
pub fn fill_words(r: &mut Value) {
    let k = r["klipper_name"].as_str().unwrap_or("").to_string();
    let at = r["since"].as_f64().map(clock).unwrap_or_default();
    let who = who(r);
    let p = r["program"].clone();
    let l = r["lockup"].clone();
    let ev: Vec<String> = r["evidence"].as_array().into_iter().flatten().filter_map(|e| e.as_str().map(str::to_string)).collect();
    let has = |e: &str| ev.iter().any(|x| x == e);
    let unfinished = if p["partial"] == true { " - the last flash did not finish" } else { "" };
    let ends = p["written_len"].as_u64().map(grouped).unwrap_or_default();
    let exp = &p["expected"];
    let diagnosis = r["diagnosis"].as_str().unwrap_or("unknown").to_string();
    let klipper = klipper_runs(r);
    let (words, short, mut fix) = match diagnosis.as_str() {
        "partial-program" => ("its program is only partly written", "partly written program", "Flash the chip again."),
        "empty-flash" => ("its flash is empty", "empty flash", "Flash a program into the chip."),
        "fault-in-handler" => (
            "a fault inside its own fault handler",
            "fault in its fault handler",
            "Flash another program; the same one will crash the same way.",
        ),
        "resets-itself" => ("", "", "Flash the earlier program again, or look at the chip's program."),
        "reset-by-board" => ("", "", "Look at what on the printer's computer resets the chip."),
        _ => ("its processor locked up", "locked up", "Look at the chip's program; a reset runs the same program again."),
    };
    let mut more = String::new();
    if r["kind"] == "loop" {
        let n = r["loop"]["count"].as_u64().unwrap_or(0);
        let every = r["loop"]["every"].as_f64().map(|e| format!(" about every {e:.1} s")).unwrap_or_default();
        r["title"] = json!(format!("Chip \"{k}\" keeps resetting: {n} resets in the last 20 s"));
        r["words"] = json!(format!("{n} resets in the last 20 s"));
        r["short"] = json!(format!("keeps resetting ({n} in 20 s)"));
        // (a system of the user's own with no Klipper on it: only what is known - who resets the chip, and that a
        // tool which reprograms or backs up chips does so on purpose; nothing of what Klipper would say)
        let how = match (r["loop"]["why"].as_str().unwrap_or("program"), klipper) {
            ("pin", true) => format!("is reset{every} by the printer's computer through its reset line"),
            ("pin", false) => format!("is reset{every} through its reset line by the system running on the printer"),
            ("power", true) => format!("loses its power{every}: the printer's computer switches its supply off and on"),
            ("power", false) => format!("loses its power{every}: the system running on the printer switches the chip's supply off and on"),
            ("loader", _) => format!("is restarted{every} by its boot loader starting the program"),
            _ => format!("is reset by its own program{every} (a system reset request)"),
        };
        more += &format!("{who} {how}{}", if klipper { ", before Klipper gets an answer from it." } else { "." });
        if r["loop"]["after_lockup"] == true {
            more += &format!(" Each time, it locked up first ({}).", if words.is_empty() { "its program faults" } else { words });
        }
        if klipper {
            more += &format!(" {}", k_said(r));
        } else if diagnosis == "reset-by-board" {
            more += " A tool that reprograms or backs up the chips does this on purpose.";
        }
        if p["file"].is_string() {
            let entry = p["history_entry"].as_u64();
            more += &format!(
                " It runs {}{}.",
                p["file"].as_str().unwrap_or(""),
                entry
                    .map(|e| format!(" (history entry {e}{})", p["version"].as_str().map(|v| format!(", {v}")).unwrap_or_default()))
                    .unwrap_or_default()
            );
        }
        if diagnosis == "reset-by-board" && !klipper {
            more += " The chip's program is not the cause. This printer was started with your own system (kernel=FILE), and Klipper has not answered on it.";
        } else if diagnosis == "reset-by-board" {
            more += " The chip's program is not the cause; look at what on the printer's computer resets it.";
        } else {
            more += &format!(" {fix}");
        }
    } else {
        r["title"] = json!(format!("Chip \"{k}\" crashed: {words}"));
        r["words"] = json!(words);
        r["short"] = json!(short);
        more += &format!("{who} locked up at {at} and stays stopped, as a real one would.");
        let handler_at = l["pc_offset"].as_u64();
        match diagnosis.as_str() {
            "partial-program" if has("handler-erased") => {
                more += &format!(
                    " Its fault handler's code is missing: the handler is {} bytes into the flash, but the flash is erased{}{unfinished}.",
                    handler_at.map(grouped).unwrap_or_else(|| "?".into()),
                    if ends.is_empty() { " there".to_string() } else { format!(" from {ends} bytes on") }
                );
            }
            "partial-program" if has("vector-erased") => {
                more += &format!(
                    " Its vector table names handlers in erased flash{}{unfinished}.",
                    if ends.is_empty() { String::new() } else { format!(" (the program ends at {ends} bytes)") }
                );
            }
            "partial-program" => {
                let to = r["jump"]["to"].as_str().map(str::to_string);
                let via = if r["jump"]["through_erased"] == true { " called through a word of erased flash" } else { "" };
                let _ = via;
                match to {
                    Some(to) => {
                        more += &format!(
                            " It ran into code at {to}{}, where the flash is erased: the program ends at {ends} bytes{unfinished}.",
                            r["jump"]["offset"].as_u64().map(|o| format!(" ({} bytes in)", grouped(o))).unwrap_or_default()
                        )
                    }
                    None => {
                        more += &format!(
                        " It called through a word of erased flash (the address 0xFFFFFFFF): the program ends at {ends} bytes{unfinished}."
                    )
                    }
                }
            }
            "empty-flash" => {
                more += " Its flash is empty: the vector table holds 0xFFFFFFFF, so the processor faulted as soon as it started."
            }
            "fault-in-handler" => {
                let whole = if has("program-whole") {
                    match p["history_entry"].as_u64() {
                        Some(e) => format!(
                            "Its program is whole - it is flash history entry {e}{} - so this is the program's own fault, not the flash's",
                            p["flashed"].as_str().map(|d| format!(", flashed on {}", &d[..d.len().min(10)])).unwrap_or_default()
                        ),
                        None => "Its program is whole, so this is the program's own fault, not the flash's".to_string(),
                    }
                } else {
                    "Its program's code is there where it ran, so this looks like the program's own fault".to_string()
                };
                let what = if has("stack") {
                    if l["kind"] == 1 {
                        "its stack ran out, and the processor could not even enter the fault handler".to_string()
                    } else {
                        "its stack ran out".to_string()
                    }
                } else if has("not-code") {
                    "it ran into code that is not code".to_string()
                } else if has("bad-access") {
                    format!("a bad memory access at {}", r["bad_access"].as_str().unwrap_or("?"))
                } else {
                    "a fault inside its fault handler".to_string()
                };
                more += &format!(" {whole}: {what}. Flashing the same program again will not help; a reset starts it again, another program may not have the fault.");
            }
            _ => {
                more = format!("{who} locked up at {at} and stays stopped, as a real one would, until it is reset or its power is cycled. The cause is unknown: {}.",
                               if p.is_null() { "this emulator build does not report the fault, and the chip's program file is unknown" } else { "nothing in its program or the emulator's report explains it" });
            }
        }
        if diagnosis != "unknown" {
            if klipper {
                more += &format!(" {}", k_said(r));
            }
            if diagnosis == "partial-program" || diagnosis == "empty-flash" {
                more += &format!(" {fix}");
            }
        }
    }
    if has("old-emulator") && r["kind"] == "dead" && diagnosis != "unknown" {
        more += " (The fault registers are not reported by this emulator build: this is from the PC and the program file.)";
    }
    if diagnosis == "reset-by-board" {
        fix = if klipper {
            "Look at what on the printer's computer resets the chip."
        } else {
            "Nothing, if a tool on the printer is reprogramming or backing up its chips. Otherwise look at what on the printer's system resets the chip."
        };
    }
    r["more"] = json!(more);
    r["fix"] = json!(fix);
    // the Details rows
    let mut rows: Vec<Value> = Vec::new();
    let mut row = |k: &str, v: String| rows.push(json!({"k": k, "v": v}));
    if r["kind"] == "loop" {
        let mut words = format!("{} in the last 20 s of chip time", r["loop"]["count"]);
        let why = match r["loop"]["why"].as_str().unwrap_or("") {
            "pin" => "each by the printer's computer through the chip's reset line",
            "power" => "each the printer's computer switching the chip's supply",
            "loader" => "each its boot loader starting the program",
            "watchdog" => "each by its watchdog, which the program stopped feeding",
            _ => "each the program's own (a system reset request)",
        };
        words += &format!(", {why}");
        if let Some(e) = r["loop"]["every"].as_f64() {
            words += &format!(", about every {e:.1} s");
        }
        row("Resets", words + ".");
    }
    if l.is_object() {
        let pc = l["pc"].as_str().unwrap_or("?");
        let where_ = if has("handler-erased") {
            format!(
                "PC {pc}: the first instruction of the {} handler (the vector table names {}). The flash there is erased (0xFFFF).",
                l["handler_words"].as_str().unwrap_or("fault"),
                l["handler_vector"].as_str().unwrap_or("?")
            )
        } else if l["pc_erased"] == true {
            format!(
                "PC {pc}{}, where the flash is erased (0xFFFF).",
                l["pc_offset"].as_u64().map(|o| format!(", {} bytes in", grouped(o))).unwrap_or_default()
            )
        } else {
            format!(
                "PC {pc}{}.",
                if l["kind"] == 1 {
                    format!(
                        ", while taking the {} (a fault while taking an exception)",
                        l["taking_words"].as_str().or(l["exc_words"].as_str()).unwrap_or("exception")
                    )
                } else {
                    l["active_words"].as_str().map(|a| format!(", in {a}")).unwrap_or_default()
                }
            )
        };
        row("Where it stopped", where_);
        if let Some(f) = l["stacked"].as_object() {
            let fpc = f.get("pc").and_then(Value::as_str).unwrap_or("?");
            let in_exc = f.get("xpsr").and_then(Value::as_str).and_then(hex).map(|x| x & 0x1ff).filter(|&e| e > 0).map(exception);
            let from = f.get("lr").and_then(Value::as_str).and_then(hex).filter(|lr| lr & 0xffff_ff00 != 0xffff_ff00);
            let what = if r["jump"]["through_erased"] == true {
                format!(
                    "{} called {fpc}: an address read from erased flash (0xFFFFFFFF).",
                    in_exc.clone().unwrap_or_else(|| "The program".into())
                )
            } else {
                format!("{} was at {fpc}.", in_exc.clone().unwrap_or_else(|| "The program".into()))
            };
            row(
                "What faulted first",
                format!(
                    "{what}{}",
                    from.map(|lr| format!(" The call was made at {} (LR {}).", h((lr & !1).wrapping_sub(2)), h(lr))).unwrap_or_default()
                ),
            );
        }
        if l["from"] == "emulator" {
            let regs = |name: &str, key: &str| -> Option<String> {
                let v = l[key].as_str()?;
                let b: Vec<String> = l[format!("{key}_bits")]
                    .as_array()
                    .into_iter()
                    .flatten()
                    .filter_map(|x| x.as_str())
                    .map(|n| {
                        format!("{n} ({})", CFSR_BITS.iter().chain(HFSR_BITS.iter()).find(|(_, b, _)| *b == n).map(|x| x.2).unwrap_or(""))
                    })
                    .collect();
                Some(format!("{name} {v}{}", if b.is_empty() { String::new() } else { format!(" {}", b.join(", ")) }))
            };
            let mut parts: Vec<String> = [regs("CFSR", "cfsr"), regs("HFSR", "hfsr")].into_iter().flatten().collect();
            let mmfar_bfar: Vec<String> =
                [("MMFAR", "mmfar"), ("BFAR", "bfar")].iter().filter_map(|(n, k)| l[*k].as_str().map(|v| format!("{n} {v}"))).collect();
            parts.push(if mmfar_bfar.is_empty() { "MMFAR, BFAR not valid".to_string() } else { mmfar_bfar.join(" - ") });
            if has("stack") {
                if let Some(sp) = l["sp"].as_str() {
                    parts.push(format!("SP {sp}"));
                }
            }
            row("Fault registers", parts.join(" - "));
        } else {
            row("Fault registers", OLD_EMULATOR.to_string());
        }
    }
    if p.is_object() {
        let sha8 = p["sha256"].as_str().map(|s| &s[..s.len().min(8)]).unwrap_or("");
        let mut v = format!("{}: {} bytes, SHA-256 {sha8}...", p["file"].as_str().unwrap_or(""), grouped(p["size"].as_u64().unwrap_or(0)));
        if p["partial"] == true {
            v += ", marked .partial";
        }
        if let Some(e) = p["history_entry"].as_u64() {
            v += &format!(" = flash history entry {e}{}", if p["partial"] == true { "" } else { " (whole, no .partial mark)" });
        }
        v += ".";
        if exp.is_object() {
            let esha = exp["sha256"].as_str().map(|s| &s[..s.len().min(8)]).unwrap_or("");
            v += &format!(" Expected: {} bytes, SHA-256 {esha}... ({}).", grouped(exp["size"].as_u64().unwrap_or(0)), expected_words(exp));
            if exp["prefix"] == true {
                v += &format!(
                    " The file is the first {} bytes of that program ({} %).",
                    grouped(p["written_len"].as_u64().unwrap_or(0)),
                    exp["percent"]
                );
            }
        }
        row("The program", v);
    }
    row("Report", r["report"].as_str().unwrap_or("").to_string());
    r["rows"] = json!(rows);
}

/// Everything the record needs, put together (pure but for the facts given).
#[allow(clippy::too_many_arguments)]
pub fn make_record(
    chip: &Chip,
    since: f64,
    run_started: Option<f64>,
    lockup: Option<&Lockup>,
    lp: Option<&Loop>,
    fault: &Value,
    ctl: &Ctl,
    program: Option<&Program>,
    known: &[Known],
    history: &Value,
) -> Value {
    let whole = program.is_some_and(|p| known.iter().any(|k| k.sha256 == p.sha256));
    let d = lockup.map(|l| diagnose(l, program, whole));
    let exp = program.and_then(|p| expected(p, known));
    let mut r = json!({
        "chip": chip.name, "klipper_name": chip.klipper_name, "board": chip.board, "part": part_of(&chip.family), "family": chip.family,
        "kind": if lp.is_some() && !ctl.dead { "loop" } else { "dead" },
        "since": (since * 10.0).round() / 10.0, "since_utc": iso(since), "run_started": run_started,
    });
    if chip.printer["own_system"] == true {
        // (started with a system of the user's own, `set ID kernel=FILE`: `klipper_runs`)
        r["own_system"] = json!(true);
    }
    let mut evidence: Vec<&str> = d.as_ref().map(|d| d.evidence.clone()).unwrap_or_default();
    let mut diagnosis = d.as_ref().map(|d| d.diagnosis).unwrap_or("unknown");
    if let Some(lp) = lp.filter(|_| !ctl.dead) {
        let cause = match lp.why.as_str() {
            "pin" | "power" => ("reset-by-board", if lp.why == "pin" { "reset-pin" } else { "reset-power" }),
            "loader" => ("resets-itself", "reset-loader"),
            _ => ("resets-itself", "reset-program"),
        };
        // (a chip that locks up and is reset again: the lockup's diagnosis, where there is one)
        if !(lp.after_lockup && d.as_ref().is_some_and(|d| d.diagnosis != "unknown")) {
            diagnosis = cause.0;
        }
        evidence.insert(0, cause.1);
        r["loop"] = json!({"count": lp.count, "why": lp.why, "every": lp.every.map(|e| (e * 10.0).round() / 10.0), "after_lockup": lp.after_lockup});
    }
    r["diagnosis"] = json!(diagnosis);
    r["evidence"] = json!(evidence);
    // the lockup
    r["lockup"] = match lockup.filter(|_| ctl.dead || lp.is_some_and(|l| l.after_lockup)) {
        Some(l) => {
            let (why, why_words) = kind_words(l.kind);
            let pc_erased = l.pc.map(|pc| l.pc_half == Some(0xffff) || program.is_some_and(|p| p.erased(pc)));
            let handler = d.as_ref().and_then(|d| d.handler);
            json!({
                "kind": l.kind, "why": why, "why_words": why_words, "exc": l.exc, "exc_words": l.exc.map(exception), "taking": l.taking, "taking_words": l.taking.or(l.exc).filter(|_| l.kind == Some(1)).map(exception), "cause": l.cause,
                "cause_words": l.cause.as_deref().map(cause_words),
                "pc": oh(l.pc), "pc_halfword": l.pc_half.map(|v| format!("0x{v:04x}")), "pc_erased": pc_erased,
                "pc_offset": l.pc.and_then(|pc| program.and_then(|p| p.offset(pc))),
                "sp": oh(l.sp), "lr": oh(l.lr), "xpsr": oh(l.xpsr), "vtor": oh(l.vtor),
                "active": l.active, "active_words": l.active.map(exception),
                "handler": handler, "handler_words": handler.map(exception),
                "handler_vector": handler.and_then(|n| if n == 3 { l.vec_hardfault } else { l.vec_active }.or_else(|| program.and_then(|p| p.vector(n)))).map(h),
                "cfsr": oh(l.cfsr), "cfsr_bits": bits(l.cfsr, &CFSR_BITS).iter().map(|b| b.0).collect::<Vec<_>>(),
                "hfsr": oh(l.hfsr), "hfsr_bits": bits(l.hfsr, &HFSR_BITS).iter().map(|b| b.0).collect::<Vec<_>>(),
                "mmfar": if l.cfsr_has(1 << 7) { oh(l.mmfar) } else { Value::Null },
                "bfar": if l.cfsr_has(1 << 15) { oh(l.bfar) } else { Value::Null },
                "shcsr": oh(l.shcsr),
                "stacked": l.frame.map(|f| json!({"r0": h(f.r0), "r1": h(f.r1), "r2": h(f.r2), "r3": h(f.r3), "r12": h(f.r12), "lr": h(f.lr), "pc": h(f.pc), "xpsr": h(f.xpsr)})),
                "stack_readable": if l.from_emulator { json!(l.frame.is_some()) } else { Value::Null },
                "vectors": {"sp": oh(l.vec_sp.or_else(|| program.and_then(|p| p.vector(0)))), "reset": oh(l.vec_reset.or_else(|| program.and_then(|p| p.vector(1)))),
                            "hardfault": oh(l.vec_hardfault.or_else(|| program.and_then(|p| p.vector(3))))},
                "from": if l.from_emulator { "emulator" } else { "chip-ctl" },
            })
        }
        None => Value::Null,
    };
    if let Some(d) = &d {
        if d.jump_to.is_some() || d.through_erased {
            r["jump"] = json!({"to": d.jump_to.map(h), "offset": d.jump_to.and_then(|a| program.and_then(|p| p.offset(a))), "through_erased": d.through_erased});
        }
        if let Some(a) = d.bad_access {
            r["bad_access"] = json!(h(a));
        }
    }
    r["resets"] = ring(fault);
    r["resets_20s"] = json!(ctl.resets_20s);
    r["reset_why"] = json!(ctl.reset_why);
    // the program
    r["program"] = match program {
        Some(p) => {
            let entry = known.iter().rev().find(|k| k.from == "history" && k.sha256 == p.sha256);
            let written = p.written();
            let mut pv = json!({
                "file": p.file, "size": p.data.len(), "sha256": p.sha256, "partial": p.partial, "base": h(p.base),
                "written_len": written, "erased_from": h(p.base.wrapping_add(written as u32)), "whole": !p.partial && whole,
                "history_entry": entry.and_then(|e| e.entry), "version": entry.and_then(|e| e.version.clone()), "flashed": entry.and_then(|e| e.date.clone()),
                "vectors_erased": d.as_ref().map(|d| d.vectors_erased.iter().map(|(i, _)| exception(*i)).collect::<Vec<_>>()).unwrap_or_default(),
            });
            pv["expected"] = match &exp {
                Some(e) => {
                    let k = &known[e.index];
                    let total = crate::flashhist::written_len(&k.data).max(1);
                    json!({"size": k.data.len(), "sha256": k.sha256, "entry": k.entry, "stamp": k.stamp, "version": k.version, "prefix": e.prefix,
                           "percent": if e.prefix { json!((written * 100 / total) as u64) } else { Value::Null }, "from": k.from, "date": k.date})
                }
                None => Value::Null,
            };
            pv
        }
        None => Value::Null,
    };
    // Flash again: which program to offer
    let offer_earlier = || known.iter().rev().find(|k| k.from == "history" && program.is_none_or(|p| k.sha256 != p.sha256));
    let pick = |k: &Known, why: &str, words: String| json!({"offer": true, "stamp": k.stamp.clone().or(Some("factory".into())), "why": why, "words": words});
    let label = |k: &Known| {
        format!(
            "{}{}",
            k.entry.map(|e| format!("History entry {e}")).unwrap_or_else(|| "The firmware package's own program".into()),
            k.version.as_ref().map(|v| format!(" ({v})")).unwrap_or_default()
        )
    };
    r["flash_again"] = match diagnosis {
        "partial-program" | "empty-flash" => match &exp {
            Some(e) if e.prefix && known[e.index].from == "history" => pick(
                &known[e.index],
                "prefix",
                format!("{}: the file is its first {} bytes.", label(&known[e.index]), grouped(program.map_or(0, |p| p.written() as u64))),
            ),
            _ => match known.iter().rev().find(|k| k.from == "history" && program.is_none_or(|p| k.sha256 != p.sha256)) {
                Some(k) => pick(k, "last-whole", format!("{}, the last whole program.", label(k))),
                None => {
                    json!({"offer": true, "stamp": Value::Null, "why": Value::Null, "words": "No whole program in the chip's history: choose a file."})
                }
            },
        },
        "reset-by-board" => json!({"offer": false, "stamp": Value::Null, "why": Value::Null, "words": "The program is not the cause."}),
        _ => match offer_earlier() {
            Some(k) => pick(k, "earlier", format!("{}, the whole program before this one.", label(k))),
            None => {
                json!({"offer": true, "stamp": Value::Null, "why": Value::Null, "words": "No other whole program in the chip's history: choose a file."})
            }
        },
    };
    r["klipper"] = Value::Null;
    r["emulator"] = json!(if lockup.is_some_and(|l| l.from_emulator) || !fault.is_null() { "full" } else { "old" });
    r["printer"] = chip.printer.clone();
    r["history"] = history.clone();
    r["report"] = json!(format!("{REPORTS}/{}_{}.txt", utc_name(since), chip.name));
    r["over"] = Value::Null;
    r["over_why"] = Value::Null;
    r["crashes"] = json!(1);
    fill_words(&mut r);
    r
}

/// "2026-12-07T14:02:31Z".
pub fn iso(t: f64) -> String {
    let (_, n) = crate::flashhist::date(t);
    // "2026-12-07T14-02-31" -> "2026-12-07T14:02:31Z"
    match n.split_once('T') {
        Some((d, tm)) => format!("{d}T{}Z", tm.replace('-', ":")),
        None => n,
    }
}

// ---- the crash report

/// The crash report's text (pure: the record holds everything it says). Paths relative to the
/// printer's folder, times in UTC, no user path.
pub fn report_text(r: &Value) -> String {
    let mut o = String::from("scribbler chip crash report\n");
    let wb = &r["written_by"];
    o += &format!(
        "written {} by scribbler {} ({} {}){}\n\n",
        r["written"].as_f64().map(|t| crate::flashhist::date(t).0).unwrap_or_default(),
        wb["scribbler"].as_str().unwrap_or("?"),
        wb["os"].as_str().unwrap_or("?"),
        wb["arch"].as_str().unwrap_or("?"),
        wb["emulator"].as_str().map(|e| format!(", emulator build {e}")).unwrap_or_default()
    );
    let pr = &r["printer"];
    let line = |o: &mut String, k: &str, v: String| *o += &format!("{k:<13}{v}\n");
    let more = |o: &mut String, v: &str| *o += &format!("{:<13}{v}\n", "");
    line(
        &mut o,
        "Printer",
        format!(
            "{} ({}), model {}{}",
            pr["name"].as_str().unwrap_or("?"),
            pr["id"].as_str().unwrap_or("?"),
            pr["model"].as_str().unwrap_or("?"),
            pr["firmware"].as_str().map(|f| format!(", firmware {f}")).unwrap_or_default()
        ),
    );
    if let (Some(s), Some(t)) = (r["run_started"].as_f64(), r["since"].as_f64()) {
        let secs = (t - s).max(0.0) as u64;
        line(
            &mut o,
            "Run",
            format!("started {}; the {} came {} into it", clock(s), if r["kind"] == "loop" { "loop" } else { "crash" }, span(secs)),
        );
    }
    line(
        &mut o,
        "Chip",
        format!(
            "{} - Klipper's \"{}\"; {}{}{}; emulated",
            r["chip"].as_str().unwrap_or(""),
            r["klipper_name"].as_str().unwrap_or(""),
            r["board"].as_str().map(|b| format!("the {b}'s ")).unwrap_or_default(),
            maker(r["family"].as_str().unwrap_or("")),
            r["part"].as_str().unwrap_or("chip")
        ),
    );
    let at = r["since"].as_f64().map(clock).unwrap_or_default();
    if r["kind"] == "loop" {
        line(
            &mut o,
            "State",
            format!(
                "RESET LOOP: {} resets in the last 20 s (chip time), {} at {at}",
                r["loop"]["count"],
                if r["over"].is_null() { "still going" } else { "seen" }
            ),
        );
    } else {
        line(&mut o, "State", format!("CRASHED AND STOPPED (lockup) at {at}. The chip stays stopped, as a real one would,"));
        more(&mut o, "until it is reset or its power is cycled. Nothing was done to it by scribbler.");
    }
    if let Some(t) = r["over"].as_f64() {
        more(&mut o, &format!("Over at {}: {}.", clock(t), r["over_why"].as_str().unwrap_or("")));
    }
    if r["crashes"].as_u64().unwrap_or(1) > 1 {
        more(&mut o, &format!("It crashed {} times in this run; this report is of the last.", r["crashes"]));
    }
    o += "\n";
    let title = match r["diagnosis"].as_str().unwrap_or("") {
        "partial-program" => "PARTLY WRITTEN PROGRAM - flash it again",
        "empty-flash" => "EMPTY FLASH - flash a program into it",
        "fault-in-handler" => "A FAULT INSIDE ITS FAULT HANDLER - the program's own",
        "resets-itself" => "THE PROGRAM RESETS ITSELF",
        "reset-by-board" => "THE PRINTER'S COMPUTER RESETS IT",
        _ => "NOT KNOWN",
    };
    line(&mut o, "Diagnosis", title.to_string());
    for l in wrap(r["more"].as_str().unwrap_or(""), 92) {
        more(&mut o, &l);
    }
    let l = &r["lockup"];
    if l.is_object() {
        o += "\nLockup\n";
        let kv = |o: &mut String, k: &str, v: String| *o += &format!("  {k:<11}{v}\n");
        kv(
            &mut o,
            "why",
            format!(
                "{}{}",
                l["why_words"].as_str().unwrap_or(""),
                l["cause"].as_str().map(|c| format!(" ({c}: {})", cause_words(c))).unwrap_or_default()
            ),
        );
        let pc_note = if l["handler"].is_number() {
            format!(
                "   {} handler, entry {} of the vector table ({}); erased",
                l["handler_words"].as_str().unwrap_or(""),
                l["handler"],
                l["handler_vector"].as_str().unwrap_or("?")
            )
        } else if l["pc_erased"] == true {
            "   erased flash".to_string()
        } else {
            String::new()
        };
        kv(&mut o, "PC", format!("{}{pc_note}", l["pc"].as_str().unwrap_or("unknown")));
        if l["from"] == "emulator" {
            kv(
                &mut o,
                "SP",
                format!(
                    "{}   LR {}   xPSR {}   VTOR {}",
                    l["sp"].as_str().unwrap_or("?"),
                    l["lr"].as_str().unwrap_or("?"),
                    l["xpsr"].as_str().unwrap_or("?"),
                    l["vtor"].as_str().unwrap_or("?")
                ),
            );
            kv(&mut o, "active", format!("exception {} ({})", l["active"], l["active_words"].as_str().unwrap_or("?")));
            o += "\nFault registers at the lockup\n";
            for (name, key, table) in [("CFSR", "cfsr", &CFSR_BITS[..]), ("HFSR", "hfsr", &HFSR_BITS[..])] {
                let v = l[key].as_str().and_then(hex);
                let b = bits(v, table);
                kv(
                    &mut o,
                    name,
                    format!(
                        "{}{}",
                        l[key].as_str().unwrap_or("unknown"),
                        if b.is_empty() {
                            String::new()
                        } else {
                            format!("   {}", b.iter().map(|(n, w)| format!("{n}: {w}")).collect::<Vec<_>>().join("; "))
                        }
                    ),
                );
            }
            for (name, key, valid) in [("MMFAR", "mmfar", "MMARVALID"), ("BFAR", "bfar", "BFARVALID")] {
                kv(
                    &mut o,
                    name,
                    match l[key].as_str() {
                        Some(v) => v.to_string(),
                        None => format!("(not valid: {valid} clear)"),
                    },
                );
            }
            kv(&mut o, "SHCSR", l["shcsr"].as_str().unwrap_or("unknown").to_string());
            if let Some(f) = l["stacked"].as_object() {
                let g = |k: &str| f.get(k).and_then(Value::as_str).unwrap_or("?").to_string();
                o += &format!("\nWhat faulted first (the frame stacked at SP {})\n", l["sp"].as_str().unwrap_or("?"));
                let note = if r["jump"]["through_erased"] == true {
                    "   a call through an address read from erased flash (0xFFFFFFFF)".to_string()
                } else if r["jump"]["to"].is_string() {
                    "   in erased flash".to_string()
                } else {
                    String::new()
                };
                kv(&mut o, "PC", format!("{}{note}", g("pc")));
                kv(
                    &mut o,
                    "LR",
                    format!(
                        "{}{}",
                        g("lr"),
                        hex(&g("lr"))
                            .filter(|v| v & 0xffff_ff00 != 0xffff_ff00)
                            .map(|v| format!("   called from {}", h((v & !1).wrapping_sub(2))))
                            .unwrap_or_default()
                    ),
                );
                kv(
                    &mut o,
                    "xPSR",
                    format!(
                        "{}{}",
                        g("xpsr"),
                        hex(&g("xpsr"))
                            .map(|x| x & 0x1ff)
                            .filter(|&e| e > 0)
                            .map(|e| format!("   in exception {e} ({})", exception(e)))
                            .unwrap_or_default()
                    ),
                );
                let bare = |k: &str| g(k).trim_start_matches("0x").to_string();
                o += &format!("  r0 {}  r1 {}  r2 {}  r3 {}  r12 {}\n", bare("r0"), bare("r1"), bare("r2"), bare("r3"), bare("r12"));
            } else if l["stack_readable"] == false {
                o += "\nWhat faulted first: unknown - the stack at SP could not be read (outside the chip's memory)\n";
            }
        } else {
            kv(&mut o, "registers", format!("{OLD_EMULATOR} (only the PC): the diagnosis is from the PC and the program file"));
        }
    }
    let p = &r["program"];
    o += "\nProgram\n";
    if p.is_object() {
        let kv = |o: &mut String, k: &str, v: String| *o += &format!("  {k:<11}{v}\n");
        let sha = p["sha256"].as_str().unwrap_or("");
        kv(
            &mut o,
            "file",
            format!(
                "{}    {} bytes   SHA-256 {}   {}",
                p["file"].as_str().unwrap_or(""),
                grouped(p["size"].as_u64().unwrap_or(0)),
                short_sha(sha),
                if p["partial"] == true { "mark: .partial" } else { "whole (no .partial mark)" }
            ),
        );
        if let Some(e) = p["history_entry"].as_u64() {
            kv(
                &mut o,
                "",
                format!(
                    "= flash history entry {e}{}{}",
                    p["version"].as_str().map(|v| format!(", {v}")).unwrap_or_default(),
                    p["flashed"].as_str().map(|d| format!(", flashed {}", &d[..d.len().min(10)])).unwrap_or_default()
                ),
            );
        }
        let e = &p["expected"];
        if e.is_object() {
            let before = e["prefix"] != true && p["history_entry"].is_number();
            kv(
                &mut o,
                if e["prefix"] == true {
                    "expected"
                } else if before {
                    "before it"
                } else {
                    "last whole"
                },
                format!(
                    "{} bytes   SHA-256 {}{}",
                    grouped(e["size"].as_u64().unwrap_or(0)),
                    short_sha(e["sha256"].as_str().unwrap_or("")),
                    e["version"].as_str().map(|v| format!("   {v}")).unwrap_or_default()
                ),
            );
            kv(
                &mut o,
                "",
                if e["prefix"] == true {
                    format!(
                        "({}: the file is its first {} bytes, {} %)",
                        expected_words_plain(e),
                        grouped(p["written_len"].as_u64().unwrap_or(0)),
                        e["percent"]
                    )
                } else if before {
                    format!("({}: the whole program before this one)", expected_words_plain(e))
                } else {
                    format!("({}: the newest whole program in the history; the file is not its beginning)", expected_words_plain(e))
                },
            );
        }
        let written = p["written_len"].as_u64().unwrap_or(0);
        kv(
            &mut o,
            "erased",
            format!("from {} ({} bytes in) to the end of the flash", p["erased_from"].as_str().unwrap_or("?"), grouped(written)),
        );
        let ve: Vec<&str> = p["vectors_erased"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
        kv(
            &mut o,
            "vectors",
            if ve.is_empty() {
                "every handler of the vector table points into the written part".to_string()
            } else if ve.len() <= 4 {
                format!("{} in erased flash", ve.join(", "))
            } else {
                format!("{} and {} other handlers in erased flash", ve[..2].join(", "), ve.len() - 2)
            },
        );
    } else {
        o += "  unknown (the chip's program file is not in the printer's folder)\n";
    }
    let hist = r["history"].as_array().cloned().unwrap_or_default();
    o += &format!("\nFlash history of \"{}\" (newest last)\n", r["chip"].as_str().unwrap_or(""));
    if hist.is_empty() {
        o += "  none (the chip has not been flashed since the printer was made)\n";
    }
    let mut in_history = false;
    for (i, e) in hist.iter().enumerate() {
        let sha = e["sha256"].as_str().unwrap_or("");
        in_history |= p["sha256"].as_str() == Some(sha);
        o += &format!(
            "{}\n",
            format!(
                "  {:<2} {:<8} {}  {:>9} bytes  {}  {}",
                i + 1,
                e["how"].as_str().unwrap_or(""),
                e["date"].as_str().map(|d| &d[..d.len().min(10)]).unwrap_or("?"),
                grouped(e["size"].as_u64().unwrap_or(0)),
                short_sha(sha),
                e["label"].as_str().or(e["version"].as_str()).unwrap_or("")
            )
            .trim_end()
        );
    }
    if p.is_object() && !in_history {
        o += &format!(
            "  -  now      {}  {:>9} bytes  {}  {}\n",
            r["since"].as_f64().map(|t| crate::flashhist::date(t).0[..10].to_string()).unwrap_or_default(),
            grouped(p["size"].as_u64().unwrap_or(0)),
            short_sha(p["sha256"].as_str().unwrap_or("")),
            if p["partial"] == true { "not finished (not in the history: only whole programs are)" } else { "not in the history" }
        );
    }
    let resets = r["resets"].as_array().cloned().unwrap_or_default();
    if !resets.is_empty() {
        o += &format!("\nResets (the last {}, newest last; chip time since the printer's start)\n", resets.len());
        let cells: Vec<String> = resets
            .iter()
            .map(|x| {
                format!(
                    "{:.1} s {}{}",
                    x["t"].as_f64().unwrap_or(0.0),
                    x["why"].as_str().unwrap_or("?"),
                    if x["after_lockup"] == true { " (after a lockup)" } else { "" }
                )
            })
            .collect();
        for c in cells.chunks(4) {
            o += &format!("  {}\n", c.join("   "));
        }
    }
    o += "\n";
    match r["klipper"]["message"].as_str() {
        Some(m) => line(
            &mut o,
            "Klipper",
            format!(
                "{}: \"{m}\"{}",
                r["klipper"]["state"].as_str().unwrap_or(""),
                r["klipper"]["at"].as_f64().map(|t| format!(" ({})", clock(t))).unwrap_or_default()
            ),
        ),
        None => line(&mut o, "Klipper", "had not said anything about it when this was written".to_string()),
    }
    o += "\n";
    let fix = r["fix"].as_str().unwrap_or("");
    let how = match r["diagnosis"].as_str().unwrap_or("") {
        "partial-program" | "empty-flash" => format!("{fix} The printer's own updater, or in scribbler the banner's or the Chips panel's Flash again (a whole program from the history, as a programmer on the debug pins would)."),
        _ => fix.to_string(),
    };
    for (i, l) in wrap(&how, 92).into_iter().enumerate() {
        if i == 0 {
            line(&mut o, "To fix it", l)
        } else {
            more(&mut o, &l)
        }
    }
    o
}

fn expected_words_plain(e: &Value) -> String {
    match e["entry"].as_u64() {
        Some(n) => format!("flash history entry {n}"),
        None => "the firmware package's own program".to_string(),
    }
}

fn short_sha(s: &str) -> String {
    if s.len() >= 16 {
        format!("{} {}...", &s[..8], &s[8..16])
    } else {
        s.to_string()
    }
}

fn span(secs: u64) -> String {
    match (secs / 3600, secs % 3600 / 60, secs % 60) {
        (0, 0, s) => format!("{s} s"),
        (0, m, s) => format!("{m} min {s} s"),
        (h, m, _) => format!("{h} h {m} min"),
    }
}

/// Words into lines of at most `width` characters.
fn wrap(text: &str, width: usize) -> Vec<String> {
    let mut out = Vec::new();
    let mut line = String::new();
    for w in text.split_whitespace() {
        if !line.is_empty() && line.chars().count() + 1 + w.chars().count() > width {
            out.push(std::mem::take(&mut line));
        }
        if !line.is_empty() {
            line.push(' ');
        }
        line += w;
    }
    if !line.is_empty() {
        out.push(line);
    }
    out
}

// ---- reading the run's records

/// The run's records file: {"version", "printer", "run_started", "chips": {name: record}}.
pub fn read(run: &Path) -> Value {
    std::fs::read(run.join(FILE))
        .ok()
        .and_then(|b| serde_json::from_slice::<Value>(&b).ok())
        .filter(|v| v["chips"].is_object())
        .unwrap_or_else(|| json!({"version": 1, "chips": {}}))
}

/// The current records (not over), earliest first.
pub fn current_in(all: &Value) -> Vec<Value> {
    let mut v: Vec<Value> =
        all["chips"].as_object().into_iter().flatten().map(|(_, r)| r.clone()).filter(|r| r["over"].is_null()).collect();
    v.sort_by(|a, b| a["since"].as_f64().partial_cmp(&b["since"].as_f64()).unwrap_or(std::cmp::Ordering::Equal));
    v
}

/// A running printer's current records (none when it is off: a run that ended crashed no longer).
pub fn current(m: &Machine) -> Vec<Value> {
    if !m.running() {
        return Vec::new();
    }
    current_in(&read(&m.run_dir()))
}

/// A record in a line, as run-test's errors and the waits say it: "chip \"mcu\" crashed (lockup at
/// 0x08004a30): its program is only partly written - 16384 of 36096 bytes; flash it again".
pub fn reason(r: &Value) -> String {
    let k = r["klipper_name"].as_str().unwrap_or("");
    if r["kind"] == "loop" {
        return format!(
            "chip \"{k}\" keeps resetting ({}): {}",
            r["words"].as_str().unwrap_or(""),
            r["diagnosis"].as_str().unwrap_or("").replace('-', " ")
        );
    }
    let at = r["lockup"]["pc"].as_str().map(|pc| format!(" (lockup at {pc})")).unwrap_or_default();
    let p = &r["program"];
    let of = match (p["written_len"].as_u64(), p["expected"]["size"].as_u64()) {
        (Some(w), Some(s)) if p["expected"]["prefix"] == true => format!(" - {w} of {s} bytes"),
        _ => String::new(),
    };
    let fix = r["fix"].as_str().map(|f| format!("; {}", f.trim_end_matches('.').to_lowercase())).unwrap_or_default();
    format!("chip \"{k}\" crashed{at}: {}{of}{fix}", r["words"].as_str().unwrap_or(""))
}

/// The record in a line for a person: "chip \"mcu\" crashed at 14:02:31 UTC (lockup): partly written program".
pub fn status_line(r: &Value) -> String {
    let k = r["klipper_name"].as_str().unwrap_or("");
    let at = r["since"].as_f64().map(clock).unwrap_or_default();
    if r["kind"] == "loop" {
        format!("chip \"{k}\" {} since {at}", r["short"].as_str().unwrap_or("keeps resetting"))
    } else {
        format!("chip \"{k}\" crashed at {at} (lockup): {}", r["short"].as_str().unwrap_or(""))
    }
}

/// The record as the list shows it.
pub fn summary_of(r: &Value, count: usize) -> Value {
    json!({"chip": r["chip"], "klipper_name": r["klipper_name"], "kind": r["kind"], "diagnosis": r["diagnosis"], "words": r["words"],
           "short": r["short"], "since": r["since"], "report": r["report"], "count": count, "klipper_runs": klipper_runs(r)})
}

// ---- alerts dismissed
//
// A current record alerts: the window's banner, its state ("Running · chip keeps resetting") and
// the list's red row. The user may dismiss the alert of a record: it is quiet until that record
// is over. A new record - the chip runs again and then crashes again, or crashes another way,
// or another chip does - has a key of its own and alerts again. Chips that the printer's
// computer is resetting together (`same_event`: the K1 family's three chips on one switched
// supply) are one alert to dismiss, not three in a row. Only the alert goes: the record,
// its report, the Chips view, the log's notes and the CLI's words are as they were. The keys are
// kept in the run's folder: a restart of the printer forgets them.

/// What a dismissal is of: this chip, this kind of crash, this time it began.
pub fn alert_key(r: &Value) -> String {
    format!("{}|{}|{}", r["chip"].as_str().unwrap_or(""), r["kind"].as_str().unwrap_or(""), r["since"])
}

/// The keys dismissed in this run.
pub fn dismissed(run: &Path) -> Vec<String> {
    std::fs::read(run.join(DISMISSED))
        .ok()
        .and_then(|b| serde_json::from_slice::<Value>(&b).ok())
        .and_then(|v| v["dismissed"].as_array().map(|a| a.iter().filter_map(|k| k.as_str().map(str::to_string)).collect()))
        .unwrap_or_default()
}

/// The current records that alert: those not dismissed, earliest first.
pub fn alerts_in(all: &Value, dismissed: &[String]) -> Vec<Value> {
    current_in(all).into_iter().filter(|r| !dismissed.contains(&alert_key(r))).collect()
}

/// Whether two current records are one event for a dismissal: the same chip's, or two chips in a
/// reset loop that the printer's computer makes the same way (it switches their supply, or pulls
/// their reset line). Chips that reset themselves, and chips that locked up, are each their own.
pub fn same_event(a: &Value, b: &Value) -> bool {
    let by_board = |r: &Value| r["kind"] == "loop" && matches!(r["loop"]["why"].as_str(), Some("power" | "pin"));
    a["chip"] == b["chip"] || (by_board(a) && by_board(b) && a["loop"]["why"] == b["loop"]["why"])
}

/// Dismisses the alert of `chip`'s current record and of those that are the same event
/// (`same_event`); without a chip: of every current record.
/// Returns the keys now dismissed; those of records that are over are dropped.
pub fn dismiss(run: &Path, chip: Option<&str>) -> Result<Vec<String>> {
    let current = current_in(&read(run));
    let before = dismissed(run);
    let mut keys: Vec<String> = current.iter().map(alert_key).filter(|k| before.contains(k)).collect();
    let of_chip = chip.map(|c| current.iter().find(|r| r["chip"] == c || r["klipper_name"] == c));
    let found = match (chip, of_chip) {
        (Some(c), Some(None)) => anyhow::bail!("chip \"{c}\" has no crash to dismiss"),
        _ if current.is_empty() => anyhow::bail!("no chip has a crash to dismiss"),
        (_, first) => first.flatten(),
    };
    for r in current.iter().filter(|r| found.is_none_or(|f| same_event(f, r))) {
        let k = alert_key(r);
        if !keys.contains(&k) {
            keys.push(k);
        }
    }
    let tmp = run.join(format!("{DISMISSED}.new"));
    std::fs::write(&tmp, serde_json::to_vec_pretty(&json!({"version": 1, "dismissed": keys}))?)?;
    std::fs::rename(&tmp, run.join(DISMISSED))?;
    Ok(keys)
}

/// A chip's latest crash report: (its name relative to the printer's folder, its text).
pub fn latest_report(m: &Machine, chip: Option<&str>) -> Option<(String, String)> {
    let mut names: Vec<String> = std::fs::read_dir(m.dir.join(REPORTS))
        .into_iter()
        .flatten()
        .flatten()
        .map(|e| e.file_name().to_string_lossy().to_string())
        .filter(|n| n.ends_with(".txt") && chip.is_none_or(|c| n.strip_suffix(".txt").is_some_and(|s| s.ends_with(&format!("Z_{c}")))))
        .collect();
    names.sort();
    let n = names.pop()?;
    let text = std::fs::read_to_string(m.dir.join(REPORTS).join(&n)).ok()?;
    Some((format!("{REPORTS}/{n}"), text))
}

/// Klipper shut down or in error with no chip crashed: for the amber banner. `services` the
/// status's, `message` Klipper's state_message, `slow` the time factor now (1 real speed).
pub fn klipper_stop(state: &str, message: &str, chips: &[String], slow: Option<f64>) -> Option<Value> {
    if !matches!(state, "shutdown" | "error") {
        return None;
    }
    let message = message.trim();
    let chip = chips.iter().find(|c| message.contains(&format!("'{c}'")) || message.contains(&format!("\"{c}\""))).cloned();
    let reason = message.rsplit_once(": ").map(|(_, r)| r).filter(|_| chip.is_some()).unwrap_or(message);
    let slow = slow.filter(|s| *s > 1.05).map(|s| ((100.0 / s).round() / 100.0).max(0.01));
    let title = match &chip {
        Some(c) if state == "shutdown" => format!("Klipper shut chip \"{c}\" down: {}", first_line(reason)),
        // (an error: Klipper's start could not use the chip - "Unable to connect" before a FIRMWARE_RESTART)
        Some(c) => format!("Klipper cannot use chip \"{c}\": {}", first_line(reason)),
        None if message.is_empty() => format!("Klipper is in {state}"),
        None => format!("Klipper {}: {}", if state == "shutdown" { "shut down" } else { "is in error" }, first_line(message)),
    };
    let mut more = if state == "shutdown" {
        format!(
            "The chip{} itself runs; Klipper stopped {}, and with it the heaters and motors.",
            if chip.is_some() { "" } else { "s" },
            if chip.is_some() { "it" } else { "them" }
        )
    } else {
        format!(
            "The chip{} itself runs; Klipper gave up on {} when it started, and with it on the heaters and motors.",
            if chip.is_some() { "" } else { "s" },
            if chip.is_some() { "it" } else { "them" }
        )
    };
    if let Some(s) = slow {
        more += &format!(" Time in the emulator ran at {:.0} % of real speed (a chip fell behind: this computer was busy).", s * 100.0);
    }
    more += if state == "shutdown" {
        " RESTART, or FIRMWARE_RESTART, in Klipper brings it back."
    } else {
        " Klipper's log says more; FIRMWARE_RESTART after fixing the cause."
    };
    Some(json!({"state": state, "message": message, "chip": chip, "slow": slow, "title": title, "more": more}))
}

fn first_line(s: &str) -> &str {
    s.lines().next().unwrap_or("").trim()
}

// ---- Klipper's lines annotated

const TRIGGERS: [&str; 5] =
    ["lost communication with mcu", "no communication with mcu", "timeout with mcu", "unable to connect", "timeout on connect"];

/// Klipper's quoted names in a line ('mcu', "nozzle_mcu").
fn quoted(line: &str) -> Vec<String> {
    let mut out = Vec::new();
    for q in ['\'', '"'] {
        let parts: Vec<&str> = line.split(q).collect();
        // (the parts between an opening and a closing quote: 1, 3, 5 ... with one after them)
        for i in (1..parts.len().saturating_sub(1)).step_by(2) {
            let inner = parts[i];
            if !inner.is_empty() && inner.len() <= 64 && !inner.contains(' ') {
                out.push(inner.to_string());
            }
        }
    }
    out
}

/// Whether a message of Klipper's is about the chip `k` (Klipper's name): the name quoted in it, or
/// no name at all and a chip lost.
fn about(message: &str, k: &str) -> bool {
    let names = quoted(message);
    names.iter().any(|n| n == k) || (names.is_empty() && triggers(message))
}

fn triggers(line: &str) -> bool {
    let l = line.to_ascii_lowercase();
    TRIGGERS.iter().any(|t| l.contains(t)) || (l.contains("mcu '") && l.contains("shutdown"))
}

/// A sign the chip `k` (Klipper's name) was alive and talking: after it, its loss is new.
fn alive(line: &str, k: &str) -> bool {
    let l = line.to_ascii_lowercase();
    let k = k.to_ascii_lowercase();
    l.contains(&format!("configured mcu '{k}'"))
        || l.contains(&format!("loaded mcu '{k}'"))
        || l.contains("klipper state: ready")
        || l.contains("printer is ready")
}

/// The words under each of Klipper's lines that a current crash explains (None for the others).
/// `lines`: (text, time - Unix seconds where known), in their own order. See FORMAT.md.
pub fn annotate(records: &[Value], run_started: Option<f64>, lines: &[(String, Option<f64>)]) -> Vec<Option<Value>> {
    let current: Vec<&Value> = records.iter().filter(|r| r["over"].is_null()).collect();
    let mut out = vec![None; lines.len()];
    if current.is_empty() {
        return out;
    }
    for r in &current {
        let k = r["klipper_name"].as_str().unwrap_or("");
        // only after the last sign this chip was alive
        let from = lines.iter().rposition(|(t, _)| alive(t, k)).map_or(0, |i| i + 1);
        let mut first = true;
        for (i, (text, time)) in lines.iter().enumerate().skip(from) {
            if out[i].is_some() || time.zip(run_started).is_some_and(|(t, s)| t < s) {
                continue;
            }
            if let Some(note) = annotation(&current, r, text) {
                let mut n = note;
                n["first"] = json!(first);
                first = false;
                out[i] = Some(n);
            }
        }
    }
    out
}

/// The note for one line, by the record `r` among the current ones: DESIGN 3.3's matcher.
pub fn annotation(current: &[&Value], r: &Value, line: &str) -> Option<Value> {
    if !triggers(line) {
        return None;
    }
    let k = r["klipper_name"].as_str().unwrap_or("");
    // (Klipper quotes a chip's name in these lines: one that names chips is about those; one that names none,
    // about this one when it is the printer's only crashed chip)
    let names = quoted(line);
    let mine = if names.is_empty() { current.len() == 1 } else { names.iter().any(|n| n == k) };
    if !mine {
        return None;
    }
    let at = r["since"].as_f64().map(clock).unwrap_or_default();
    let what = if r["kind"] == "loop" {
        format!("keeps resetting ({})", r["words"].as_str().unwrap_or(""))
    } else {
        format!("it locked up, {}", r["words"].as_str().unwrap_or(""))
    };
    let verb = if r["kind"] == "loop" { "is in a reset loop since" } else { "crashed at" };
    Some(json!({"chip": k, "first": true, "since": r["since"], "report": r["report"],
                "text": format!("chip \"{k}\" {verb} {at}: {what} ({})", r["report"].as_str().unwrap_or("")),
                "again": format!("the same crash (chip \"{k}\", {at})")}))
}

/// For the CLI and the FFI: lines as given (a string, or {"text", "time"}).
pub fn annotate_values(m: &Machine, lines: &[Value]) -> Vec<Option<Value>> {
    let all = read(&m.run_dir());
    let records = if m.running() { current_in(&all) } else { Vec::new() };
    let lines: Vec<(String, Option<f64>)> = lines
        .iter()
        .map(|l| match l {
            Value::String(s) => (s.clone(), None),
            o => (o["text"].as_str().or(o["message"].as_str()).unwrap_or("").to_string(), o["time"].as_f64()),
        })
        .collect();
    annotate(&records, all["run_started"].as_f64(), &lines)
}

/// Klipper's lines one by one (`scribbler messages`, followed): the note under each that a crash
/// explains - its whole words the first time for a chip, "the same crash" after.
#[derive(Default)]
pub struct Annotator {
    lines: Vec<(String, Option<f64>)>,
    told: Vec<String>,
}

impl Annotator {
    pub fn note(&mut self, m: &Machine, text: &str, time: Option<f64>) -> Option<String> {
        self.lines.push((text.to_string(), time));
        if self.lines.len() > 5000 {
            self.lines.drain(..1000);
        }
        let all = read(&m.run_dir());
        let records = if m.running() { current_in(&all) } else { Vec::new() };
        let n = annotate(&records, all["run_started"].as_f64(), &self.lines).pop().flatten()?;
        let chip = n["chip"].as_str().unwrap_or("").to_string();
        let again = self.told.contains(&chip);
        if !again {
            self.told.push(chip);
        }
        n[if again { "again" } else { "text" }].as_str().map(str::to_string)
    }
}

// ---- the Chips view's words

/// A dead chip's state in words (chipsview: the state key stays "dead"), with its record where the
/// run has one, else from chip-ctl's PC alone.
pub fn dead_words(r: Option<&Value>, pc: Option<&str>) -> String {
    let tail = "The chip stays stopped, as a real one would, until it is reset or its power is cycled";
    let Some(r) = r else {
        return format!(
            "Crashed and stopped (lockup){}: the processor locked up. {tail}; a reset runs the same program again.",
            pc.map(|p| format!(" at {p}")).unwrap_or_default()
        );
    };
    let l = &r["lockup"];
    let at = r["since"].as_f64().map(|t| format!(" at {}", clock(t))).unwrap_or_default();
    let pc = l["pc"].as_str().or(pc).unwrap_or("?");
    let ev: Vec<&str> = r["evidence"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
    let where_ = if ev.contains(&"handler-erased") {
        format!("a fault inside its fault handler at {pc}, where the flash is erased")
    } else if l["pc_erased"] == true {
        format!("at {pc}, where the flash is erased")
    } else {
        format!("{} at {pc}", l["why_words"].as_str().filter(|w| *w != OLD_EMULATOR).unwrap_or("a fault"))
    };
    let p = &r["program"];
    let of = match (p["written_len"].as_u64(), p["expected"]["size"].as_u64()) {
        (Some(w), Some(s)) if p["expected"]["prefix"] == true => format!(" ({} of {} bytes)", grouped(w), grouped(s)),
        _ => String::new(),
    };
    let broken = if matches!(r["diagnosis"].as_str(), Some("partial-program" | "empty-flash")) { "broken " } else { "" };
    format!(
        "Crashed and stopped (lockup){at}: {where_} - {}{of}. {tail}; a reset runs the same {broken}program again. {}",
        r["words"].as_str().unwrap_or(""),
        r["fix"].as_str().unwrap_or("")
    )
}

/// The record's facts for the Chips view's `live.crash` (`scribbler chips ID`).
pub fn live_crash(r: &Value) -> Value {
    let mut c = json!({});
    for k in [
        "kind",
        "since",
        "since_utc",
        "diagnosis",
        "evidence",
        "words",
        "short",
        "title",
        "more",
        "fix",
        "flash_again",
        "lockup",
        "loop",
        "resets_20s",
        "reset_why",
        "emulator",
        "report",
        "over",
    ] {
        if let Some(v) = r.get(k) {
            c[k] = v.clone();
        }
    }
    let p = &r["program"];
    if p.is_object() {
        c["program"] = json!({"file": p["file"], "size": p["size"], "sha256": p["sha256"], "partial": p["partial"], "written_len": p["written_len"],
                              "erased_from": p["erased_from"], "expected": p["expected"]});
    }
    c
}

// ---- the watch

/// A chip as the watch knows it.
pub struct Watched {
    pub chip: Chip,
    pub endpoint: Endpoint,
    /// the package's file (fw/...), for the expected program
    pub package: Option<PathBuf>,
    /// an RP2040: no chip-ctl; its chip-fault alone
    pub rp2040: bool,
}

#[derive(Default)]
struct State {
    dead: bool,
    looping: bool,
    /// Klipper's word on the current crash is still wanted: since when
    klipper_since: Option<Instant>,
    klipper_next: Option<Instant>,
    /// last seen in its boot loader: a flasher at work, whose resets are no loop
    loader_seen: Option<Instant>,
}

/// Seconds after the chip was last seen in its boot loader in which resets are a flasher's, not a loop.
const LOADER_QUIET: u64 = 30;

/// What the watch asks an emulator: one QMP question (`qmp::ask`), a closure for the tests.
pub type Ask = Box<dyn FnMut(&Endpoint, &str) -> Result<String> + Send>;
/// Klipper's state and message, where they can be had (Moonraker), for a record.
pub type KlipperWord = Box<dyn FnMut() -> Option<(String, String)> + Send>;

/// The run's crash watch (see the module's words).
pub struct Watch {
    printer: PathBuf,
    run: PathBuf,
    run_started: Option<f64>,
    chips: Vec<Watched>,
    states: Vec<State>,
    last: Option<Instant>,
    ask: Ask,
    klipper: KlipperWord,
    records: Value,
    /// the reports written, for the tests
    pub written: usize,
}

/// An emulator's version and package ("qemu 10.1.0 (scribbler ...)").
pub(crate) fn emulator_version(e: &Endpoint) -> Result<String> {
    qom_get(e, "@version")
}

/// One question to a chip's emulator: a property of its machine, or "@version" (QEMU's version and package).
fn qom_get(e: &Endpoint, property: &str) -> Result<String> {
    if property == "@version" {
        let v = crate::qmp::ask(e, "query-version", Value::Null)?;
        let q = &v["qemu"];
        return Ok(format!(
            "qemu {}.{}.{}{}",
            q["major"],
            q["minor"],
            q["micro"],
            v["package"].as_str().filter(|p| !p.trim().is_empty()).map(|p| format!(" ({})", p.trim())).unwrap_or_default()
        ));
    }
    let v = crate::qmp::ask(e, "qom-get", json!({"path": "/machine", "property": property}))?;
    v.as_str().map(str::to_string).ok_or_else(|| anyhow::anyhow!("{property}: not a string"))
}

impl Watch {
    /// `chips`: those that run their program in an emulator of their own (not the simulated).
    pub fn new(printer: &Path, run: &Path, run_started: Option<f64>, chips: Vec<Watched>, klipper: KlipperWord) -> Watch {
        Watch::with(printer, run, run_started, chips, Box::new(qom_get), klipper)
    }

    pub fn with(printer: &Path, run: &Path, run_started: Option<f64>, chips: Vec<Watched>, ask: Ask, klipper: KlipperWord) -> Watch {
        // a crash of an earlier run is not current, and nothing dismissed then is dismissed now
        let _ = std::fs::remove_file(run.join(FILE));
        let _ = std::fs::remove_file(run.join(DISMISSED));
        let n = chips.len();
        Watch {
            printer: printer.to_path_buf(),
            run: run.to_path_buf(),
            run_started,
            chips,
            states: (0..n).map(|_| State::default()).collect(),
            last: None,
            ask,
            klipper,
            records: json!({"version": 1, "printer": printer.file_name().map(|n| n.to_string_lossy().to_string()), "run_started": run_started, "chips": {}}),
            written: 0,
        }
    }

    /// Called often (the runner's loop): once a second, each chip.
    /// The chips to watch after some were started anew while the printer runs (`liveswap`: `fresh`):
    /// a crash of one of those is over; the others are watched on as they were.
    pub fn rewatch(&mut self, chips: Vec<Watched>, fresh: &[String]) {
        for i in 0..self.chips.len() {
            let st = &self.states[i];
            if fresh.contains(&self.chips[i].chip.name) && (st.dead || st.looping) {
                self.over(i, "the chip was started anew (switched between emulated and simulated)");
            }
        }
        let mut states = Vec::new();
        for c in &chips {
            let kept = self.chips.iter().position(|o| o.chip.name == c.chip.name).filter(|_| !fresh.contains(&c.chip.name));
            states.push(kept.map(|i| std::mem::take(&mut self.states[i])).unwrap_or_default());
        }
        self.chips = chips;
        self.states = states;
    }

    pub fn tick(&mut self) {
        if self.last.is_some_and(|l| l.elapsed() < Duration::from_secs(1)) {
            return;
        }
        self.last = Some(Instant::now());
        for i in 0..self.chips.len() {
            self.look(i);
        }
    }

    fn fault(&mut self, i: usize) -> Value {
        let e = self.chips[i].endpoint.clone();
        (self.ask)(&e, "chip-fault")
            .ok()
            .and_then(|s| serde_json::from_str::<Value>(&s).ok())
            .filter(Value::is_object)
            .unwrap_or(Value::Null)
    }

    fn look(&mut self, i: usize) {
        let e = self.chips[i].endpoint.clone();
        let (ctl, mut fault) = if self.chips[i].rp2040 {
            let f = self.fault(i);
            if f.is_null() {
                return; // (an older build: nothing to see on an RP2040)
            }
            let dead = f["dead"] == true;
            (Ctl { dead, pc: n32(&f["lockup"]["pc"]), fault: dead, ..Ctl::default() }, f)
        } else {
            match (self.ask)(&e, "chip-ctl") {
                Ok(s) => (Ctl::parse(&s), Value::Null),
                Err(_) => return, // (busy, or ending: asked again in a second)
            }
        };
        let st = &self.states[i];
        let (was_dead, was_looping) = (st.dead, st.looping);
        if ctl.dead && !was_dead {
            if fault.is_null() {
                fault = self.fault(i);
            }
            self.states[i].dead = true;
            self.states[i].looping = false;
            self.crashed(i, &ctl, &fault, None);
        } else if !ctl.dead && was_dead {
            self.states[i].dead = false;
            self.over(i, "the chip was reset and runs again");
        }
        if ctl.dead {
            self.klipper_word(i);
            return;
        }
        // a reset loop: chip-ctl's count first, the ring when it could be one (or while one goes on). Not while a
        // flasher works: the printer's own updater pulses the reset line into the boot loader and out again (OpenCreator
        // from Scratch's start rewriting the Creator 5's mainboard program) - for 30 s after the loader was last seen
        if ctl.in_loader {
            self.states[i].loader_seen = Some(Instant::now());
        }
        let flashing = self.states[i].loader_seen.is_some_and(|s| s.elapsed() < Duration::from_secs(LOADER_QUIET));
        if !was_looping && (flashing || ctl.resets_20s.is_none_or(|n| (n as usize) < LOOP_RESETS)) {
            return;
        }
        if fault.is_null() {
            fault = self.fault(i);
        }
        let lp = loop_of(&fault);
        match (&lp, was_looping) {
            (Some(l), false) => {
                self.states[i].looping = true;
                let l = l.clone();
                self.crashed(i, &ctl, &fault, Some(&l));
            }
            (Some(l), true) => {
                // the count as it goes on
                let name = self.chips[i].chip.name.clone();
                if let Some(r) = self.records["chips"].get_mut(&name) {
                    if r["loop"]["count"].as_u64() != Some(l.count as u64) {
                        r["loop"]["count"] = json!(l.count);
                        r["resets"] = ring(&fault);
                        fill_words(r);
                        self.save();
                    }
                }
            }
            (None, true) => {
                // (no reset of its own or the board's within the chip's last 20 s: over)
                if recent_resets(&fault) == 0 || ctl.resets_20s == Some(0) {
                    self.states[i].looping = false;
                    self.over(i, "no reset for 20 s");
                }
            }
            (None, false) => {}
        }
        if self.states[i].looping {
            self.klipper_word(i);
        }
    }

    /// The program the chip runs, its history and the programs it may be the beginning of.
    fn program(&self, i: usize, vtor: Option<u32>, vec_reset: Option<u32>) -> (Option<Program>, Vec<Known>, Value) {
        let w = &self.chips[i];
        let name = &w.chip.name;
        let flashed = self.printer.join(crate::runner::CHIP_FLASH).join(format!("{name}.bin"));
        let file = if flashed.is_file() { Some(flashed.clone()) } else { w.package.clone().filter(|p| p.is_file()) };
        let index = crate::flashhist::read(&self.printer, name);
        let entries: Vec<Value> = index["entries"].as_array().cloned().unwrap_or_default();
        let mut known: Vec<Known> = Vec::new();
        for (n, e) in entries.iter().enumerate() {
            let Some(f) = crate::flashhist::entry_file(&self.printer, name, e) else { continue };
            let Some(data) = crate::flashhist::image(&f) else { continue };
            known.push(Known {
                entry: Some(n + 1),
                stamp: e["stamp"].as_str().map(str::to_string),
                date: e["date"].as_str().map(str::to_string),
                version: e["version"].as_str().map(str::to_string),
                how: e["how"].as_str().map(str::to_string),
                sha256: e["sha256"].as_str().unwrap_or("").to_string(),
                data,
                from: "history",
            });
        }
        if let Some(pkg) = w.package.as_ref().and_then(|p| crate::flashhist::image(p)) {
            let sha = sha256(&pkg);
            if !known.iter().any(|k| k.sha256 == sha) {
                known.insert(0, Known { sha256: sha, data: pkg, from: "package", ..Known::default() });
            }
        }
        let history = json!(entries
            .iter()
            .map(|e| json!({"stamp": e["stamp"], "date": e["date"], "size": e["size"], "sha256": e["sha256"],
                                                           "version": e["version"], "label": crate::flashhist::label(e), "how": e["how"]}))
            .collect::<Vec<_>>());
        let program = file.and_then(|f| {
            let (at, data) = crate::flashhist::image_at(&f)?;
            let partial = PathBuf::from(format!("{}.partial", f.display())).exists();
            let rel = f
                .strip_prefix(&self.printer)
                .map(|r| r.to_string_lossy().replace('\\', "/"))
                .unwrap_or_else(|_| f.file_name().unwrap_or_default().to_string_lossy().to_string());
            // where it is: an Intel HEX file says; else VTOR where the file's reset vector is the chip's; else a guess
            let file_reset = data.get(4..8).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]));
            let base =
                at.or(vtor.filter(|_| vec_reset.is_none() || vec_reset == file_reset)).unwrap_or_else(|| guess_base(&data, &w.chip.family));
            Some(Program::new(&rel, data, base, partial))
        });
        (program, known, history)
    }

    fn crashed(&mut self, i: usize, ctl: &Ctl, fault: &Value, lp: Option<&Loop>) {
        let lockup = Lockup::from_fault(&fault["lockup"])
            .filter(|_| ctl.dead || lp.is_some_and(|l| l.after_lockup))
            .or_else(|| ctl.dead.then(|| Lockup::from_pc(ctl.pc)));
        let (program, known, history) = self.program(i, lockup.as_ref().and_then(|l| l.vtor), lockup.as_ref().and_then(|l| l.vec_reset));
        let since = crate::tools::unix_now();
        let mut r =
            make_record(&self.chips[i].chip, since, self.run_started, lockup.as_ref(), lp, fault, ctl, program.as_ref(), &known, &history);
        r["written"] = json!(since);
        r["written_by"] = json!({"scribbler": env!("CARGO_PKG_VERSION"), "os": std::env::consts::OS, "arch": std::env::consts::ARCH,
                                 "emulator": (self.ask)(&self.chips[i].endpoint.clone(), "@version").ok()});
        let name = self.chips[i].chip.name.clone();
        // the same chip again soon (a lockup the board resets, again and again): one report, rewritten
        if let Some(old) = self.records["chips"].get(&name) {
            if old["over"].as_f64().is_some_and(|o| since - o < 60.0) {
                r["report"] = old["report"].clone();
                r["crashes"] = json!(old["crashes"].as_u64().unwrap_or(1) + 1);
                fill_words(&mut r);
            }
        }
        let fresh = r["crashes"] == 1;
        println!(
            "chip \"{name}\" {} ({}): {} - {}",
            if r["kind"] == "loop" { "keeps resetting" } else { "crashed" },
            match r["lockup"]["pc"].as_str() {
                Some(pc) if r["kind"] == "dead" => format!("lockup at {pc}"),
                _ => r["words"].as_str().unwrap_or("").to_string(),
            },
            if r["kind"] == "loop" {
                r["diagnosis"].as_str().unwrap_or("").replace('-', " ")
            } else {
                r["words"].as_str().unwrap_or("").to_string()
            },
            r["report"].as_str().unwrap_or("")
        );
        if !fresh {
            println!("  (the {} time in this run; its report is rewritten)", ordinal(r["crashes"].as_u64().unwrap_or(2)));
        }
        // whether Klipper had the chip when it crashed (ready, or shut down after it had it): its loss then reads "Lost
        // communication"; else Klipper's start meets a chip that does not answer - "Timeout on connect", "Unable to connect"
        // (and whether Klipper answered at all: on a system of the user's own it may not be there - `klipper_runs`)
        let had = (self.klipper)().map(|(state, _)| matches!(state.as_str(), "ready" | "shutdown"));
        r["klipper_had_it"] = json!(had.unwrap_or(false));
        r["klipper_answers"] = json!(had.is_some());
        fill_words(&mut r);
        self.records["chips"][&name] = r;
        self.states[i].klipper_since = Some(Instant::now());
        self.states[i].klipper_next = None;
        self.save();
        self.write_report(&name);
    }

    fn over(&mut self, i: usize, why: &str) {
        let name = self.chips[i].chip.name.clone();
        let now = crate::tools::unix_now();
        if let Some(r) = self.records["chips"].get_mut(&name).filter(|r| r["over"].is_null()) {
            r["over"] = json!((now * 10.0).round() / 10.0);
            r["over_why"] = json!(why);
            println!("chip \"{name}\": {why}; its crash is over (the report stays: {})", r["report"].as_str().unwrap_or(""));
            self.save();
            self.write_report(&name);
        }
        self.states[i].klipper_since = None;
    }

    /// Klipper's word on a current crash, once: asked for as long as the crash lasts (Klipper may
    /// speak minutes later - a chip dead from power-on is given up on only after Klipper's connect
    /// attempts, about 3 min on an emulated Creator 5), every 5 s for 2 min, then every 15 s. Only a
    /// word about this chip counts: its Klipper name in the message, or a lost chip without a name.
    fn klipper_word(&mut self, i: usize) {
        let st = &mut self.states[i];
        let Some(since) = st.klipper_since else { return };
        if st.klipper_next.is_some_and(|n| Instant::now() < n) {
            return;
        }
        let every = if since.elapsed() < Duration::from_secs(120) { 5 } else { 15 };
        st.klipper_next = Some(Instant::now() + Duration::from_secs(every));
        let Some((state, message)) = (self.klipper)() else { return };
        let first = message.trim().lines().next().unwrap_or("").trim().to_string();
        if !matches!(state.as_str(), "shutdown" | "error") || first.is_empty() || !about(&first, &self.chips[i].chip.klipper_name) {
            return;
        }
        let name = self.chips[i].chip.name.clone();
        if let Some(r) = self.records["chips"].get_mut(&name) {
            r["klipper"] = json!({"state": state, "message": first, "at": (crate::tools::unix_now() * 10.0).round() / 10.0});
            fill_words(r);
        }
        self.states[i].klipper_since = None;
        self.save();
        self.write_report(&name);
    }

    fn save(&self) {
        let tmp = self.run.join(format!("{FILE}.new"));
        if std::fs::write(&tmp, serde_json::to_vec_pretty(&self.records).unwrap_or_default()).is_ok() {
            let _ = std::fs::rename(&tmp, self.run.join(FILE));
        }
    }

    fn write_report(&mut self, chip: &str) {
        let r = &self.records["chips"][chip];
        let Some(rel) = r["report"].as_str() else { return };
        let dir = self.printer.join(REPORTS);
        let _ = std::fs::create_dir_all(&dir);
        let file = self.printer.join(rel);
        let tmp = PathBuf::from(format!("{}.new", file.display()));
        if std::fs::write(&tmp, report_text(r)).is_ok() && std::fs::rename(&tmp, &file).is_ok() {
            self.written += 1;
        }
        prune(&dir, KEEP);
    }
}

fn ordinal(n: u64) -> String {
    match n {
        2 => "second".into(),
        3 => "third".into(),
        n => format!("{n}th"),
    }
}

/// Only the newest `keep` reports stay.
fn prune(dir: &Path, keep: usize) {
    let mut names: Vec<PathBuf> = std::fs::read_dir(dir)
        .into_iter()
        .flatten()
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.extension().is_some_and(|e| e == "txt"))
        .collect();
    names.sort();
    while names.len() > keep {
        let _ = std::fs::remove_file(names.remove(0));
    }
}

/// A running printer's status gets `chip_crash` (the first current record), `chip_crashes` and
/// `chip_alert` (the first one whose alert was not dismissed, or null: what the banner and the
/// window's state show),
/// or - Klipper shut down or in error with no chip crashed - `klipper_stop` (FORMAT.md).
/// `message`: Klipper's state_message from Moonraker at that port.
pub fn add_to_status(s: &mut Value, run_dir: &Path, desc: &Value, message: &dyn Fn(u16) -> String) {
    let all = read(run_dir);
    let current = current_in(&all);
    if let Some(first) = current.first() {
        s["chip_alert"] = alerts_in(&all, &dismissed(run_dir)).first().cloned().unwrap_or(Value::Null);
        s["chip_crash"] = first.clone();
        s["chip_crashes"] = json!(current);
    } else if let Some(state) = s["services"]["klippy"].as_str().filter(|k| matches!(*k, "shutdown" | "error")).map(str::to_string) {
        let said = s["services"]["moonraker_port"].as_u64().map(|p| message(p as u16)).unwrap_or_default();
        if let Some(stop) = klipper_stop(&state, &said, &klipper_names(desc), s["printer"]["slow"].as_f64()) {
            s["klipper_stop"] = stop;
        }
    }
}

/// A running printer's line in the list gets `chip_crash` (`summary_of`) while a chip is down, and
/// `chip_alert`: the same of the first record whose alert was not dismissed, or null (the red row).
pub fn add_to_summary(v: &mut Value, run_dir: &Path) {
    let all = read(run_dir);
    let current = current_in(&all);
    if let Some(first) = current.first() {
        let alerts = alerts_in(&all, &dismissed(run_dir));
        v["chip_alert"] = alerts.first().map(|r| summary_of(r, alerts.len())).unwrap_or(Value::Null);
        v["chip_crash"] = summary_of(first, current.len());
    }
}

/// Klipper's names of the printer's chips ("mcu", "nozzle_mcu").
pub fn klipper_names(desc: &Value) -> Vec<String> {
    desc["mcus"]
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(|c| {
            let name = c["name"].as_str()?;
            Some(
                c["cfg_name"]
                    .as_str()
                    .unwrap_or(match name {
                        "nozzle" => "nozzle_mcu",
                        "bed" => "leveling_mcu",
                        n => n,
                    })
                    .to_string(),
            )
        })
        .collect()
}

/// What a record says of the printer (`Chip::printer`): its names, and whether it was started with a
/// system of the user's own in place of the one on its disk (`set ID kernel=FILE`: `klipper_runs`).
pub fn printer_facts(m: &Machine) -> Value {
    let own = m.meta["settings"][crate::machine::OWN_KERNEL].is_string() && m.dir.join(crate::machine::OWN_KERNEL_FILE).is_file();
    json!({"id": m.id, "name": m.name(), "model": m.model()["name"].as_str().or(m.meta["model"].as_str()), "firmware": m.meta["firmware_version"],
           "own_system": own})
}

/// The chips of a started printer for the watch: those with an emulator of their own that runs
/// their program (`simulated`: the chips set to simulated, which run no code).
pub fn watched(m: &Machine, run_dir: &Path, simulated: &dyn Fn(&str) -> bool) -> Vec<Watched> {
    let ends = crate::qmp::Endpoints::load(run_dir);
    let hw = crate::hw::netlist::view::of_printer(&m.dir);
    chips_to_watch(&m.desc(), &hw, &|n| ends.find(n), simulated, &m.dir, printer_facts(m))
}

/// The same from the printer's description, its hardware file and its endpoints.
pub fn chips_to_watch(
    desc: &Value,
    hw: &Value,
    find: &dyn Fn(&str) -> Option<Endpoint>,
    simulated: &dyn Fn(&str) -> bool,
    dir: &Path,
    printer: Value,
) -> Vec<Watched> {
    let mut out = Vec::new();
    for c in desc["mcus"].as_array().into_iter().flatten() {
        let Some(name) = c["name"].as_str() else { continue };
        if simulated(name) {
            continue;
        }
        let Some(endpoint) = find(&format!("{name}-qmp")) else { continue };
        let family = c["family"].as_str().unwrap_or("").to_string();
        let klipper_name = c["cfg_name"]
            .as_str()
            .unwrap_or(match name {
                "nozzle" => "nozzle_mcu",
                "bed" => "leveling_mcu",
                n => n,
            })
            .to_string();
        let board = hw["boards"]
            .as_array()
            .into_iter()
            .flatten()
            .find(|b| b["chips"].as_array().into_iter().flatten().any(|k| k["id"] == name))
            .and_then(|b| b["name"].as_str().map(str::to_string).or_else(|| b["id"].as_str().map(board_words)));
        let package = c["firmware"].as_str().filter(|f| !f.is_empty()).map(|f| dir.join("fw").join(f));
        out.push(Watched {
            rp2040: family.starts_with("rp2040"),
            chip: Chip { name: name.to_string(), klipper_name, family, board, printer: printer.clone() },
            endpoint,
            package,
        });
    }
    out
}

#[cfg(test)]
mod tests;
