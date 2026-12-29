//! Container-only entry point. The caller supplies credentials over stdin.
use scopefs_platform::{id, mount};
use serde::Deserialize;
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::io::{self, Read, Write};
use std::os::unix::{fs::symlink, process::CommandExt};
use std::path::Path;
use std::process::{Command, Stdio};

const CONFIG: &str = "/etc/samba/smb.conf";
const TEMPLATE: &str = "/run/scopefs.template";
const EXPORTS: &str = "/exports";
#[derive(Deserialize)]
struct Batch {
    owner_user: String,
    owner: String,
    volumes: Vec<Volume>,
}
#[derive(Deserialize)]
struct Volume {
    name: String,
    session: String,
    user: String,
    password: String,
    write: bool,
}
fn require(valid: bool, reason: &str) -> io::Result<()> {
    if valid {
        Ok(())
    } else {
        Err(io::Error::other(reason.to_owned()))
    }
}
fn command(program: &str, args: &[&str], input: Option<&str>) -> io::Result<String> {
    let mut child = Command::new(program)
        .args(args)
        .stdin(if input.is_some() {
            Stdio::piped()
        } else {
            Stdio::null()
        })
        .stdout(Stdio::piped())
        .spawn()?;
    if let Some(mut pipe) = child.stdin.take() {
        pipe.write_all(input.unwrap_or_default().as_bytes())?;
    }
    let output = child.wait_with_output()?;
    require(output.status.success(), program)?;
    Ok(String::from_utf8_lossy(&output.stdout).into_owned())
}
fn valid_user(name: &str) -> bool {
    name.len() <= 31
        && name.as_bytes().first().is_some_and(u8::is_ascii_lowercase)
        && name
            .bytes()
            .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == b'_' || c == b'-')
}
fn valid_name(name: &str) -> bool {
    !name.is_empty()
        && name.len() <= 64
        && !name.starts_with(['.', ' '])
        && !name.ends_with(['.', ' '])
        && name
            .chars()
            .all(|c| c.is_alphanumeric() || matches!(c, '_' | ' ' | '.' | '-'))
}
fn password(user: &str, value: &str) -> io::Result<()> {
    require(
        !value.is_empty() && !value.contains(['\n', '\r', '\0']),
        "Invalid password",
    )?;
    command(
        "smbpasswd",
        &["-s", "-a", user],
        Some(&format!("{value}\n{value}\n")),
    )?;
    Ok(())
}
fn account(existing: &BTreeSet<&str>, name: &str, secret: &str) -> io::Result<String> {
    require(valid_user(name), "Invalid account")?;
    if !existing.contains(name) {
        command(
            "useradd",
            &[
                "--no-user-group",
                "--no-create-home",
                "--shell",
                "/usr/sbin/nologin",
                name,
            ],
            None,
        )?;
        password(name, secret)?;
    }
    let info = command("pdbedit", &["-L", "-v", "-u", name], None)?;
    info.lines()
        .find_map(|s| s.strip_prefix("User SID:").map(str::trim))
        .filter(|s| s.starts_with("S-") && s[2..].bytes().all(|c| c.is_ascii_digit() || c == b'-'))
        .map(str::to_owned)
        .ok_or_else(|| io::Error::other("Account SID missing"))
}
fn daemon() -> io::Result<()> {
    Err(Command::new("smbd")
        .args(["--foreground", "--no-process-group", "--debug-stdout"])
        .stdin(Stdio::null())
        .exec())
}
fn workspace(writable: bool) -> io::Result<()> {
    if writable {
        let config = fs::read_to_string(CONFIG)?;
        fs::write(
            CONFIG,
            config.replace("   read only = yes\n", "   read only = no\n"),
        )?;
    }
    password(
        "agent",
        fs::read_to_string("/credential")?.trim_end_matches('\n'),
    )?;
    daemon()
}
fn configure(adding: bool) -> io::Result<()> {
    let data: Batch = serde_json::from_reader(io::stdin().lock().take(8 * 1024 * 1024))
        .map_err(|_| io::Error::other("Invalid batch"))?;
    let exports = Path::new(EXPORTS);
    let mut users = BTreeMap::new();
    let mut names = BTreeSet::new();
    for item in &data.volumes {
        let user = item.user.as_str();
        require(
            user != data.owner_user
                && valid_user(user)
                && users
                    .insert(user, item.password.as_str())
                    .is_none_or(|p| p == item.password),
            "Conflicting SMB accounts",
        )?;
        require(
            valid_name(&item.name) && names.insert(item.name.to_lowercase()),
            "Invalid share name",
        )?;
        require(
            id(&item.session, 32) && mount(&exports.join(".views").join(&item.session)),
            "Missing filtered view",
        )?;
    }
    if !adding {
        fs::copy(CONFIG, TEMPLATE)?;
    }
    let template = fs::read_to_string(TEMPLATE)?;
    let (base, section) = template
        .split_once("[workspace]")
        .ok_or_else(|| io::Error::other("Missing share template"))?;
    let base = base.replace(
        "netbios name = SCOPEFS",
        "netbios name = SCOPEFS\n   server string = ScopeFS",
    );
    let section = section.replace(
        "   oplocks = no\n",
        "   oplocks = no\n   level2 oplocks = no\n",
    );
    if !adding {
        fs::write(CONFIG, &base)?;
    }
    let accounts = command("pdbedit", &["-L"], None)?;
    let existing = accounts
        .lines()
        .filter_map(|line| line.split_once(':').map(|v| v.0))
        .collect();
    let owner = account(&existing, &data.owner_user, &data.owner)?;
    let mut sids = BTreeMap::new();
    for (name, secret) in users {
        sids.insert(name, account(&existing, name, secret)?);
    }
    let overview = section
        .replace("path = /workspace", "path = /exports")
        .replace(
            "valid users = agent",
            &format!("valid users = {}", data.owner_user),
        )
        .replace(
            "follow symlinks = no",
            "follow symlinks = yes\n   hide files = /.views/\n   dont descend = .views",
        );
    let mut config = format!("{base}[Volumes]\n   browseable = no\n{overview}\n");
    let mut additions = Vec::new();
    for v in &data.volumes {
        let mut block = section
            .replace(
                "path = /workspace",
                &format!("path = /exports/.views/{}", v.session),
            )
            .replace(
                "valid users = agent",
                &format!("valid users = {} {}", data.owner_user, v.user),
            );
        if v.write {
            block = block.replace("read only = yes", "read only = no");
        }
        config.push_str(&format!(
            "[{}]\n   access based share enum = yes\n{block}\n",
            v.name
        ));
        let link = exports.join(&v.name);
        let target = Path::new(".views").join(&v.session);
        if link.is_symlink() {
            require(fs::read_link(link)? == target, "Share identity changed")?;
        } else {
            let sid = &sids[v.user.as_str()];
            additions.push((
                &v.name,
                link,
                target,
                format!("{owner}:ALLOWED/0/FULL,{sid}:ALLOWED/0/FULL"),
            ));
        }
    }
    let candidate = "/etc/samba/smb.next";
    fs::write(candidate, config)?;
    command("testparm", &["-s", candidate], None)?;
    for (name, _, _, acl) in &additions {
        command(
            "sharesec",
            &["--configfile=/etc/samba/smb.next", name, "-R", acl],
            None,
        )?;
    }
    fs::rename(candidate, CONFIG)?;
    for (_, link, target, _) in additions {
        symlink(target, link)?;
    }
    if !adding {
        return daemon();
    }
    command("smbcontrol", &["all", "reload-config"], None)?;
    Ok(())
}
fn main() -> io::Result<()> {
    require(
        unsafe { libc::geteuid() == 0 } && Path::new("/run/.containerenv").is_file(),
        "Requires the local Samba container",
    )?;
    unsafe {
        libc::umask(0o077);
    }
    match std::env::args().nth(1).as_deref() {
        Some("ro") => workspace(false),
        Some("rw") => workspace(true),
        Some("--add") => configure(true),
        None => configure(false),
        _ => Err(io::Error::other("Unknown container mode")),
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn config_values() {
        assert!(valid_user("vol24482") && valid_name("Mein Projekt-Ä"));
        for bad in [
            "",
            "..",
            ".views",
            "[a]",
            "path = x",
            "test\npath",
            "a/b",
            "a%U",
        ] {
            assert!(!valid_name(bad));
        }
        for bad in ["", "0x", "-opt", "john doe", "Name", "a\nb"] {
            assert!(!valid_user(bad));
        }
    }
}
