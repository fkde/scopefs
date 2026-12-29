//! Edit relative rules, independently of which directories Qt has loaded.
use super::*;
use serde::Deserialize;
use std::collections::{BTreeMap, BTreeSet};

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Pick {
    path: String,
    dir: bool,
    checked: bool,
}

#[derive(Deserialize, Clone, Copy)]
#[serde(rename_all = "snake_case")]
pub enum Change {
    View,
    Edit,
    Read(bool),
    Write(bool),
    Delete(bool),
    Hide,
}

pub struct Selection(BTreeMap<String, Pick>);

fn rule<'a>(rules: &'a mut Vec<Rule>, path: &str, scope: Scope) -> &'a mut Rule {
    let index = rules
        .iter()
        .position(|r| r.path == path && r.scope == scope);
    if let Some(i) = index {
        return &mut rules[i];
    }
    rules.push(Rule {
        path: path.into(),
        scope,
        visible: Right::Inherit,
        read: Right::Inherit,
        write: Right::Inherit,
        create: Right::Inherit,
        delete: Right::Inherit,
    });
    rules.last_mut().unwrap()
}

impl Selection {
    pub fn new(p: &Profile, picks: Vec<Pick>) -> Result<Self> {
        let policy = Policy::new(p)?;
        let mut map = BTreeMap::new();
        if picks.is_empty() || picks.len() > 4096 {
            return Err(invalid("Bitte 1 bis 4096 Auswahlregeln markieren"));
        }
        for pick in picks {
            let path = VPath::new(&pick.path)?;
            if policy.evaluate(&path)[V].reason == "EXCLUDED" {
                return Err(invalid("Vom Profil ausgeschlossene Einträge sind gesperrt"));
            }
            if map.insert(pick.path.clone(), pick).is_some() {
                return Err(invalid("Doppelte Auswahl"));
            }
        }
        let selection = Self(map);
        for pick in selection.0.values() {
            let path = VPath::new(&pick.path)?;
            if selection.selected(&path, false) == pick.checked {
                return Err(invalid("Widersprüchliche Auswahl"));
            }
        }
        Ok(selection)
    }

    fn selected(&self, path: &VPath, include_self: bool) -> bool {
        path.chain()
            .rev()
            .skip(usize::from(!include_self))
            .find_map(|s| {
                self.0
                    .get(s)
                    .filter(|n| n.dir || s == path.path())
                    .map(|n| n.checked)
            })
            .unwrap_or(false)
    }

    // Report the configured rights. Read-only mode still caps actual access.
    pub fn rights(&self, p: &Profile) -> Result<[Option<bool>; 3]> {
        let mut policy = Policy::new(p)?;
        policy.mode = Mode::Direct;
        let mut yes = [false; 3];
        let mut no = [false; 3];
        for s in self.0.keys().chain(p.rules.iter().map(|r| &r.path)) {
            let path = VPath::new(s)?;
            if !self.selected(&path, true) {
                continue;
            }
            let ds = policy.evaluate(&path);
            if ds[V].reason == "EXCLUDED" {
                continue;
            }
            for (i, key) in [R, W, D].iter().enumerate() {
                yes[i] |= ds[*key].allowed;
                no[i] |= !ds[*key].allowed;
            }
        }
        Ok(std::array::from_fn(|i| (yes[i] != no[i]).then_some(yes[i])))
    }

