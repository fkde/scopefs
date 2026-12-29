use globset::{GlobBuilder, GlobSet, GlobSetBuilder};
use scopefs_core::*;
use serde::Serialize;
use std::borrow::Cow;
use std::collections::HashMap;
mod selection;
pub use selection::{Change, Selection};
// Borrowed, since the mounted view decides on every single file operation.
#[derive(Clone, Copy, Debug, Serialize)]
pub struct Decision<'a> {
    pub allowed: bool,
    pub reason: &'static str,
    pub rule_path: Option<&'a str>,
    pub scope: Option<Scope>,
}
fn deny<'a>(reason: &'static str, rule_path: Option<&'a str>) -> Decision<'a> {
    Decision {
        allowed: false,
        reason,
        rule_path,
        scope: None,
    }
}
// globset folds ASCII bytes only. Lowercase non-ASCII letters as well,
// keeping ASCII character ranges such as [A-z] intact.
fn fold_non_ascii(s: &str) -> Cow<'_, str> {
    if s.is_ascii() {
        return Cow::Borrowed(s);
    }
    let mut folded = String::with_capacity(s.len());
    for c in s.chars() {
        if c.is_ascii() {
            folded.push(c);
        } else {
            folded.extend(c.to_lowercase());
        }
    }
    Cow::Owned(folded)
}
pub struct Policy {
    pub mode: Mode,
    nodes: HashMap<String, [Right; 5]>,
    trees: HashMap<String, [Right; 5]>,
    globs: GlobSet,
    original: Option<GlobSet>,
    patterns: Vec<String>,
}
impl Policy {
    pub fn new(p: &Profile) -> Result<Self> {
        if p.schema != 1
            || p.name.trim().is_empty()
            || p.name.len() > 128
            || p.name.chars().any(char::is_control)
            || p.source == "/"
        {
            return Err(invalid("Schema, Profilname oder Quelle ungültig"));
        }
        VPath::new(&p.source)?;
        let mut globs = GlobSetBuilder::new();
        // A negated class can match *less* under case folding. For example,
        // [!a] used to hide A. Never expose a previously excluded path.
        let mut original = p
            .exclude
            .iter()
            .any(|s| !s.is_ascii() || s.contains('['))
            .then(GlobSetBuilder::new);
        if p.exclude.len() > 128 {
            return Err(invalid("Zu viele Ausschlüsse"));
        }
        for (i, s) in p.exclude.iter().enumerate() {
            if s.is_empty()
                || s.len() > 256
                || s.starts_with('!')
                || s.contains("//")
                || s == "/"
                || s.contains('\0')
                || p.exclude[..i].contains(s)
            {
                return Err(invalid("Ausschluss ungültig oder doppelt"));
            }
            // A standalone name matches at every depth. A slash in the
            // middle or at the start anchors a pattern to the project.
            let pattern = s.trim_end_matches('/');
            let glob = if pattern.contains('/') {
                pattern.trim_start_matches('/').to_owned()
            } else {
                format!("**/{pattern}")
            };
            let compile = |pattern: &str, insensitive| {
                GlobBuilder::new(pattern)
                    .case_insensitive(insensitive)
                    .literal_separator(true)
                    .backslash_escape(false)
                    .build()
                    .map_err(invalid)
            };
            if let Some(set) = &mut original {
                set.add(compile(&glob, false)?);
            }
            globs.add(compile(&fold_non_ascii(&glob), true)?);
        }
        let mut policy = Self {
            mode: p.mode,
            nodes: HashMap::new(),
            trees: HashMap::new(),
            patterns: p.exclude.clone(),
            globs: globs.build().map_err(invalid)?,
            original: original.map(|b| b.build()).transpose().map_err(invalid)?,
        };
        for r in &p.rules {
            VPath::new(&r.path)?;
            let map = match r.scope {
                Scope::Node => &mut policy.nodes,
                Scope::Subtree => &mut policy.trees,
            };
            if map.insert(r.path.clone(), r.rights()).is_some() {
                return Err(invalid("Doppelte Regel"));
            }
        }
        Ok(policy)
    }
    pub fn evaluate<'a>(&'a self, path: &'a VPath) -> [Decision<'a>; 5] {
        for target in path.chain().skip(1) {
            if let Some(denied) = self.excluded(target) {
                return [denied; 5];
            }
        }
        self.rules(path)
    }
    /// Same result as `evaluate`, but only for an entry whose directory is
    /// already known to be visible. No directory above it can be excluded.
    pub fn evaluate_child<'a>(&'a self, path: &'a VPath) -> [Decision<'a>; 5] {
        if path.path() != "/" {
            if let Some(denied) = self.excluded(path.path()) {
                return [denied; 5];
            }
        }
        self.rules(path)
    }
    fn excluded(&self, target: &str) -> Option<Decision<'_>> {
        // Most paths match nothing. Collect the matches only to explain one.
        let name = &target[1..];
        let folded = fold_non_ascii(name);
        let first = |set: &GlobSet, path: &str| set.is_match(path).then(|| set.matches(path)[0]);
        let index = first(&self.globs, &folded).or_else(|| first(self.original.as_ref()?, name))?;
        Some(deny("EXCLUDED", Some(&self.patterns[index])))
    }
    fn rules<'a>(&'a self, path: &'a VPath) -> [Decision<'a>; 5] {
        let mut inherited = [deny("DEFAULT_DENY", None); 5];
        for target in path.chain() {
            let apply = |ds: &mut [Decision<'a>; 5], rights: &[Right; 5], scope| {
                for (d, v) in ds.iter_mut().zip(rights) {
                    if *v != Right::Inherit {
                        *d = Decision {
                            allowed: *v == Right::Allow,
                            reason: if *v == Right::Allow {
                                "EXPLICIT_ALLOW"
                            } else {
                                "EXPLICIT_DENY"
                            },
                            rule_path: Some(target),
                            scope: Some(scope),
                        }
                    }
                }
            };
            if let Some(r) = self.trees.get(target) {
                apply(&mut inherited, r, Scope::Subtree)
            }
            let mut effective = inherited;
            if let Some(r) = self.nodes.get(target) {
                apply(&mut effective, r, Scope::Node)
            }
            if !effective[V].allowed {
                if target != path.path() {
                    return [deny("HIDDEN_ANCESTOR", Some(target)); 5];
                }
                let mut ds = [deny("HIDDEN", Some(target)); 5];
                ds[V] = effective[V];
                return ds;
            }
            if target == path.path() {
                if self.mode == Mode::ReadOnly {
                    for d in &mut effective[W..] {
                        *d = deny("READ_ONLY", None)
                    }
                }
                return effective;
            }
        }
        [deny("DEFAULT_DENY", None); 5]
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    fn fixture() -> Profile {
        serde_json::from_str(include_str!("../../../tests/demo-profile.json")).unwrap()
    }
    fn eval(p: &Profile, path: &str) -> [Decision<'static>; 5] {
        let policy = Box::leak(Box::new(Policy::new(p).unwrap()));
        policy.evaluate(Box::leak(Box::new(VPath::new(path).unwrap())))
    }
    #[test]
    fn known_directory_never_changes_the_decision() {
        let mut p = fixture();
        p.exclude = ["*.log", "**/.git", "/src/cache", "tmp/", "docs/*.md"]
            .map(String::from)
            .to_vec();
        p.rules[2].path = "/src/open".into();
        p.rules[2].visible = Right::Deny;
        let policy = Policy::new(&p).unwrap();
        let names = [
            "src",
            "open",
            "cache",
            ".git",
            "tmp",
            "docs",
            "a.md",
            "a.log",
            "Protected.php",
        ];
        let mut level = vec![VPath::root()];
        let mut compared = 0;
        for _ in 0..4 {
            let mut next = vec![];
            for dir in &level {
                // The view never descends into anything it cannot see.
                if !policy.evaluate(dir)[V].allowed {
                    continue;
                }
                for name in names {
                    let path = dir.child(name).unwrap();
                    let full = serde_json::to_value(policy.evaluate(&path)).unwrap();
                    let known = serde_json::to_value(policy.evaluate_child(&path)).unwrap();
                    assert_eq!(full, known, "{}", path.path());
                    compared += 1;
                    next.push(path);
                }
            }
            level = next;
        }
        assert!(compared > 100, "{compared}");
    }
    #[test]
    fn p01() {
        let mut p = fixture();
        p.rules.truncate(1);
        assert!(!eval(&p, "/src")[V].allowed);
        p.rules.clear();
        assert!(!eval(&p, "/")[V].allowed)
    }
    #[test]
    fn p02() {
        let mut p = fixture();
        let t = "/src/Protected.php";
        assert_eq!(eval(&p, t)[W].reason, "EXPLICIT_DENY");
        p.rules[2].write = Right::Inherit;
        let d = eval(&p, t);
        assert!(d[W].allowed && !d[D].allowed);
        assert_eq!(d[W].rule_path, Some("/src"))
    }
    #[test]
    fn p03() {
        let mut p = fixture();
        p.rules[1].path = "/.git".into();
        for s in ["/.env", "/.git/a", "/src/.env.local", "/a/b.key"] {
            assert_eq!(eval(&p, s)[V].reason, "EXCLUDED")
        }
    }
    #[test]
    fn p04() {
        let mut p = fixture();
        assert!(!eval(&p, "/src-old")[V].allowed);
        p.rules[2].visible = Right::Allow;
        p.rules[1].visible = Right::Deny;
        assert_eq!(eval(&p, "/src/Protected.php")[V].reason, "HIDDEN_ANCESTOR")
    }
    #[test]
    fn ignore_patterns() {
        let mut p = fixture();
        p.exclude = [
            ".env",
            ".gitea/deploy.yaml",
            "*.log",
            "**/cache/*",
            "/local",
            "tmp/",
            "src/test?.[ch]",
        ]
        .map(String::from)
        .to_vec();
        for path in [
            "/.env",
            "/src/.env",
            "/.gitea/deploy.yaml",
            "/logs/a.log",
            "/a/cache/b/c",
            "/cache/a",
            "/local",
            "/a/tmp/b",
            "/src/test3.h",
        ] {
            assert_eq!(eval(&p, path)[V].reason, "EXCLUDED", "{path}");
        }
        for path in [
            "/src/.env.test",
            "/src/.gitea/deploy.yaml",
            "/src/abc.log.php",
            "/src/local",
            "/src/test23.h",
        ] {
            assert_ne!(eval(&p, path)[V].reason, "EXCLUDED", "{path}");
        }
        p.exclude.push("!*.log".into());
        assert!(Policy::new(&p).is_err());
    }
    #[test]
    fn glob() {
        let mut p = fixture();
        p.exclude.push("src/*.php".into());
        assert!(!eval(&p, "/src/a.php")[V].allowed);
        assert!(eval(&p, "/src/sub/a.php")[V].allowed);
        assert_eq!(eval(&p, "/src/.ENV")[V].reason, "EXCLUDED");
        assert_eq!(eval(&p, "/SRC/A.PHP")[V].rule_path, Some("src/*.php"));
    }
    #[test]
    fn exclusions_cover_case_variants_but_grants_are_exact() {
        let mut p = fixture();
        p.exclude = vec!["/src/Pläne".into(), "*.LoG".into(), "x[!a]".into()];
        p.protect();
        p.protect();
        assert_eq!(p.exclude.len(), DEFAULTS.len() + 3);
        for path in [
            "/.eNv",
            "/src/.Env.local",
            "/src/.GIT/config",
            "/.Ssh/id",
            "/src/A.Pem",
            "/src/a.KEY",
            "/src/ID_rSa",
            "/cert.P12",
            "/.NpMrC",
            "/Src/PLÄNE/notes",
            "/src/info.LOG",
            "/src/xA",
        ] {
            let decisions = eval(&p, path);
            assert!(
                decisions
                    .iter()
                    .all(|d| !d.allowed && d.reason == "EXCLUDED"),
                "{path}"
            );
        }
        assert!(eval(&p, "/src/id_rsa.pub")[R].allowed);
        assert!(!eval(&p, "/SRC/id_rsa.pub")[V].allowed);
        assert!(!eval(&p, "/src/Protected.php")[W].allowed);
        assert!(eval(&p, "/src/protected.php")[W].allowed);
        assert_eq!(eval(&p, "/src/info.log")[V].rule_path, Some("*.LoG"));
    }
    #[test]
    fn existing_profiles_keep_their_exclusion_lists() {
        let mut p = fixture();
        p.exclude = vec!["**/.env*".into()];
        assert_eq!(eval(&p, "/src/.ENV")[V].reason, "EXCLUDED");
        assert!(eval(&p, "/src/id_rsa")[V].allowed);
        p.protect();
        assert_eq!(eval(&p, "/src/id_rsa")[V].reason, "EXCLUDED");
    }
}
