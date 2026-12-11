//! The board's end of the USB cable to a chip's emulator (qemu/hw/arm/usb_chip_link.h): a small USB
//! host that enumerates the chip's device as a computer would, then carries bytes over its CDC-ACM
//! data endpoints. For a chip running alone (`runner::alone`), whose firmware speaks USB: what a
//! Klipper host on a computer would see as /dev/ttyACM0. tools/usb_chip_host.py is the same in Python.
//!
//! The messages on the cable, both ways: type, endpoint, the length of what follows (two bytes, low
//! first), that many bytes. The host sends events ('R' reset, 'S' SETUP, 'O' an OUT packet, 'I' the
//! offered IN packet taken); the chip says whether its port is alive ('A', 'D') and what each endpoint
//! would answer ('E': generation, events seen, OUT, IN, the IN packet). A state that has not seen every
//! event sent to its endpoint is out of date and ignored.

use anyhow::{anyhow, bail, Result};
use std::collections::HashMap;
use std::io::Write;
use std::time::{Duration, Instant};

pub const NAK: u8 = 0;
pub const VALID: u8 = 1;
pub const STALL: u8 = 2;
const HEADER: usize = 4;
const MAX_PACKET: usize = 64;
const MAX_BODY: usize = 5 + MAX_PACKET;

/// One message on the cable.
pub fn message(kind: u8, ep: u8, body: &[u8]) -> Vec<u8> {
    let mut m = vec![kind, ep, body.len() as u8, (body.len() >> 8) as u8];
    m.extend_from_slice(body);
    m
}

/// The receiving end: bytes in, whole messages out.
#[derive(Default)]
pub struct Parser {
    buf: Vec<u8>,
    /// what is left of a message too long to be one of ours
    skip: usize,
}

impl Parser {
    /// The messages the bytes complete: (type, endpoint, body).
    pub fn feed(&mut self, mut data: &[u8]) -> Vec<(u8, u8, Vec<u8>)> {
        let mut out = Vec::new();
        while let Some((&b, rest)) = data.split_first() {
            if self.skip > 0 {
                let n = self.skip.min(data.len());
                self.skip -= n;
                data = &data[n..];
                continue;
            }
            data = rest;
            self.buf.push(b);
            if self.buf.len() >= HEADER {
                let want = self.buf[2] as usize | (self.buf[3] as usize) << 8;
                if want > MAX_BODY {
                    self.skip = want;
                    self.buf.clear();
                } else if self.buf.len() == HEADER + want {
                    out.push((self.buf[0], self.buf[1], self.buf[HEADER..].to_vec()));
                    self.buf.clear();
                }
            }
        }
        out
    }
}

/// What an endpoint would answer, as the chip last said (`known`: said since the last event sent to it).
#[derive(Clone, Default)]
struct Ep {
    known: bool,
    out: u8,
    inn: u8,
    data: Vec<u8>,
}

/// Where the chip's messages come from while the host waits for an answer: the bytes that came
/// within the time given (none: nothing came); an error when the cable is gone.
pub type Source<'a> = &'a mut dyn FnMut(Duration) -> Result<Vec<u8>>;

pub struct Host<W: Write> {
    w: W,
    parser: Parser,
    /// the chip's USB port is alive (plugged in)
    pub alive: bool,
    /// it went away since the last enumeration (the chip was reset): to be enumerated again
    pub unplugged: bool,
    gen: u8,
    eps: HashMap<u8, Ep>,
    sent: HashMap<u8, u16>,
    mps0: usize,
    pub bulk_in: Option<u8>,
    pub bulk_out: Option<u8>,
    out_size: usize,
    /// the device as enumerated: "1d50:614e Klipper stm32f446xx (serial ...)"
    pub device: String,
}

impl<W: Write> Host<W> {
    pub fn new(w: W) -> Self {
        Host {
            w,
            parser: Parser::default(),
            alive: false,
            unplugged: false,
            gen: 0,
            eps: HashMap::new(),
            sent: HashMap::new(),
            mps0: 8,
            bulk_in: None,
            bulk_out: None,
            out_size: MAX_PACKET,
            device: String::new(),
        }
    }

    fn send(&mut self, kind: u8, ep: u8, body: &[u8]) -> Result<()> {
        if kind != b'R' {
            let n = self.sent.entry(ep).or_insert(0);
            *n = n.wrapping_add(1);
            self.eps.insert(ep, Ep::default());
        }
        self.w.write_all(&message(kind, ep, body))?;
        Ok(())
    }

