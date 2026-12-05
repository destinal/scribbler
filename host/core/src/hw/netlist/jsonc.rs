//! JSON with `//` comments, read with the line of every value: a machine file is written by hand,
//! and what is wrong in it is said with the line it is on ("hardware.json:14  parts.stepper_x.on:
//! ..."). The values are serde_json's (keys in the file's order; whole numbers stay whole).

use serde_json::{Map, Value};
use std::collections::HashMap;

/// A file as read: its value and, for every path in it ("parts.stepper_x.on", "nets[0].join[1]";
/// "" is the whole file), the line (from 1) its key - for an array's item, the item - starts on.
#[derive(Debug, Clone, Default)]
pub struct Doc {
    pub value: Value,
    pub lines: HashMap<String, usize>,
}

impl Doc {
    /// The line of a path, or of the nearest thing around it that has one.
    pub fn line(&self, path: &str) -> Option<usize> {
        let mut p = path;
        loop {
            if let Some(l) = self.lines.get(p) {
                return Some(*l);
            }
            let cut = p.rfind(['.', '['])?;
            p = &p[..cut];
        }
    }
}

/// What is wrong with the text itself: (line, what).
#[derive(Debug, Clone, PartialEq)]
pub struct SyntaxError {
    pub line: usize,
    pub what: String,
}

struct Reader<'a> {
    s: &'a [u8],
    at: usize,
    lines: HashMap<String, usize>,
}

pub fn parse(text: &str) -> Result<Doc, SyntaxError> {
    let mut r = Reader { s: text.as_bytes(), at: 0, lines: HashMap::new() };
    r.space();
    r.lines.insert(String::new(), r.line());
    let value = r.value("")?;
    r.space();
    if r.at < r.s.len() {
        return Err(r.error("something after the end of the file's value"));
    }
    Ok(Doc { value, lines: r.lines })
}

impl Reader<'_> {
    fn line(&self) -> usize {
        1 + self.s[..self.at.min(self.s.len())].iter().filter(|b| **b == b'\n').count()
    }

    fn error(&self, what: &str) -> SyntaxError {
        SyntaxError { line: self.line(), what: what.to_string() }
    }

    /// past blanks and `//` comments
    fn space(&mut self) {
        loop {
            while self.at < self.s.len() && self.s[self.at].is_ascii_whitespace() {
                self.at += 1;
            }
            if self.s[self.at.min(self.s.len())..].starts_with(b"//") {
                while self.at < self.s.len() && self.s[self.at] != b'\n' {
                    self.at += 1;
                }
            } else {
                return;
            }
        }
    }

    fn peek(&self) -> Option<u8> {
        self.s.get(self.at).copied()
    }

    fn string(&mut self) -> Result<String, SyntaxError> {
        let start = self.at;
        self.at += 1;
        loop {
            match self.peek() {
                None | Some(b'\n') => {
                    self.at = start;
                    return Err(self.error("a text that does not end (no closing \")"));
                }
                Some(b'\\') => self.at += 2,
                Some(b'"') => {
                    self.at += 1;
                    break;
                }
                Some(_) => self.at += 1,
            }
        }
        let token = std::str::from_utf8(&self.s[start..self.at.min(self.s.len())]).unwrap_or("");
        serde_json::from_str::<String>(token).map_err(|e| {
            self.at = start;
            self.error(&format!("a text that cannot be read ({e})"))
        })
    }

    fn value(&mut self, path: &str) -> Result<Value, SyntaxError> {
        self.space();
        match self.peek() {
            None => Err(self.error("the file ends where a value should be")),
            Some(b'{') => {
                self.at += 1;
                let mut o = Map::new();
                loop {
                    self.space();
                    match self.peek() {
                        Some(b'}') => {
                            self.at += 1;
                            return Ok(Value::Object(o));
                        }
                        Some(b'"') => {}
                        Some(b',') => return Err(self.error("a comma with nothing before it")),
                        _ => return Err(self.error("a name in quotes or } should be here")),
                    }
                    let line = self.line();
                    let key = self.string()?;
                    let sub = if path.is_empty() { key.clone() } else { format!("{path}.{key}") };
                    if o.contains_key(&key) {
                        return Err(SyntaxError { line, what: format!("\"{key}\" is there twice") });
                    }
                    self.lines.insert(sub.clone(), line);
                    self.space();
                    if self.peek() != Some(b':') {
                        return Err(self.error(&format!("a colon should follow \"{key}\"")));
                    }
                    self.at += 1;
                    let v = self.value(&sub)?;
                    o.insert(key, v);
                    self.space();
                    match self.peek() {
                        Some(b',') => self.at += 1,
                        Some(b'}') => {}
                        _ => return Err(self.error("a comma or } should be here (is a comma missing at the end of the line before?)")),
                    }
                }
            }
            Some(b'[') => {
                self.at += 1;
                let mut a = Vec::new();
                loop {
                    self.space();
                    if self.peek() == Some(b']') {
                        self.at += 1;
                        return Ok(Value::Array(a));
                    }
                    let sub = format!("{path}[{}]", a.len());
                    self.lines.insert(sub.clone(), self.line());
                    a.push(self.value(&sub)?);
                    self.space();
                    match self.peek() {
                        Some(b',') => self.at += 1,
                        Some(b']') => {}
                        _ => return Err(self.error("a comma or ] should be here")),
                    }
                }
            }
            Some(b'"') => self.string().map(Value::String),
            Some(_) => {
                let start = self.at;
                while self.peek().is_some_and(|b| b.is_ascii_alphanumeric() || b"+-._".contains(&b)) {
                    self.at += 1;
                }
                let token = std::str::from_utf8(&self.s[start..self.at]).unwrap_or("");
                match serde_json::from_str::<Value>(token) {
                    Ok(v) if !token.is_empty() => Ok(v),
                    _ => {
                        self.at = start;
                        Err(self.error(&format!("\"{}\" is not a value (a text needs quotes)", if token.is_empty() { (self.s[start] as char).to_string() } else { token.to_string() })))
                    }
                }
            }
        }
    }
}
