use crate::brec::{Result, invalid};
struct Parser<'a>(&'a str);
impl<'a> Parser<'a> {
    fn trim(&mut self) {
        self.0 = self.0.trim_start_matches([' ', '\t', '\n', '\r']);
    }
    fn eat(&mut self, s: &str) -> bool {
        if let Some(rest) = self.0.strip_prefix(s) {
            self.0 = rest;
            true
        } else {
            false
        }
    }
    fn require(&mut self, s: &str) -> Result<()> {
        if self.eat(s) {
            Ok(())
        } else {
            Err(invalid(format!("expected {s} in header")))
        }
    }
    fn string(&mut self) -> Result<&'a str> {
        self.require("\"")?;
        let start = self.0;
        loop {
            let ch = self
                .0
                .chars()
                .next()
                .ok_or_else(|| invalid("unterminated JSON string"))?;
            self.0 = &self.0[ch.len_utf8()..];
            match ch {
                '"' => return Ok(&start[..start.len() - self.0.len() - 1]),
                '\\' => {
                    if self.eat("u") {
                        for _ in 0..4 {
                            if !self.0.as_bytes().first().is_some_and(u8::is_ascii_hexdigit) {
                                return Err(invalid("invalid Unicode escape"));
                            }
                            self.0 = &self.0[1..]
                        }
                    } else if self
                        .0
                        .starts_with(['"', '\\', '/', 'b', 'f', 'n', 'r', 't'])
                    {
                        self.0 = &self.0[1..]
                    } else {
                        return Err(invalid("bad escape"));
                    }
                }
                '\0'..='\x1f' => return Err(invalid("control character in JSON")),
                _ => {}
            }
        }
    }
    fn digits(&mut self) -> Result<()> {
        let n = self.0.len();
        self.0 = self.0.trim_start_matches(|ch: char| ch.is_ascii_digit());
        if n == self.0.len() {
            return Err(invalid("missing digits"));
        }
        Ok(())
    }
    fn value(&mut self, depth: u8) -> Result<&'a str> {
        if depth > 64 {
            return Err(invalid("header nesting limit"));
        }
        self.trim();
        let start = self.0;
        if self.0.starts_with('"') {
            self.string()?;
        } else if self.0.starts_with(['{', '[']) {
            let obj = self.eat("{");
            if !obj {
                self.require("[")?
            }
            let end = if obj { "}" } else { "]" };
            self.trim();
            if !self.eat(end) {
                loop {
                    self.trim();
                    if obj {
                        self.string()?;
                        self.trim();
                        self.require(":")?;
                    }
                    self.value(depth + 1)?;
                    self.trim();
                    if self.eat(end) {
                        break;
                    }
                    self.require(",")?;
                }
            }
        } else if !(self.eat("true") || self.eat("false") || self.eat("null")) {
            self.eat("-");
            if !self.eat("0") {
                self.digits()?
            }
            if self.eat(".") {
                self.digits()?
            }
            if self.eat("e") || self.eat("E") {
                if !self.eat("+") {
                    self.eat("-");
                }
                self.digits()?
            }
        }
        Ok(&start[..start.len() - self.0.len()])
    }
}
pub fn object(data: &[u8]) -> Result<std::collections::BTreeMap<&str, &str>> {
    let mut p = Parser(std::str::from_utf8(data).map_err(|_| invalid("header encoding"))?);
    p.trim();
    p.require("{")?;
    let mut keys = std::collections::BTreeMap::new();
    loop {
        p.trim();
        let key = p.string()?;
        if key.contains('\\') {
            return Err(invalid("escaped header keys unsupported"));
        }
        p.trim();
        p.require(":")?;
        if keys.insert(key, p.value(0)?).is_some() {
            return Err(invalid("duplicate header key"));
        }
        p.trim();
        if p.eat("}") {
            break;
        }
        p.require(",")?;
    }
    p.trim();
    if !p.0.is_empty() {
        return Err(invalid("trailing JSON"));
    }
    Ok(keys)
}
pub fn validate(data: &[u8]) -> Result<()> {
    let keys = object(data)?;
    for (key, expected) in [("format", "1"), ("bedrockProtocol", "2225")] {
        if keys.get(key) != Some(&expected) {
            return Err(invalid(format!("expected {key}={expected}")));
        }
    }
    if keys.get("midStream").is_some_and(|v| *v != "false") {
        return Err(invalid("mid-stream recording unsupported"));
    }
    Ok(())
}

#[test]
fn header() {
    assert!(validate(br#"{"format":1,"bedrockProtocol":2225,"meta":[true,{"n":-1.2e3}]}"#).is_ok());
    for bad in [
        r#"{"format":true,"bedrockProtocol":2225}"#,
        r#"{"format":1,"bedrockProtocol":2225,"midStream":true}"#,
        r#"{"format":1,"format":1,"bedrockProtocol":2225}"#,
    ] {
        assert!(validate(bad.as_bytes()).is_err())
    }
}
