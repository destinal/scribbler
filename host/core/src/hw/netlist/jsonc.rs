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
    /// where every value is in the text: path -> its first byte and the byte after its last
    pub spans: HashMap<String, (usize, usize)>,
    /// for every object: path -> where a further member would go (the byte after its last
    /// member's value, or after its `{`), and whether it has none yet
    pub members: HashMap<String, (usize, bool)>,
    /// the same for every array: where a further item would go, and whether it has none yet
    pub arrays: HashMap<String, (usize, bool)>,
    /// where every member's name is in the text: path -> the first byte of its quoted key and the byte after it
    pub keys: HashMap<String, (usize, usize)>,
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
    spans: HashMap<String, (usize, usize)>,
    members: HashMap<String, (usize, bool)>,
    arrays: HashMap<String, (usize, bool)>,
    keys: HashMap<String, (usize, usize)>,
}

pub fn parse(text: &str) -> Result<Doc, SyntaxError> {
    let mut r = Reader {
        s: text.as_bytes(),
        at: 0,
        lines: HashMap::new(),
        spans: HashMap::new(),
        members: HashMap::new(),
        arrays: HashMap::new(),
        keys: HashMap::new(),
    };
    r.space();
    r.lines.insert(String::new(), r.line());
    let value = r.value("")?;
    r.space();
    if r.at < r.s.len() {
        return Err(r.error("something after the end of the file's value"));
    }
    Ok(Doc { value, lines: r.lines, spans: r.spans, members: r.members, arrays: r.arrays, keys: r.keys })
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
        let start = self.at;
        let v = self.value_at(path)?;
        self.spans.insert(path.to_string(), (start, self.at));
        Ok(v)
    }

    fn value_at(&mut self, path: &str) -> Result<Value, SyntaxError> {
        match self.peek() {
            None => Err(self.error("the file ends where a value should be")),
            Some(b'{') => {
                self.at += 1;
                let mut o = Map::new();
                self.members.insert(path.to_string(), (self.at, true));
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
                    let key_from = self.at;
                    let key = self.string()?;
                    let sub = if path.is_empty() { key.clone() } else { format!("{path}.{key}") };
                    self.keys.insert(sub.clone(), (key_from, self.at));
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
                    self.members.insert(path.to_string(), (self.at, false));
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
                self.arrays.insert(path.to_string(), (self.at, true));
                loop {
                    self.space();
                    if self.peek() == Some(b']') {
                        self.at += 1;
                        return Ok(Value::Array(a));
                    }
                    let sub = format!("{path}[{}]", a.len());
                    self.lines.insert(sub.clone(), self.line());
                    a.push(self.value(&sub)?);
                    self.arrays.insert(path.to_string(), (self.at, false));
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
                        Err(self.error(&format!(
                            "\"{}\" is not a value (a text needs quotes)",
                            if token.is_empty() { (self.s[start] as char).to_string() } else { token.to_string() }
                        )))
                    }
                }
            }
        }
    }
}

/// One value on one line: `{"is": "motor/stepper", "on": "main.X_MOTOR"}`.
pub fn compact(v: &Value) -> String {
    match v {
        Value::Array(a) => format!("[{}]", a.iter().map(compact).collect::<Vec<_>>().join(", ")),
        Value::Object(o) => {
            format!("{{{}}}", o.iter().map(|(k, x)| format!("{}: {}", Value::String(k.clone()), compact(x))).collect::<Vec<_>>().join(", "))
        }
        other => other.to_string(),
    }
}

/// The value at a path of a file's value ("boards.main.chips.mcu.run", "nets[0].join[1]"); Null where there is none.
pub fn at<'a>(value: &'a Value, path: &str) -> &'a Value {
    static NONE: Value = Value::Null;
    let mut v = value;
    for word in path.split('.').filter(|k| !k.is_empty()) {
        let mut parts = word.split('[');
        let name = parts.next().unwrap_or("");
        if !name.is_empty() {
            v = match v.get(name) {
                Some(x) => x,
                None => return &NONE,
            };
        }
        for index in parts {
            v = match index.trim_end_matches(']').parse::<usize>().ok().and_then(|i| v.get(i)) {
                Some(x) => x,
                None => return &NONE,
            };
        }
    }
    v
}

