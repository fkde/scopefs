//! First start runs as the desktop user, never in the package manager.
use scopefs_platform::{checked, id, lock, run, runtime, HELPER, IMAGE, PODMAN, SYSTEMCTL};
use sha2::{Digest, Sha256};
use std::fs;
use std::io;
use std::os::unix::fs::MetadataExt;
use std::path::{Path, PathBuf};

const LABEL: &str = "io.github.fkde.scopefs.recipe";
const DAEMON: &str = "scopefsd.service";
const PLATFORM: &str = "scopefs-platform.service";
const MAPPING_ERROR:&str="Für dieses Konto fehlen Benutzer- oder Gruppen-IDs für Podman. Bitte /etc/subuid und /etc/subgid prüfen lassen.";
const ROOTLESS_ERROR: &str = "ScopeFS benötigt Podman ohne Root-Rechte.";
const IMAGE_ERROR: &str = "Das lokale Samba-Image stimmt nicht mit dem Build überein.";

trait Commands {
    fn call(&self, program: &str, args: &[&str], seconds: u32) -> io::Result<String>;
    fn outdated(&self) -> bool {
        let Ok(pid) = self.call(
            SYSTEMCTL,
            &["--user", "show", "--property=MainPID", "--value", DAEMON],
            60,
        ) else {
            return false;
        };
        let Ok(pid) = pid.parse::<u32>() else {
            return false;
        };
        let (Ok(running), Ok(installed)) = (
            fs::metadata(format!("/proc/{pid}/exe")),
            fs::metadata("/usr/bin/scopefsd"),
        ) else {
            return false;
        };
        pid > 1 && (installed.dev(), installed.ino()) != (running.dev(), running.ino())
    }
}
struct System;
impl Commands for System {
    fn call(&self, program: &str, args: &[&str], seconds: u32) -> io::Result<String> {
        checked(run(program, args, None, seconds)?)
    }
}
struct Setup<'a, C> {
    commands: &'a C,
    recipe: PathBuf,
    helper: PathBuf,
}
impl<C: Commands> Setup<'_, C> {
    fn podman(&self, args: &[&str], seconds: u32) -> io::Result<String> {
        self.commands
            .call(PODMAN, &[&["--remote=false"][..], args].concat(), seconds)
    }
    fn image_id(&self, digest: &str) -> Option<String> {
        let format = format!("{{{{.Id}}}} {{{{index .Labels \"{LABEL}\"}}}}");
        let text = self
            .podman(&["image", "inspect", "--format", &format, IMAGE], 60)
            .ok()?;
        let (image, recipe) = text.split_once(' ')?;
        let image = image.trim_start_matches("sha256:");
        (recipe == digest && id(image, 64)).then(|| image.to_owned())
    }
    fn ensure_image(&self) -> io::Result<()> {
        let files = [
            self.recipe.join("Containerfile"),
            self.recipe.join("smb.conf"),
            self.helper.clone(),
        ];
        let mut hash = Sha256::new();
        for path in &files {
            hash.update(Sha256::digest(fs::read(path)?));
        }
        let digest = format!("{:x}", hash.finalize());
        if self.image_id(&digest).is_some() {
            return Ok(());
        }
        if self.podman(&["info", "--format", "{{.Host.Security.Rootless}}"], 60)? != "true" {
            return Err(io::Error::other(ROOTLESS_ERROR));
        }
        for file in ["/proc/self/uid_map", "/proc/self/gid_map"] {
            let map = self.podman(&["unshare", "cat", file], 60)?;
            let count = map
                .lines()
                .filter_map(|s| s.split_whitespace().nth(2)?.parse::<u32>().ok())
                .map(u64::from)
                .sum::<u64>();
            if count < 65536 {
                return Err(io::Error::other(MAPPING_ERROR));
            }
        }
        let tmp = tempfile::tempdir()?;
        let context = tmp.path().join("context");
        fs::create_dir(&context)?;
        // Include only these three package files in the local build context.
        for (src, name) in files
            .iter()
            .zip(["Containerfile", "smb.conf", "platform-init"])
        {
            fs::copy(src, context.join(name))?;
        }
        let iid = tmp.path().join("image.id");
        self.podman(
            &[
                "build",
                "--pull=always",
                "--no-cache",
                "--iidfile",
                utf8(&iid)?,
                "--label",
                &format!("{LABEL}={digest}"),
                "--tag",
                IMAGE,
                utf8(&context)?,
            ],
            1200,
        )?;
        let wanted = fs::read_to_string(iid)?;
        let wanted = wanted.trim().trim_start_matches("sha256:");
        if !id(wanted, 64) || self.image_id(&digest).as_deref() != Some(wanted) {
            return Err(io::Error::other(IMAGE_ERROR));
        }
        Ok(())
    }
    fn start_services(&self) -> io::Result<()> {
        let ctl = |args: &[&str]| {
            self.commands
                .call(SYSTEMCTL, &[&["--user"][..], args].concat(), 60)
        };
        let running = ctl(&["is-active", "--quiet", DAEMON]).is_ok();
        // An update must never interrupt a mount or an unknown session.
        let restart = running
            && self.commands.outdated()
            && self
                .commands
                .call("/usr/bin/scopefsctl", &["status", "--json"], 60)
                .is_ok_and(|s| s == "[]");
        let active = running && !restart && ctl(&["is-active", "--quiet", PLATFORM]).is_ok();
        if !active {
            ctl(&["daemon-reload"])?;
        }
        for unit in [DAEMON, PLATFORM] {
            if ctl(&["is-enabled", "--quiet", unit]).is_err() {
                ctl(&["enable", unit])?;
            }
        }
        if !active {
            self.commands.call(
                SYSTEMCTL,
                &[
                    "--user",
                    if restart { "restart" } else { "start" },
                    DAEMON,
                    PLATFORM,
                ],
                1320,
            )?;
        }
        Ok(())
    }
}
fn utf8(p: &Path) -> io::Result<&str> {
    p.to_str()
        .ok_or_else(|| io::Error::other("Pfad für Podman ungeeignet"))
}
fn setup() -> io::Result<()> {
    let rt = runtime()?;
    let setup = Setup {
        commands: &System,
        recipe: "/usr/share/scopefs/samba".into(),
        helper: HELPER.into(),
    };
    {
        let _lock = lock(&rt.join("scopefs-image.lock"), true)?;
        setup.ensure_image()?;
    }
    // ExecStartPre must be able to acquire the image lock while the GUI waits.
    if std::env::args().nth(1).as_deref() != Some("--image") {
        let _lock = lock(&rt.join("scopefs-setup.lock"), true)?;
        setup.start_services()?;
    }
    Ok(())
}
fn main() {
    if let Err(e) = setup() {
        let msg = e.to_string();
        match msg.as_str() {
            MAPPING_ERROR
            | ROOTLESS_ERROR
            | IMAGE_ERROR
            | "Bitte ScopeFS als normaler Benutzer am Desktop öffnen." => eprintln!("{msg}"),
            _ => eprintln!("Bitte Podman und die Benutzersitzung prüfen.\n{msg}"),
        }
        std::process::exit(1)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{cell::RefCell, collections::HashSet};

    #[derive(Default)]
    struct State {
        tag: String,
        label: String,
        enabled: HashSet<String>,
        active: bool,
        busy: bool,
        stale: bool,
        missing: bool,
        wrong_id: bool,
        calls: Vec<String>,
    }
    #[derive(Default)]
    struct Fake(RefCell<State>);
    impl Commands for Fake {
        fn outdated(&self) -> bool {
            self.0.borrow().stale
        }
        fn call(&self, prog: &str, a: &[&str], _: u32) -> io::Result<String> {
            let mut s = self.0.borrow_mut();
            if prog == "/usr/bin/scopefsctl" {
                assert_eq!(a, ["status", "--json"]);
                return Ok(if s.busy { "[{}]" } else { "[]" }.into());
            }
            s.calls.push(a[1].into());
            let missing = || io::Error::other("inactive");
            match (prog, a[1]) {
                (PODMAN, "image") => Ok(format!("{} {}", s.tag, s.label)),
                (PODMAN, "info") => Ok("true".into()),
                (PODMAN, "unshare") => Ok(if s.missing {
                    "0 1000 1"
                } else {
                    "0 1000 1\n1 100000 65536"
                }
                .into()),
                (PODMAN, "build") => {
                    assert!(a.contains(&"--pull=always") && a.contains(&"--no-cache"));
                    assert!(Path::new(a.last().unwrap()).join("platform-init").is_file());
                    let value = |flag: &str| a[a.iter().position(|v| *v == flag).unwrap() + 1];
                    assert_eq!(value("--tag"), IMAGE);
                    s.label = value("--label").split_once('=').unwrap().1.into();
                    fs::write(value("--iidfile"), format!("sha256:{}", "b".repeat(64)))?;
                    s.tag = if s.wrong_id { "c" } else { "b" }.repeat(64);
                    Ok(String::new())
                }
                (SYSTEMCTL, "is-active") if !s.active => Err(missing()),
                (SYSTEMCTL, "is-enabled") if !s.enabled.contains(a[3]) => Err(missing()),
                (SYSTEMCTL, "enable") => {
                    s.enabled.insert(a[2].into());
                    Ok(String::new())
                }
                (SYSTEMCTL, "start" | "restart") => {
                    assert_eq!(a[2..], [DAEMON, PLATFORM]);
                    s.active = true;
                    Ok(String::new())
                }
                (SYSTEMCTL, "is-active" | "is-enabled" | "daemon-reload") => Ok(String::new()),
                _ => panic!("unexpected command {prog} {a:?}"),
            }
        }
    }
    fn with_setup(test: impl FnOnce(&Setup<Fake>, &RefCell<State>)) {
        let dir = tempfile::tempdir().unwrap();
        let fake = Fake::default();
        for f in ["Containerfile", "smb.conf", "platform-init"] {
            fs::write(dir.path().join(f), f).unwrap()
        }
        let s = Setup {
            commands: &fake,
            recipe: dir.path().to_owned(),
            helper: dir.path().join("platform-init"),
        };
        test(&s, &fake.0)
    }
    fn count(s: &RefCell<State>, cmd: &str) -> usize {
        s.borrow().calls.iter().filter(|c| *c == cmd).count()
    }
    #[test]
    fn builds_once_and_enables_both() {
        with_setup(|s, m| {
            for _ in 0..2 {
                s.ensure_image().unwrap();
                s.start_services().unwrap();
            }
            assert_eq!(
                m.borrow().enabled,
                HashSet::from([DAEMON.to_owned(), PLATFORM.to_owned()])
            );
            assert!(m.borrow().active);
            assert_eq!(count(m, "build"), 1);
            assert_eq!(count(m, "start"), 1);
        })
    }
    #[test]
    fn repairs_stale_tag() {
        with_setup(|s, m| {
            m.borrow_mut().tag = "c".repeat(64);
            s.ensure_image().unwrap();
            assert_eq!(m.borrow().tag, "b".repeat(64));
        })
    }
    #[test]
    fn each_input_invalidates_cache() {
        with_setup(|s, m| {
            s.ensure_image().unwrap();
            for f in ["Containerfile", "smb.conf", "platform-init"] {
                let before = m.borrow().label.clone();
                fs::write(s.recipe.join(f), "changed").unwrap();
                s.ensure_image().unwrap();
                assert_ne!(before, m.borrow().label);
            }
            assert_eq!(count(m, "build"), 4);
        })
    }
    #[test]
    fn only_restart_idle_old_daemon() {
        with_setup(|s, m| {
            s.start_services().unwrap();
            m.borrow_mut().stale = true;
            m.borrow_mut().busy = true;
            s.start_services().unwrap();
            assert_eq!(count(m, "restart"), 0);
            m.borrow_mut().busy = false;
            s.start_services().unwrap();
            assert_eq!(count(m, "restart"), 1);
        })
    }
    #[test]
    fn mappings_required_before_build() {
        with_setup(|s, m| {
            m.borrow_mut().missing = true;
            assert!(s.ensure_image().unwrap_err().to_string().contains("subuid"));
            assert_eq!(count(m, "build"), 0);
        })
    }
    #[test]
    fn rejects_unexpected_image_id() {
        with_setup(|s, m| {
            m.borrow_mut().wrong_id = true;
            assert_eq!(s.ensure_image().unwrap_err().to_string(), IMAGE_ERROR);
        })
    }
}
