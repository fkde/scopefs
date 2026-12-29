use serde::{Deserialize, Serialize};
use std::io::Read;
use std::path::PathBuf;
pub const DEFAULTS: [&str; 8] = [
    "**/.env*",
    "**/.git",
    "**/.ssh",
    "**/*.pem",
    "**/*.key",
    "**/id_rsa",
    "**/*.p12",
    "**/.npmrc",
];
pub const RIGHTS: [&str; 5] = ["visible", "read", "write", "create", "delete"];
pub const V: usize = 0;
pub const R: usize = 1;
pub const W: usize = 2;
pub const C: usize = 3;
pub const D: usize = 4;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, Default)]
#[serde(rename_all = "snake_case")]
pub enum Mode {
    #[default]
    ReadOnly,
    Direct,
}
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, Default)]
#[serde(rename_all = "lowercase")]
pub enum Right {
    #[default]
    Inherit,
    Allow,
    Deny,
}
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Scope {
    #[serde(rename = "self")]
    Node,
    Subtree,
}
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Rule {
    pub path: String,
    pub scope: Scope,
    #[serde(default)]
    pub visible: Right,
    #[serde(default)]
    pub read: Right,
    #[serde(default)]
    pub write: Right,
    #[serde(default)]
    pub create: Right,
    #[serde(default)]
    pub delete: Right,
}
impl Rule {
    pub fn rights(&self) -> [Right; 5] {
        [
            self.visible,
            self.read,
            self.write,
            self.create,
            self.delete,
        ]
    }
}
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Profile {
    pub schema: u32,
    pub name: String,
    pub source: String,
    #[serde(default)]
    pub mode: Mode,
    #[serde(default)]
    pub exclude: Vec<String>,
    #[serde(default)]
    pub rules: Vec<Rule>,
}
impl Profile {
    pub fn protect(&mut self) {
        for s in DEFAULTS {
            if !self.exclude.iter().any(|e| e == s) {
                self.exclude.push(s.into())
            }
        }
    }
}
#[derive(Debug, Serialize, Deserialize)]
pub struct Saved {
    pub id: String,
    pub revision: u64,
    pub profile: Profile,
}
#[derive(Debug, Serialize, Deserialize)]
pub struct Error {
    pub code: String,
    pub message: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub current_revision: Option<u64>,
}
pub type Result<T> = std::result::Result<T, Error>;
pub fn err(code: &str, msg: impl ToString) -> Error {
    Error {
        code: code.into(),
        message: msg.to_string(),
        current_revision: None,
    }
}
pub fn invalid(msg: impl ToString) -> Error {
    err("INVALID", msg)
}
impl From<std::io::Error> for Error {
    fn from(e: std::io::Error) -> Self {
        err("IO", e)
    }
}
impl From<serde_json::Error> for Error {
    fn from(e: serde_json::Error) -> Self {
        invalid(e)
    }
}
pub fn id() -> Result<String> {
    let mut b = [0u8; 16];
    std::fs::File::open("/dev/urandom")?.read_exact(&mut b)?;
    Ok(format!("{:032x}", u128::from_ne_bytes(b)))
}
pub fn runtime() -> Result<PathBuf> {
    let p = PathBuf::from(
        std::env::var("XDG_RUNTIME_DIR").map_err(|_| invalid("XDG_RUNTIME_DIR fehlt"))?,
    );
    if !p.is_absolute() {
        return Err(invalid("Ungültiges Laufzeitverzeichnis"));
    }
    Ok(p.join("scopefs"))
}

#[derive(Clone, Debug, Eq, Hash, PartialEq)]
pub struct VPath(String);
impl VPath {
    pub fn root() -> Self {
        Self("/".into())
    }
    pub fn valid_name(s: &str) -> bool {
        !s.is_empty() && s.len() <= 255 && !matches!(s, "." | "..") && !s.contains(['\0', '/'])
    }
    pub fn new(s: &str) -> Result<Self> {
        if s != "/"
            && (s.len() > 4095 || !s.starts_with('/') || !s[1..].split('/').all(Self::valid_name))
        {
            return Err(invalid("Ungültiger virtueller Pfad"));
        }
        Ok(Self(s.into()))
    }
    pub fn child(&self, n: &str) -> Result<Self> {
        if !Self::valid_name(n) {
            return Err(invalid("Ungültiger Name"));
        }
        Self::new(&format!("{}/{}", self.0.trim_end_matches('/'), n))
    }
    pub fn path(&self) -> &str {
        &self.0
    }
    pub fn relative(&self) -> &str {
        &self.0[1..]
    }
    /// The root, every directory above this path and finally the path itself.
    pub fn chain(&self) -> impl DoubleEndedIterator<Item = &str> {
        let above = self.0[1..]
            .match_indices('/')
            .map(|(i, _)| &self.0[..i + 1]);
        let own = (self.0.len() > 1).then_some(self.0.as_str());
        std::iter::once("/").chain(above).chain(own)
    }
}
#[test]
fn syntax() {
    for p in ["a", "", "//", "/../file", "/./x", "/a/", "/x\0", "/a//b"] {
        assert!(VPath::new(p).is_err())
    }
    assert!(VPath::root().child("a/b").is_err());
    let chain = |p| VPath::new(p).unwrap().chain().collect::<Vec<_>>().join(" ");
    assert_eq!(chain("/"), "/");
    assert_eq!(chain("/a"), "/ /a");
    assert_eq!(chain("/a/bc/d"), "/ /a /a/bc /a/bc/d");
}