    pub fn apply(&self, p: &mut Profile, change: Change) -> Result<Vec<String>> {
        use Change::*;
        use Right::{Allow, Deny, Inherit};
        let mut before = Policy::new(p)?;
        before.mode = Mode::Direct;
        let grant = matches!(
            change,
            View | Edit | Read(true) | Write(true) | Delete(true)
        );
        let bit = |allowed| if allowed { Allow } else { Deny };
        // Selection boundaries are compressed into subtree rules. Freeze
        // inherited values at unchecked boundaries before changing ancestors.
        for pick in self.0.values() {
            let scope = if pick.dir {
                Scope::Subtree
            } else {
                Scope::Node
            };
            let r = rule(&mut p.rules, &pick.path, scope);
            if pick.checked {
                continue;
            }
            let path = VPath::new(&pick.path)?;
            let mut inherited = [Deny; 5];
            for parent in path.chain() {
                if let Some(ds) = before.trees.get(parent) {
                    for (dst, v) in inherited.iter_mut().zip(ds) {
                        if *v != Inherit {
                            *dst = *v;
                        }
                    }
                }
            }
            for (dst, v) in [
                &mut r.visible,
                &mut r.read,
                &mut r.write,
                &mut r.create,
                &mut r.delete,
            ]
            .into_iter()
            .zip(inherited)
            {
                if *dst == Inherit {
                    *dst = v
                }
            }
            if !before.evaluate(&path)[V].allowed {
                rule(&mut p.rules, &pick.path, Scope::Node).visible = Deny;
            }
        }
        for r in &mut p.rules {
            let path = VPath::new(&r.path)?;
            if !self.selected(&path, true) || before.evaluate(&path)[V].reason == "EXCLUDED" {
                continue;
            }
            if matches!(change, View | Edit) && !self.0.contains_key(&r.path) {
                // A preset may reduce, but never expand an explicit exception.
                if matches!(change, View) {
                    r.write = Deny;
                    r.create = Deny;
                }
                r.delete = Deny;
                continue;
            }
            if grant {
                r.visible = Allow;
            }
            match change {
                View | Edit => {
                    r.read = Allow;
                    r.write = bit(matches!(change, Edit));
                    r.create = r.write;
                    r.delete = Deny;
                }
                Read(on) => r.read = bit(on),
                Write(on) => {
                    r.write = bit(on);
                    r.create = bit(on);
                }
                Delete(on) => r.delete = bit(on),
                Hide => {
                    r.visible = Deny;
                    r.read = Deny;
                    r.write = Deny;
                    r.create = Deny;
                    r.delete = Deny;
                }
            }
        }
        let mut parents = BTreeSet::new();
        if matches!(change, Hide) {
            // Directory traversal to an unchecked, previously visible child
            // must survive "remove access" on the rest of the subtree.
            for n in self.0.values().filter(|n| !n.checked) {
                let path = VPath::new(&n.path)?;
                if !before.evaluate(&path)[V].allowed {
                    continue;
                }
                for s in path.chain().rev().skip(1) {
                    let parent = VPath::new(s)?;
                    if self.selected(&parent, true) {
                        let r = rule(&mut p.rules, s, Scope::Node);
                        r.visible = Allow;
                        r.read = bit(before.evaluate(&parent)[R].allowed);
                    }
                }
            }
        }
        // The root is a mount point, not a removable directory entry. An
        // empty volume still needs a listable root even if no child is shared.
        if self.0.contains_key("/") {
            let root = rule(&mut p.rules, "/", Scope::Node);
            root.visible = Allow;
            root.read = Allow;
        }
        if grant {
            for n in self.0.values().filter(|n| n.checked) {
                let path = VPath::new(&n.path)?;
                for (idx, s) in path.chain().rev().skip(1).enumerate() {
                    let parent = VPath::new(s)?;
                    if self.selected(&parent, true) {
                        continue;
                    }
                    let ds = before.evaluate(&parent);
                    let traverse = !ds[V].allowed || !ds[R].allowed;
                    let deletion = idx == 0 && matches!(change, Delete(true)) && !ds[D].allowed;
                    let create = idx == 0
                        && !n.dir
                        && matches!(change, Edit | Write(true))
                        && !ds[C].allowed;
                    if traverse || deletion || create {
                        let r = rule(&mut p.rules, s, Scope::Node);
                        if traverse {
                            r.visible = Allow;
                            r.read = Allow;
                        }
                        if create {
                            r.create = Allow;
                        }
                        if deletion {
                            r.delete = Allow;
                        }
                        parents.insert(s.to_owned());
                    }
                }
            }
        }
        Ok(parents.into_iter().collect())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn presets_keep_exclusions_and_revoke_deletion() {
        let mut p = profile();
        p.mode = Mode::Direct;
        let selection = Selection::new(&p, vec![pick("/", true, true)]).unwrap();
        for change in [Change::Edit, Change::View] {
            selection.apply(&mut p, change).unwrap();
            let policy = Policy::new(&p).unwrap();
            let fresh = VPath::new("/fresh").unwrap();
            let ds = policy.evaluate(&fresh);
            assert!(ds[R].allowed && !ds[D].allowed);
            assert_eq!(ds[W].allowed, matches!(change, Change::Edit));
            assert!(!policy.evaluate(&VPath::new("/.env").unwrap())[V].allowed);
        }
    }

    fn profile() -> Profile {
        serde_json::from_str(include_str!("../../../tests/demo-profile.json")).unwrap()
    }
    fn pick(path: &str, dir: bool, checked: bool) -> Pick {
        Pick {
            path: path.into(),
            dir,
            checked,
        }
    }
    fn allowed(p: &Profile, s: &str, k: usize) -> bool {
        Policy::new(p).unwrap().evaluate(&VPath::new(s).unwrap())[k].allowed
    }
    #[test]
    fn subtree_exceptions_and_late_children() {
        let mut p = profile();
        p.rules.clear();
        let selection = Selection::new(
            &p,
            vec![
                pick("/src", true, true),
                pick("/src/secret", true, false),
                pick("/src/skip.php", false, false),
                pick("/composer.json", false, true),
            ],
        )
        .unwrap();
        assert_eq!(
            selection.apply(&mut p, Change::Read(true)).unwrap(),
            vec!["/"]
        );
        selection.apply(&mut p, Change::Write(true)).unwrap();
        assert!(allowed(&p, "/src/new/a.php", W));
        assert!(allowed(&p, "/composer.json", R));
        for path in [
            "/private",
            "/src-old",
            "/src/skip.php",
            "/src/secret/new",
            "/src/.env",
        ] {
            assert!(!allowed(&p, path, V), "{path}");
        }
        assert!(Selection::new(&p, vec![pick("/src/.env", false, true)]).is_err());
    }
    #[test]
    fn remove_selection_keeps_only_exceptions() {
        let mut p = profile();
        let sel = Selection::new(
            &p,
            vec![
                pick("/", true, true),
                pick("/src/Allowed.php", false, false),
            ],
        )
        .unwrap();
        sel.apply(&mut p, Change::Hide).unwrap();
        assert!(allowed(&p, "/", R));
        assert!(allowed(&p, "/src/Allowed.php", R));
        assert!(!allowed(&p, "/src/another", V));
        assert!(!allowed(&p, "/composer.json", V));
    }
    #[test]
    fn selected_right_changes_preserve_unselected_grants() {
        let mut p = profile();
        let selection = Selection::new(
            &p,
            vec![pick("/src", true, true), pick("/src/keep", true, false)],
        )
        .unwrap();
        assert_eq!(selection.rights(&p).unwrap(), [Some(true), None, None]);
        selection.apply(&mut p, Change::Write(false)).unwrap();
        assert!(allowed(&p, "/src/keep/x", W));
        assert!(!allowed(&p, "/src/x", W));
        assert!(allowed(&p, "/src/x", D));
        let file = Selection::new(&p, vec![pick("/composer.json", false, true)]).unwrap();
        assert_eq!(file.apply(&mut p, Change::Delete(true)).unwrap(), vec!["/"]);
        assert!(allowed(&p, "/", D) && allowed(&p, "/composer.json", D));
        assert!(!allowed(&p, "/README.md", D));
        file.apply(&mut p, Change::Hide).unwrap();
        assert!(!allowed(&p, "/composer.json", V));
    }
}