/// The text with ONE value changed in place: every other byte - comments, spacing, the order -
/// stays as it was written. A value that is there is replaced where it stands; one that is not
/// is added as the last member of the object it belongs in (after that object's last value, so
/// before a comment that ends its line), and objects on the way that are missing are made with
/// it. Err: why not (the text does not read, or something on the way is not an object).
pub fn set(text: &str, path: &str, value: &Value) -> Result<String, String> {
    let doc = parse(text).map_err(|e| format!("line {}: {}", e.line, e.what))?;
    let out = if let Some((from, to)) = doc.spans.get(path) {
        format!("{}{}{}", &text[..*from], compact(value), &text[*to..])
    } else {
        let (parent, key) = path.rsplit_once('.').unwrap_or(("", path));
        if key.is_empty() || key.contains('[') {
            return Err(format!("\"{path}\" is not the path of a named value"));
        }
        match doc.members.get(parent) {
            Some((pos, empty)) => format!(
                "{}{}{}: {}{}",
                &text[..*pos],
                if *empty { "" } else { ", " },
                Value::String(key.to_string()),
                compact(value),
                &text[*pos..]
            ),
            None if doc.spans.contains_key(parent) || parent.is_empty() => {
                return Err(format!("\"{parent}\" is not an object ({{ ... }}): \"{key}\" cannot be set in it"))
            }
            None => {
                let mut o = Map::new();
                o.insert(key.to_string(), value.clone());
                return set(text, parent, &Value::Object(o));
            }
        }
    };
    // (never hand back a text that does not read, or reads as something else)
    match parse(&out) {
        Ok(d) if at(&d.value, path) == value => Ok(out),
        _ => Err(format!("\"{path}\" could not be set in place")),
    }
}

/// The blanks a line begins with: the line that byte `at` of the text is on.
fn indent_at(text: &str, at: usize) -> &str {
    let start = text[..at].rfind('\n').map(|i| i + 1).unwrap_or(0);
    let line = &text[start..];
    &line[..line.len() - line.trim_start_matches([' ', '\t']).len()]
}

/// `new` as a further item or member after the one that ends at `pos`, on a line of its own
/// with `indent`: the comma goes right after that one, the new line after whatever comment
/// ends its line (which so stays with what it was written beside).
fn on_next_line(text: &str, pos: usize, indent: &str, new: &str) -> String {
    let end = text[pos..].find('\n').map(|i| pos + i).unwrap_or(text.len());
    let rest = text[pos..end].trim();
    if rest.is_empty() || rest.starts_with("//") {
        format!("{},{}\n{indent}{new}{}", &text[..pos], &text[pos..end], &text[end..])
    } else {
        format!("{},\n{indent}{new}{}", &text[..pos], &text[pos..])
    }
}

/// The text with one more item at the end of a list, in place (every other byte stays): on a
/// line of its own where the list's items have theirs, else after the last item on its line. A
/// list that is not there is made with the item - as a member on a line of its own where the
/// object's members have theirs.
pub fn append(text: &str, path: &str, value: &Value) -> Result<String, String> {
    let doc = parse(text).map_err(|e| format!("line {}: {}", e.line, e.what))?;
    let out = match doc.arrays.get(path) {
        Some((pos, empty)) => {
            let n = at(&doc.value, path).as_array().map(Vec::len).unwrap_or(0);
            let own_line = !*empty
                && doc.spans.get(&format!("{path}[{}]", n - 1)).is_some_and(|(from, _)| {
                    // (the last item begins its line: so will the new one)
                    text[..*from].rfind('\n').is_some_and(|nl| text[nl + 1..*from].trim().is_empty())
                });
            if own_line {
                let (from, _) = doc.spans[&format!("{path}[{}]", n - 1)];
                on_next_line(text, *pos, indent_at(text, from), &compact(value))
            } else {
                format!("{}{}{}{}", &text[..*pos], if *empty { "" } else { ", " }, compact(value), &text[*pos..])
            }
        }
        None if doc.spans.contains_key(path) => return Err(format!("\"{path}\" is not a list ([ ... ])")),
        None => return add_member(text, path, &Value::Array(vec![value.clone()])),
    };
    match parse(&out) {
        Ok(d) if at(&d.value, path).as_array().and_then(|a| a.last()) == Some(value) => Ok(out),
        _ => Err(format!("\"{path}\" could not be added to in place")),
    }
}

/// The text without one item of a list ("ack[2]"), in place: the item goes with the comma that
/// belonged to it (and, where it had a line of its own, with that line); every other byte stays.
pub fn remove_item(text: &str, path: &str) -> Result<String, String> {
    let doc = parse(text).map_err(|e| format!("line {}: {}", e.line, e.what))?;
    let (list, index) = path
        .rsplit_once('[')
        .and_then(|(l, i)| Some((l, i.trim_end_matches(']').parse::<usize>().ok()?)))
        .ok_or_else(|| format!("\"{path}\" is not an item of a list"))?;
    let n = at(&doc.value, list).as_array().map(Vec::len).unwrap_or(0);
    let Some((from, to)) = doc.spans.get(path).copied().filter(|_| index < n) else { return Err(format!("\"{path}\" is not there")) };
    let out = if index + 1 < n {
        // up to where the next item begins
        let (next, _) = doc.spans[&format!("{list}[{}]", index + 1)];
        format!("{}{}", &text[..from], &text[next..])
    } else if index > 0 {
        let (_, before) = doc.spans[&format!("{list}[{}]", index - 1)];
        without_last(text, before, from, to)
    } else {
        format!("{}{}", &text[..from], &text[to..])
    };
    let mut want = at(&doc.value, list).as_array().cloned().unwrap_or_default();
    want.remove(index);
    match parse(&out) {
        Ok(d) if at(&d.value, list).as_array() == Some(&want) => Ok(out),
        _ => Err(format!("\"{path}\" could not be removed in place")),
    }
}

