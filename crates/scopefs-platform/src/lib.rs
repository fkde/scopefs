//! Shared primitives for the unprivileged desktop services.
use std::fs::{File, OpenOptions};
use std::io::{self, Write};
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
use std::path::{Path, PathBuf};
use std::process::{Command, Output, Stdio};

pub const IMAGE: &str = "localhost/scopefs-samba:1";
pub const HELPER: &str = "/usr/lib/scopefs/platform-init";
pub const PODMAN: &str = "/usr/bin/podman";
pub const SYSTEMCTL: &str = "/usr/bin/systemctl";

pub fn runtime() -> io::Result<PathBuf> {
    let path = std::env::var_os("XDG_RUNTIME_DIR")
        .map(PathBuf::from)
        .unwrap_or_default();
    let uid = unsafe { libc::geteuid() };
    if uid == 0
        || !path.is_absolute()
        || !path
            .symlink_metadata()
            .is_ok_and(|m| m.is_dir() && m.uid() == uid && m.mode() & 0o077 == 0)
    {
        return Err(io::Error::other(
            "Bitte ScopeFS als normaler Benutzer am Desktop öffnen.",
        ));
    }
    unsafe { libc::umask(0o077) };
    Ok(path)
}

pub fn lock(path: &Path, wait: bool) -> io::Result<File> {
    let file = OpenOptions::new()
        .create(true)
        .append(true)
        .mode(0o600)
        .custom_flags(libc::O_NOFOLLOW)
        .open(path)?;
    if wait {
        file.lock()?;
    } else {
        file.try_lock().map_err(io::Error::from)?;
    }
    Ok(file)
}

pub fn run(program: &str, args: &[&str], input: Option<&[u8]>, seconds: u32) -> io::Result<Output> {
    // All user data passed to an SMB login goes to stdin, never to argv.
    let mut command = Command::new("/usr/bin/timeout");
    command.args(["-k", "5", &seconds.to_string(), program]);
    if program == PODMAN && args.first() != Some(&"--remote=false") {
        command.arg("--remote=false");
    }
    let mut child = command
        .args(args)
        .stdin(if input.is_some() {
            Stdio::piped()
        } else {
            Stdio::null()
        })
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()?;
    let result = if let Some(mut pipe) = child.stdin.take() {
        pipe.write_all(input.unwrap_or_default())
    } else {
        Ok(())
    };
    let output = child.wait_with_output()?;
    result?;
    Ok(output)
}

pub fn checked(output: Output) -> io::Result<String> {
    if !output.status.success() {
        let detail = String::from_utf8_lossy(&output.stderr);
        let start = detail.char_indices().rev().nth(799).map_or(0, |(i, _)| i);
        return Err(io::Error::other(format!(
            "{} {}",
            output.status,
            detail[start..].trim()
        )));
    }
    Ok(String::from_utf8_lossy(&output.stdout).trim().to_owned())
}

pub fn id(s: &str, size: usize) -> bool {
    s.len() == size
        && s.bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}
pub fn mount(path: &Path) -> bool {
    path.parent()
        .and_then(|parent| {
            let m = path.symlink_metadata().ok()?;
            Some(m.is_dir() && m.dev() != parent.metadata().ok()?.dev())
        })
        .unwrap_or(false)
}