    /// Takes what came from the chip.
    pub fn feed(&mut self, data: &[u8]) {
        for (kind, ep, body) in self.parser.feed(data) {
            match kind {
                b'A' => self.alive = true,
                b'D' => {
                    self.alive = false;
                    self.unplugged = true;
                }
                b'E' if body.len() >= 5
                    && body[0] == self.gen
                    && u16::from_le_bytes([body[1], body[2]]) == *self.sent.get(&ep).unwrap_or(&0) =>
                {
                    self.eps.insert(ep, Ep { known: true, out: body[3], inn: body[4], data: body[5..].to_vec() });
                }
                _ => {}
            }
        }
    }

    fn pump(&mut self, src: Source, wait: Duration) -> Result<()> {
        let data = src(wait)?;
        self.feed(&data);
        Ok(())
    }

    /// Until endpoint `ep` says what an OUT (`out`) or an IN gets, and it is not NAK: that answer.
    fn wait(&mut self, ep: u8, out: bool, src: Source, limit: Duration) -> Result<Ep> {
        let until = Instant::now() + limit;
        loop {
            if let Some(e) = self.eps.get(&ep).filter(|e| e.known && if out { e.out } else { e.inn } != NAK) {
                return Ok(e.clone());
            }
            if Instant::now() > until {
                bail!("USB endpoint {ep}: no answer to an {}", if out { "OUT" } else { "IN" });
            }
            self.pump(src, Duration::from_millis(2))?;
        }
    }

    /// A control transfer on endpoint 0 (bmRequestType, bRequest, wValue, wIndex); what came back (an IN request).
    pub fn control(
        &mut self,
        (rtype, request, value, index): (u8, u8, u16, u16),
        length: u16,
        data: &[u8],
        src: Source,
    ) -> Result<Vec<u8>> {
        let limit = Duration::from_secs(2);
        let len = if rtype & 0x80 != 0 { length } else { data.len() as u16 };
        let mut setup = vec![rtype, request];
        for v in [value, index, len] {
            setup.extend_from_slice(&v.to_le_bytes());
        }
        self.send(b'S', 0, &setup)?;
        let mut got = Vec::new();
        let stalled = |what: &str| anyhow!("USB request {rtype:02x} {request:02x}: {what}stalled");
        if rtype & 0x80 != 0 && length > 0 {
            loop {
                let e = self.wait(0, false, src, limit)?;
                if e.inn == STALL {
                    return Err(stalled(""));
                }
                // (the device descriptor's first packet says how long endpoint 0's packets are)
                if got.is_empty() && request == 6 && value >> 8 == 1 && e.data.len() >= 8 {
                    self.mps0 = (e.data[7] as usize).max(8);
                }
                got.extend_from_slice(&e.data);
                self.send(b'I', 0, &[])?;
                if e.data.len() < self.mps0 || got.len() >= length as usize {
                    break;
                }
            }
            if self.wait(0, true, src, limit)?.out == STALL {
                return Err(stalled("status "));
            }
            self.send(b'O', 0, &[])?;
        } else {
            for piece in data.chunks(self.mps0) {
                if self.wait(0, true, src, limit)?.out == STALL {
                    return Err(stalled("data "));
                }
                self.send(b'O', 0, piece)?;
            }
            if self.wait(0, false, src, limit)?.inn == STALL {
                return Err(stalled(""));
            }
            self.send(b'I', 0, &[])?;
        }
        self.pump(src, Duration::from_millis(2))?;
        got.truncate(length as usize);
        Ok(got)
    }

    fn string(&mut self, n: u8, src: Source) -> Result<String> {
        if n == 0 {
            return Ok(String::new());
        }
        let d = self.control((0x80, 6, 0x0300 | n as u16, 0x0409), 255, &[], src)?;
        let end = (d.first().copied().unwrap_or(0) as usize).min(d.len());
        let units: Vec<u16> = d.get(2..end).unwrap_or(&[]).chunks_exact(2).map(|c| u16::from_le_bytes([c[0], c[1]])).collect();
        Ok(String::from_utf16_lossy(&units))
    }