/// The text with a member that is not there yet (`path`: "parts.case_fan"), in place: on a line
/// of its own, after the object's last member, where that one begins its line; else as `set`
/// adds one. Objects on the way that are missing are made. Err where it is there already.
pub fn add_member(text: &str, path: &str, value: &Value) -> Result<String, String> {
    let doc = parse(text).map_err(|e| format!("line {}: {}", e.line, e.what))?;
    if doc.spans.contains_key(path) {
        return Err(format!("\"{path}\" is there already"));
    }
    let (parent, key) = path.rsplit_once('.').unwrap_or(("", path));
    let last = at(&doc.value, parent).as_object().and_then(|o| o.keys().next_back().cloned());
    let (Some((pos, false)), Some(last)) = (doc.members.get(parent), last) else { return set(text, path, value) };
    let last_path = if parent.is_empty() { last } else { format!("{parent}.{last}") };
    let Some((from, _)) = doc.keys.get(&last_path).copied() else { return set(text, path, value) };
    let line_start = text[..from].rfind('\n').map(|i| i + 1).unwrap_or(0);
    if line_start == 0 || !text[line_start..from].trim().is_empty() {
        return set(text, path, value);
    }
    let out = on_next_line(text, *pos, indent_at(text, from), &format!("{}: {}", Value::String(key.to_string()), compact(value)));
    match parse(&out) {
        Ok(d) if at(&d.value, path) == value => Ok(out),
        _ => Err(format!("\"{path}\" could not be added in place")),
    }
}

/// What is removed with the last of several items or members: the comma after the one before
/// (`before`: where that one ends), and the thing itself (`from..to`) - with its line where it
/// has one. A comment that ends the line of the one before stays with it.
fn without_last(text: &str, before: usize, from: usize, to: usize) -> String {
    let between = &text[before..from];
    match between.find(',') {
        Some(_) if between.trim() == "," => format!("{}{}", &text[..before], &text[to..]),
        Some(comma) => {
            let line = text[..from].rfind('\n').filter(|nl| text[nl + 1..from].trim().is_empty() && *nl > before + comma).unwrap_or(from);
            format!("{}{}{}", &text[..before + comma], &text[before + comma + 1..line], &text[to..])
        }
        None => format!("{}{}", &text[..before], &text[to..]),
    }
}

/// The text without one member ("parts.case_fan"), in place: it goes with its comma and, where
/// it had a line of its own, with that line; every other byte stays.
pub fn remove_member(text: &str, path: &str) -> Result<String, String> {
    let doc = parse(text).map_err(|e| format!("line {}: {}", e.line, e.what))?;
    let (parent, key) = path.rsplit_once('.').unwrap_or(("", path));
    let (Some((from, _)), Some((_, to))) = (doc.keys.get(path).copied(), doc.spans.get(path).copied()) else {
        return Err(format!("\"{path}\" is not there"));
    };
    let names: Vec<String> = at(&doc.value, parent).as_object().map(|o| o.keys().cloned().collect()).unwrap_or_default();
    let index = names.iter().position(|k| k == key).ok_or_else(|| format!("\"{path}\" is not there"))?;
    let sub = |k: &str| if parent.is_empty() { k.to_string() } else { format!("{parent}.{k}") };
    let out = if index + 1 < names.len() {
        // up to where the next member begins; a member with a line of its own goes with its line
        let (next, _) = doc.keys[&sub(&names[index + 1])];
        format!("{}{}", &text[..from], &text[next..])
    } else if index > 0 {
        let (_, before) = doc.spans[&sub(&names[index - 1])];
        without_last(text, before, from, to)
    } else {
        format!("{}{}", &text[..from], &text[to..])
    };
    let mut want = at(&doc.value, parent).clone();
    if let Some(o) = want.as_object_mut() {
        o.shift_remove(key);
    }
    match parse(&out) {
        Ok(d) if at(&d.value, parent) == &want => Ok(out),
        _ => Err(format!("\"{path}\" could not be removed in place")),
    }
}

/// The text with one member's name changed, in place: its value and its place stay.
pub fn rename_member(text: &str, path: &str, new: &str) -> Result<String, String> {
    let doc = parse(text).map_err(|e| format!("line {}: {}", e.line, e.what))?;
    let (parent, _) = path.rsplit_once('.').unwrap_or(("", path));
    let Some((from, to)) = doc.keys.get(path).copied() else { return Err(format!("\"{path}\" is not there")) };
    if at(&doc.value, parent).get(new).is_some() {
        return Err(format!("\"{new}\" is there already"));
    }
    let out = format!("{}{}{}", &text[..from], Value::String(new.to_string()), &text[to..]);
    parse(&out).map(|_| out).map_err(|e| format!("line {}: {}", e.line, e.what))
}
