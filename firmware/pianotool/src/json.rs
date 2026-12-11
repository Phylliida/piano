//! JSON for the page, written the two ways Python's `json.dumps` writes it
//! in tools/monitor.py: packed, for the stream of events, and one item a
//! line, for `/state`. To the letter, so that the tests can hold this
//! program's answers against the script's.

#[derive(Debug, Clone, PartialEq)]
pub enum Json {
    Null,
    Bool(bool),
    Int(i64),
    Str(String),
    List(Vec<Json>),
    Map(Obj),
}

/// A dict as Python has it: the keys stay in the order they first came in.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct Obj(pub Vec<(String, Json)>);

impl Obj {
    pub fn new() -> Obj {
        Obj(Vec::new())
    }

    pub fn get(&self, name: &str) -> Option<&Json> {
        self.0.iter().find(|(k, _)| k == name).map(|(_, v)| v)
    }

    /// `d[name] = value`: in the old place if the key is there already.
    pub fn set(&mut self, name: &str, value: Json) {
        match self.0.iter_mut().find(|(k, _)| k == name) {
            Some((_, v)) => *v = value,
            None => self.0.push((name.to_string(), value)),
        }
    }

    /// `d.update(other)`
    pub fn update(&mut self, other: Obj) {
        for (name, value) in other.0 {
            self.set(&name, value);
        }
    }

    /// `d == other`: the same keys with the same values, in whatever order.
    pub fn same(&self, other: &Obj) -> bool {
        self.0.len() == other.0.len() && self.0.iter().all(|(k, v)| other.get(k) == Some(v))
    }

    pub fn with(mut self, name: &str, value: Json) -> Obj {
        self.set(name, value);
        self
    }
}

impl Json {
    pub fn int(&self) -> Option<i64> {
        match self {
            Json::Int(n) => Some(*n),
            _ => None,
        }
    }

    pub fn text(s: &str) -> Json {
        Json::Str(s.to_string())
    }

    pub fn texts(lines: &[String]) -> Json {
        Json::List(lines.iter().map(|s| Json::Str(s.clone())).collect())
    }

    /// `json.dumps(x, separators=(",", ":"))`
    pub fn packed(&self) -> String {
        let mut out = String::new();
        self.write(&mut out, None, 0);
        out
    }

    /// `json.dumps(x, indent=1)`
    pub fn spread(&self) -> String {
        let mut out = String::new();
        self.write(&mut out, Some(1), 0);
        out
    }

    fn write(&self, out: &mut String, indent: Option<usize>, depth: usize) {
        let line = |out: &mut String, depth: usize| {
            if let Some(n) = indent {
                out.push('\n');
                out.extend(std::iter::repeat(' ').take(n * depth));
            }
        };
        match self {
            Json::Null => out.push_str("null"),
            Json::Bool(true) => out.push_str("true"),
            Json::Bool(false) => out.push_str("false"),
            Json::Int(n) => out.push_str(&n.to_string()),
            Json::Str(s) => quoted(out, s),
            Json::List(items) if items.is_empty() => out.push_str("[]"),
            Json::Map(items) if items.0.is_empty() => out.push_str("{}"),
            Json::List(items) => {
                out.push('[');
                for (i, item) in items.iter().enumerate() {
                    if i > 0 {
                        out.push(',');
                    }
                    line(out, depth + 1);
                    item.write(out, indent, depth + 1);
                }
                line(out, depth);
                out.push(']');
            }
            Json::Map(items) => {
                out.push('{');
                for (i, (name, item)) in items.0.iter().enumerate() {
                    if i > 0 {
                        out.push(',');
                    }
                    line(out, depth + 1);
                    quoted(out, name);
                    out.push_str(if indent.is_some() { ": " } else { ":" });
                    item.write(out, indent, depth + 1);
                }
                line(out, depth);
                out.push('}');
            }
        }
    }
}

/// A string as `json.dumps` writes one: nothing but printable ASCII.
fn quoted(out: &mut String, s: &str) {
    out.push('"');
    for c in s.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            '\u{8}' => out.push_str("\\b"),
            '\u{c}' => out.push_str("\\f"),
            ' '..='~' => out.push(c),
            _ => {
                let mut pair = [0u16; 2];
                for unit in c.encode_utf16(&mut pair) {
                    out.push_str(&format!("\\u{:04x}", unit));
                }
            }
        }
    }
    out.push('"');
}