    /// Waits (up to `limit`) for the port to be alive, then enumerates the device as a computer's
    /// kernel does: reset, descriptors, address, configuration, and what cdc-acm does when the
    /// port is opened (line coding 250000 8N1, DTR and RTS).
    pub fn enumerate(&mut self, src: Source, limit: Duration) -> Result<()> {
        let until = Instant::now() + limit;
        while !self.alive {
            if Instant::now() > until {
                bail!("the chip's USB port never came alive");
            }
            self.pump(src, Duration::from_millis(50))?;
        }
        self.unplugged = false;
        self.gen = self.gen.wrapping_add(1);
        self.eps.clear();
        self.sent.clear();
        self.send(b'R', 0, &[self.gen])?;
        // (a host waits a moment after the reset before its first request)
        let settle = Instant::now() + Duration::from_millis(50);
        while Instant::now() < settle {
            self.pump(src, Duration::from_millis(10))?;
        }
        let d = self.control((0x80, 6, 0x0100, 0), 18, &[], src)?;
        if d.len() < 18 {
            bail!("the device descriptor has {} bytes", d.len());
        }
        let word = |at: usize| u16::from_le_bytes([d[at], d[at + 1]]);
        let (vid, pid, (manufacturer, product, serial)) = (word(8), word(10), (d[14], d[15], d[16]));
        self.control((0x00, 5, 1, 0), 0, &[], src)?; // SET_ADDRESS
        self.pump(src, Duration::from_millis(10))?;
        let names = [self.string(manufacturer, src)?, self.string(product, src)?, self.string(serial, src)?];
        let head = self.control((0x80, 6, 0x0200, 0), 9, &[], src)?;
        if head.len() < 9 {
            bail!("the configuration descriptor has {} bytes", head.len());
        }
        let c = self.control((0x80, 6, 0x0200, 0), u16::from_le_bytes([head[2], head[3]]), &[], src)?;
        let (bulk_in, bulk_out) = bulk_endpoints(&c);
        let (Some((bulk_in, _)), Some((bulk_out, out_size))) = (bulk_in, bulk_out) else {
            bail!("the device has no pair of bulk endpoints: it isn't a USB serial (CDC-ACM) device");
        };
        self.bulk_in = Some(bulk_in);
        self.bulk_out = Some(bulk_out);
        self.out_size = out_size.clamp(8, MAX_PACKET);
        self.control((0x00, 9, c[5] as u16, 0), 0, &[], src)?; // SET_CONFIGURATION
        self.control((0x21, 0x20, 0, 0), 0, &[0x90, 0xd0, 0x03, 0x00, 0, 0, 8], src)?; // SET_LINE_CODING 250000 8N1
        self.control((0x21, 0x22, 3, 0), 0, &[], src)?; // SET_CONTROL_LINE_STATE: DTR, RTS
        self.pump(src, Duration::from_millis(10))?;
        let names: Vec<&str> = names.iter().map(String::as_str).filter(|n| !n.is_empty()).collect();
        self.device = format!("{vid:04x}:{pid:04x} {}", names.join(" "));
        Ok(())
    }

    /// What the chip offers on its bulk IN endpoint, taken (none: nothing offered just now).
    pub fn take_in(&mut self) -> Result<Option<Vec<u8>>> {
        let Some(ep) = self.bulk_in else { return Ok(None) };
        match self.eps.get(&ep) {
            Some(e) if e.known && e.inn == VALID => {
                let data = e.data.clone();
                self.send(b'I', ep, &[])?;
                Ok(Some(data))
            }
            _ => Ok(None),
        }
    }

    /// Sends what the bulk OUT endpoint takes now from the front of `queue` (one packet at most:
    /// the next waits for the chip's next state). An error if the endpoint stalls.
    pub fn give_out(&mut self, queue: &mut Vec<u8>) -> Result<()> {
        let Some(ep) = self.bulk_out else { return Ok(()) };
        if queue.is_empty() {
            return Ok(());
        }
        match self.eps.get(&ep).filter(|e| e.known).map(|e| e.out) {
            Some(VALID) => {
                let n = queue.len().min(self.out_size);
                let piece: Vec<u8> = queue.drain(..n).collect();
                self.send(b'O', ep, &piece)
            }
            Some(STALL) => bail!("the chip's bulk OUT endpoint stalled"),
            _ => Ok(()),
        }
    }
}

/// A bulk endpoint: its number and packet size.
type Bulk = Option<(u8, usize)>;

