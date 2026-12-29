use super::*;
use scopefs_fuse::{self as fuse, Gate, Session};
use std::process::Command;

fn safe_options(vfs: &str, fs: &str, uid: &str, mode: Option<Mode>) -> bool {
    if !fs.split(',').any(|v| v == uid) {
        return false;
    }
    // Stale mounts still need to be detachable based on type and ownership.
    let Some(mode) = mode else { return true };
    let has = |flag: &str| vfs.split(',').any(|v| v == flag);
    ["noexec", "nosuid", "nodev"].into_iter().all(has)
        && has("ro") == (mode == Mode::ReadOnly)
        && has("rw") == (mode == Mode::Direct)
        && !fs
            .split(',')
            .chain(vfs.split(','))
            .any(|v| matches!(v, "allow_other" | "allow_root"))
}
fn kind(path: &Path, mode: Option<Mode>) -> Result<Option<bool>> {
    kind_in(&fs::read_to_string("/proc/self/mountinfo")?, path, mode)
}
fn kind_in(table: &str, path: &Path, mode: Option<Mode>) -> Result<Option<bool>> {
    let uid = format!("user_id={}", unsafe { libc::getuid() });
    let expected = path
        .to_str()
        .ok_or(invalid("Ungültiger Mountpfad"))?
        .replace('\\', "\\134")
        .replace(' ', "\\040")
        .replace('\t', "\\011")
        .replace('\n', "\\012");
    for line in table.lines().rev() {
        let Some((head, tail)) = line.split_once(" - ") else {
            continue;
        };
        if head.split_whitespace().nth(4) != Some(&expected) {
            continue;
        }
        let mut fs = tail.split_whitespace();
        let flags = head.split_whitespace().nth(5).unwrap_or_default();
        return Ok(Some(
            fs.next() == Some("fuse.scopefs")
                && fs.next() == Some("scopefs")
                && fs
                    .next()
                    .is_some_and(|s| safe_options(flags, s, &uid, mode)),
        ));
    }
    Ok(None)
}
fn unmount(path: &Path) -> bool {
    match kind(path, None) {
        Ok(None) => true,
        Ok(Some(true)) => Command::new("/usr/bin/fusermount3")
            .args(["-u", "-q", "--"])
            .arg(path)
            .status()
            .is_ok_and(|s| s.success()),
        _ => false,
    }
}
pub fn orphans(rt: &Path) -> Result<usize> {
    let mut left = 0;
    for entry in fs::read_dir(rt.join("mounts"))?.chain(fs::read_dir(rt.join("exports"))?) {
        let entry = entry?;
        let path = entry.path();
        if !entry
            .file_name()
            .to_str()
            .is_some_and(|s| s.len() == 32 && s.bytes().all(|c| c.is_ascii_hexdigit()))
        {
            continue;
        }
        if unmount(&path)
            && fs::symlink_metadata(&path)
                .is_ok_and(|m| m.is_dir() && m.uid() == unsafe { libc::getuid() })
        {
            let _ = fs::remove_dir(&path);
        } else {
            left += 1
        }
    }
    Ok(left)
}
pub struct Live {
    pub share: Option<samba::Share>,
    mode: Mode,
    pub pending: bool,
    pub key: String,
    pub sid: String,
    pub revision: u64,
    pub root: PathBuf,
    pub identity: (u64, u64),
    path: PathBuf,
    gate: Arc<Gate>,
    mount: Option<Session>,
    abort: Option<File>,
    pub status: &'static str,
    pub cause: String,
}
impl Live {
    pub fn new(saved: &Saved, rt: &Path, identity: (u64, u64), smb: bool) -> Result<Self> {
        let sid = id()?;
        // Only SMB sessions may propagate into the shared Samba namespace.
        let path = rt.join(if smb { "exports" } else { "mounts" }).join(&sid);
        Ok(Self {
            share: None,
            mode: saved.profile.mode,
            pending: false,
            key: saved.id.clone(),
            sid,
            revision: saved.revision,
            root: saved.profile.source.clone().into(),
            identity,
            path,
            gate: Arc::default(),
            mount: None,
            abort: None,
            status: "mounting",
            cause: String::new(),
        })
    }
    // The reservation and the FUSE worker must share one irreversible gate.
    pub fn reservation(&self) -> Self {
        Self {
            share: None,
            key: self.key.clone(),
            sid: self.sid.clone(),
            root: self.root.clone(),
            revision: self.revision,
            identity: self.identity,
            path: self.path.clone(),
            gate: self.gate.clone(),
            mode: self.mode,
            mount: None,
            abort: None,
            status: "mounting",
            pending: true,
            cause: String::new(),
        }
    }
    pub fn export(&mut self, data: &Path, account: (u64, Option<u16>)) -> Result<()> {
        // slirp4netns may have cloned a private mount namespace containing
        // other volumes. Pin only this verified connection while it is live,
        // so a later cleanup cannot target a recycled connection number.
        let dev = fs::metadata(&self.path)?.dev();
        if libc::major(dev) == 0 && kind(&self.path, Some(self.mode))? == Some(true) {
            self.abort = File::options()
                .write(true)
                .open(format!(
                    "/sys/fs/fuse/connections/{}/abort",
                    libc::minor(dev)
                ))
                .ok();
        }
        self.share = Some(samba::Share::spawn(
            data, &self.key, &self.path, self.mode, account,
        )?);
        Ok(())
    }
    pub fn start(&mut self, src: fuse::Source, policy: Policy) -> Result<()> {
        if !policy.evaluate(&VPath::root())[V].allowed {
            return Err(invalid("Zuerst die Wurzel sichtbar machen"));
        }
        fs::create_dir(&self.path)?;
        let view = fuse::View::new(src, policy, self.gate.clone())?;
        self.mount = Some(fuse::mount(view, &self.path).map_err(|e| {
            err(
                "MOUNT",
                format!("FUSE-Mount fehlgeschlagen. /dev/fuse und fusermount3 prüfen. {e}"),
            )
        })?);
        if kind(&self.path, Some(self.mode))? != Some(true) || !fs::metadata(&self.path)?.is_dir() {
            return Err(err("MOUNT", "FUSE-Bereitschaft nicht bestätigt"));
        }
        self.status = "active";
        Ok(())
    }
    pub fn live(&self) -> bool {
        matches!(self.status, "mounting" | "active" | "revoking")
    }
    pub fn activity(&self, enable: Option<bool>) -> Value {
        self.gate.activity(enable)
    }
    pub fn info(&self) -> Value {
        let mut o = json!({"mode": self.mode,"profile_id":self.key,"session_id":self.sid,"revision":self.revision,"status":self.status,"message":self.cause});
        if self.status == "active" {
            if let Some(share) = &self.share {
                o["samba"] = share.info();
            }
            o["path"] = json!(self.path)
        }
        o
    }
    pub fn refresh(&mut self, table: &str) {
        if self.status == "active"
            && (self.mount.as_ref().is_none_or(|m| m.guard.is_finished())
                || !matches!(kind_in(table, &self.path, Some(self.mode)), Ok(Some(true))))
        {
            self.block();
            self.status = "error";
            self.cause = "Mount verloren. Bereinigen und neu einbinden.".into()
        }
    }
    pub fn block(&mut self) {
        self.gate.block();
        if let Some(share) = &self.share {
            share.stop();
        }
        self.status = "revoking";
    }
    pub fn cleanup(&mut self) {
        if self.pending || !self.gate.drained() {
            return;
        }
        self.status = "blocked_busy";
        if self.gate.busy() || !unmount(&self.path) {
            return;
        }
        // A bind in another namespace may outlive the host mount.
        if let Some(m) = &self.mount {
            if !m.guard.is_finished() {
                if let Some(mut abort) = self.abort.take() {
                    use std::io::Write;
                    let _ = abort.write_all(b"1\n");
                }
            }
            for _ in 0..20 {
                if m.guard.is_finished() {
                    break;
                }
                std::thread::sleep(Duration::from_millis(5))
            }
            if !m.guard.is_finished() {
                return;
            }
        }
        self.mount.take();
        if self.share.as_ref().is_some_and(|s| !s.stopped()) {
            return;
        }
        match fs::remove_dir(&self.path) {
            Ok(()) => self.status = "inactive",
            Err(e) if e.kind() == io::ErrorKind::NotFound => self.status = "inactive",
            Err(e) => {
                self.cause = e.to_string();
                self.status = "error"
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn mount_flags_match_mode() {
        let fs = "rw,user_id=1000,group_id=1000";
        let uid = "user_id=1000";
        let ro = "ro,nosuid,nodev,noexec,relatime";
        assert!(safe_options(ro, fs, uid, Some(Mode::ReadOnly)));
        assert!(safe_options(
            "rw,nosuid,nodev,noexec",
            fs,
            uid,
            Some(Mode::Direct)
        ));
        assert!(!safe_options(ro, fs, uid, Some(Mode::Direct)));
        assert!(!safe_options(
            ro,
            "user_id=1000,allow_other",
            uid,
            Some(Mode::ReadOnly)
        ));
        assert!(!safe_options(ro, fs, "user_id=100", Some(Mode::ReadOnly)));
        for flag in ["noexec", "nosuid", "nodev", "ro"] {
            assert!(!safe_options(
                &ro.replace(flag, ""),
                fs,
                uid,
                Some(Mode::ReadOnly)
            ))
        }
    }
    #[test]
    fn pending_revoke_shares_the_gate() {
        let a = Saved {
            id: "test".into(),
            revision: 1,
            profile: serde_json::from_str(include_str!("../../../tests/demo-profile.json"))
                .unwrap(),
        };
        let live = Live::new(&a, Path::new("/unused"), (1, 2), false).unwrap();
        let mut pending = live.reservation();
        assert_eq!(live.path, pending.path);
        assert!(Arc::ptr_eq(&live.gate, &pending.gate));
        pending.block();
        pending.cleanup();
        assert_eq!(pending.status, "revoking");
        assert!(pending.info().get("path").is_none());
    }
}