/// The first bulk IN and bulk OUT endpoints of a configuration descriptor.
fn bulk_endpoints(c: &[u8]) -> (Bulk, Bulk) {
    let (mut inn, mut out) = (None, None);
    let mut at = 0;
    while at + 2 <= c.len() && c[at] != 0 {
        let (len, kind) = (c[at] as usize, c[at + 1]);
        if kind == 5 && at + 6 <= c.len() && c[at + 3] & 3 == 2 {
            let (addr, size) = (c[at + 2], c[at + 4] as usize | (c[at + 5] as usize) << 8);
            if addr & 0x80 != 0 {
                inn = inn.or(Some((addr & 15, size)));
            } else {
                out = out.or(Some((addr & 15, size)));
            }
        }
        at += len;
    }
    (inn, out)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::mpsc;

    #[test]
    fn messages_are_parsed_across_reads_and_long_ones_are_skipped() {
        let mut p = Parser::default();
        let mut all = message(b'A', 0, &[]);
        all.extend(message(b'E', 2, &[1, 3, 0, 1, 0]));
        assert_eq!(p.feed(&all[..3]), vec![]);
        assert_eq!(p.feed(&all[3..6]), vec![(b'A', 0, vec![])]);
        assert_eq!(p.feed(&all[6..]), vec![(b'E', 2, vec![1, 3, 0, 1, 0])]);
        // a message longer than any of ours is passed over whole
        let mut long = vec![b'X', 0, 200, 0];
        long.extend([7u8; 200]);
        long.extend(message(b'D', 0, &[]));
        assert_eq!(p.feed(&long), vec![(b'D', 0, vec![])]);
    }

    #[test]
    fn bulk_endpoints_are_found_in_a_cdc_configuration() {
        // Klipper's usb_cdc.c: interface 0 (an interrupt IN, 0x83), interface 1 (bulk OUT 0x02, bulk IN 0x81)
        let c = [
            9, 2, 67, 0, 2, 1, 0, 0xc0, 50, // configuration
            9, 4, 0, 0, 1, 2, 2, 1, 0, // interface 0
            5, 0x24, 0, 0x10, 1, 4, 0x24, 2, 2, 5, 0x24, 6, 0, 1, 5, 0x24, 1, 0, 1, // functional descriptors
            7, 5, 0x83, 3, 8, 0, 255, // interrupt IN
            9, 4, 1, 0, 2, 0x0a, 0, 0, 0, // interface 1
            7, 5, 0x02, 2, 64, 0, 0, // bulk OUT
            7, 5, 0x81, 2, 64, 0, 0, // bulk IN
        ];
        assert_eq!(bulk_endpoints(&c), (Some((1, 64)), Some((2, 64))));
        assert_eq!(bulk_endpoints(&c[..18]), (None, None));
    }

    /// A USB serial device on the far end of the cable, as the chip's controller behaves: it answers
    /// each event with the endpoint's next state, and echoes what comes on bulk OUT on bulk IN.
    struct Device {
        gen: u8,
        seen: HashMap<u8, u16>,
        /// endpoint 0's answer to the current request, in packets still to go
        reply: Vec<Vec<u8>>,
        echo: Vec<Vec<u8>>,
        requests: Vec<(u8, u8)>,
    }

    impl Device {
        fn state(&self, ep: u8, out: u8, inn: u8, data: &[u8]) -> Vec<u8> {
            let s = self.seen.get(&ep).copied().unwrap_or(0).to_le_bytes();
            let mut body = vec![self.gen, s[0], s[1], out, inn];
            body.extend_from_slice(data);
            message(b'E', ep, &body)
        }

        fn ep0(&self) -> Vec<u8> {
            match self.reply.first() {
                Some(p) => self.state(0, NAK, VALID, p),
                None => self.state(0, VALID, VALID, &[]),
            }
        }

        fn bulk_in(&self) -> Vec<u8> {
            match self.echo.first() {
                Some(p) => self.state(1, NAK, VALID, p),
                None => self.state(1, NAK, NAK, &[]),
            }
        }

        /// What the device says after an event from the host.
        fn event(&mut self, kind: u8, ep: u8, body: &[u8]) -> Vec<u8> {
            if kind == b'R' {
                self.gen = body[0];
                self.seen.clear();
                return [self.ep0(), self.state(2, VALID, NAK, &[]), self.bulk_in()].concat();
            }
            *self.seen.entry(ep).or_insert(0) += 1;
            match (kind, ep) {
                (b'S', 0) => {
                    let (rtype, request, value) = (body[0], body[1], u16::from_le_bytes([body[2], body[3]]));
                    self.requests.push((rtype, request));
                    let whole: Vec<u8> = match (request, value >> 8) {
                        (6, 1) => vec![18, 1, 0, 2, 2, 0, 0, 64, 0x50, 0x1d, 0x4e, 0x61, 0, 1, 1, 2, 0, 1],
                        (6, 2) => {
                            let c = vec![
                                9, 2, 32, 0, 1, 1, 0, 0xc0, 50, 9, 4, 1, 0, 2, 0x0a, 0, 0, 0, 7, 5, 2, 2, 64, 0, 0, 7, 5, 0x81, 2, 64, 0, 0,
                            ];
                            c[..(u16::from_le_bytes([body[6], body[7]]) as usize).min(c.len())].to_vec()
                        }
                        (6, 3) => {
                            let text: Vec<u8> = if value & 0xff == 1 { "Klipper" } else { "stm32f446xx" }
                                .encode_utf16()
                                .flat_map(|u| u.to_le_bytes())
                                .collect();
                            [vec![2 + text.len() as u8, 3], text].concat()
                        }
                        _ => Vec::new(),
                    };
                    self.reply = whole.chunks(64).map(<[u8]>::to_vec).collect();
                    self.ep0()
                }
                (b'I', 0) => {
                    if !self.reply.is_empty() {
                        self.reply.remove(0);
                    }
                    self.ep0()
                }
                (b'O', 0) => self.ep0(),
                (b'O', 2) => {
                    self.echo.push(body.to_vec());
                    [self.state(2, VALID, NAK, &[]), self.bulk_in()].concat()
                }
                (b'I', 1) => {
                    self.echo.remove(0);
                    self.bulk_in()
                }
                _ => Vec::new(),
            }
        }
    }

    #[test]
    fn a_usb_serial_device_is_enumerated_and_carries_bytes() {
        let (tx, rx) = mpsc::channel::<Vec<u8>>();
        struct Wire(mpsc::Sender<Vec<u8>>);
        impl Write for Wire {
            fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
                self.0.send(b.to_vec()).map_err(std::io::Error::other)?;
                Ok(b.len())
            }
            fn flush(&mut self) -> std::io::Result<()> {
                Ok(())
            }
        }
        let mut host = Host::new(Wire(tx));
        let dev = std::cell::RefCell::new(Device { gen: 0, seen: HashMap::new(), reply: vec![], echo: vec![], requests: vec![] });
        let mut parser = Parser::default();
        let mut first = Some(message(b'A', 0, &[]));
        // the device answers whatever the host has sent so far
        let mut src = |_: Duration| -> Result<Vec<u8>> {
            let mut out = first.take().unwrap_or_default();
            while let Ok(b) = rx.try_recv() {
                for (k, ep, body) in parser.feed(&b) {
                    out.extend(dev.borrow_mut().event(k, ep, &body));
                }
            }
            Ok(out)
        };
        host.enumerate(&mut src, Duration::from_secs(1)).unwrap();
        assert_eq!(host.device, "1d50:614e Klipper stm32f446xx");
        assert_eq!((host.bulk_in, host.bulk_out), (Some(1), Some(2)));
        // SET_ADDRESS, SET_CONFIGURATION, SET_LINE_CODING and SET_CONTROL_LINE_STATE among the requests
        let reqs = dev.borrow().requests.clone();
        for r in [(0x00, 5), (0x00, 9), (0x21, 0x20), (0x21, 0x22)] {
            assert!(reqs.contains(&r), "{r:?} in {reqs:?}");
        }
        // 100 bytes out (two packets) come back on bulk IN
        let mut queue: Vec<u8> = (0..100).collect();
        let mut back = Vec::new();
        for _ in 0..50 {
            host.give_out(&mut queue).unwrap();
            let data = src(Duration::ZERO).unwrap();
            host.feed(&data);
            while let Some(d) = host.take_in().unwrap() {
                back.extend(d);
                let data = src(Duration::ZERO).unwrap();
                host.feed(&data);
            }
        }
        assert_eq!(back, (0..100).collect::<Vec<u8>>());
        // the chip reset: its port goes, and is enumerated anew when it comes back
        host.feed(&message(b'D', 0, &[]));
        assert!(host.unplugged && !host.alive);
    }
}
