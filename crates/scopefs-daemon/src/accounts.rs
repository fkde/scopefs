//! Private shared-server logins. A legacy password file remains usable until
//! the first explicit edit. Credentials never enter the profile or its log.
use super::*;
use std::io::Write;
use std::os::unix::fs::OpenOptionsExt;

pub struct Account {
    pub user: String,
    pub password: String,
    pub revision: String,
}

fn valid_key(key: &str) -> bool {
    key.len() == 32 && key.bytes().all(|c| c.is_ascii_hexdigit())
}

pub fn path(data: &Path, key: &str) -> Result<PathBuf> {
    if key.is_empty() {
        Ok(data.join("platform.password"))
    } else if valid_key(key) {
        Ok(data.join(format!("smb-{key}.password")))
    } else {
        Err(invalid("Ungültige Projekt-ID"))
    }
}

fn default_user(key: &str, number: Option<u64>) -> String {
    if key.is_empty() {
        "owner".into()
    } else {
        number.map(|p| format!("vol{p}")).unwrap_or_default()
    }
}

fn validate(user: &str, password: &str) -> Result<()> {
    // Empty means the built-in name, which is based on the assigned number.
    if !user.is_empty() {
        if user.len() > 31
            || !user.as_bytes()[0].is_ascii_lowercase()
            || !user
                .bytes()
                .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || b"_-".contains(&c))
        {
            return Err(invalid(
                "Name mit a–z beginnen. Erlaubt sind a–z, 0–9, - und _ (max. 31 Zeichen).",
            ));
        }
        // Built-ins, the container's system accounts and Samba special names.
        if matches!(
            user,
            "owner"
                | "root"
                | "daemon"
                | "bin"
                | "sys"
                | "sync"
                | "games"
                | "man"
                | "lp"
                | "mail"
                | "news"
                | "uucp"
                | "proxy"
                | "www-data"
                | "backup"
                | "list"
                | "irc"
                | "nobody"
                | "ubuntu"
                | "agent"
                | "guest"
                | "administrator"
                | "samba"
                | "nobody4"
        ) || user
            .strip_prefix("vol")
            .is_some_and(|s| !s.is_empty() && s.bytes().all(|c| c.is_ascii_digit()))
        {
            return Err(invalid("Dieser Benutzername ist reserviert."));
        }
    }
    // smbpasswd and the Mac mount helper receive the password as a single line.
    if password.is_empty() {
        return Err(invalid("Bitte ein Kennwort eingeben."));
    }
    if password.len() > 96 {
        return Err(invalid(
            "Das Kennwort darf höchstens 96 UTF-8-Bytes lang sein.",
        ));
    }
    if password.chars().any(char::is_control) {
        return Err(invalid("Das Kennwort darf keine Steuerzeichen enthalten."));
    }
    Ok(())
}

pub fn load(data: &Path, key: &str, number: Option<u64>, create: bool) -> Result<Account> {
    let file = path(data, key)?;
    if create && !file.try_exists()? {
        let mut f = tempfile::NamedTempFile::new_in(data)?;
        writeln!(f, "{}", id()?)?;
        f.as_file().sync_all()?;
        f.persist_noclobber(&file).map_err(|e| e.error)?;
    }
    let mut f = File::options()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(file)?;
    let meta = f.metadata()?;
    if !meta.is_file()
        || meta.nlink() != 1
        || meta.mode() & 0o077 != 0
        || meta.uid() != unsafe { libc::getuid() }
        || meta.len() > 1024
    {
        return Err(invalid("Unsichere Zugangsdaten"));
    }
    let mut raw = String::new();
    std::io::Read::read_to_string(&mut f, &mut raw)?;
    if valid_key(raw.trim()) {
        return Ok(Account {
            user: default_user(key, number),
            password: raw.trim().into(),
            revision: "initial".into(),
        });
    }
    let corrupt = || invalid("Zugangsdaten beschädigt");
    let stored: Value = serde_json::from_str(&raw).map_err(|_| corrupt())?;
    let user = string(&stored, "user")?;
    let password = string(&stored, "password")?;
    let revision = string(&stored, "revision")?;
    if !valid_key(revision) {
        return Err(corrupt());
    }
    validate(user, password)?;
    Ok(Account {
        user: if user.is_empty() {
            default_user(key, number)
        } else {
            user.into()
        },
        password: password.into(),
        revision: revision.into(),
    })
}

pub fn save(data: &Path, key: &str, number: Option<u64>, input: &Value) -> Result<Account> {
    let existing = load(data, key, number, false)?;
    if string(input, "expected_revision")? != existing.revision {
        return Err(err(
            "REVISION_CONFLICT",
            "Die Zugangsdaten wurden inzwischen geändert. Bitte erneut öffnen.",
        ));
    }
    let name = string(input, "user")?;
    let user = if name == default_user(key, number) {
        ""
    } else {
        name
    };
    let password = string(input, "password")?;
    validate(user, password)?;
    // One SMB login can belong to several projects. Check inactive projects
    // too, since any of them may be published together in the next session.
    for entry in fs::read_dir(data)? {
        let filename = entry?.file_name();
        let Some(file) = filename.to_str() else {
            continue;
        };
        let other = if file == "platform.password" {
            ""
        } else if let Some(k) = file
            .strip_prefix("smb-")
            .and_then(|s| s.strip_suffix(".password"))
            .filter(|k| valid_key(k))
        {
            k
        } else {
            continue;
        };
        if key == other {
            continue;
        }
        let account = load(data, other, None, false)?;
        if user.is_empty() || user != account.user {
            continue;
        }
        if key.is_empty() || other.is_empty() {
            return Err(invalid(
                "„Alle Projekte“ braucht einen eigenen Benutzernamen. Bitte einen anderen Namen wählen.",
            ));
        }
        if password != account.password {
            return Err(invalid(
                "Ein anderes Projekt nutzt diesen Namen. Bitte dasselbe Kennwort eingeben oder den Namen ändern.",
            ));
        }
    }
    let mut f = tempfile::NamedTempFile::new_in(data)?;
    let stored = json!({"user":user, "password":password, "revision":id()?});
    serde_json::to_writer(&mut f, &stored)?;
    f.as_file().sync_all()?;
    f.persist(path(data, key)?).map_err(|e| e.error)?;
    File::open(data)?.sync_all()?;
    load(data, key, number, false)
}

pub fn forget(data: &Path, key: &str) {
    if valid_key(key) {
        let _ = fs::remove_file(data.join(format!("smb-{key}.password")));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn legacy_defaults_save_and_conflicts() {
        let tmp = tempfile::tempdir().unwrap();
        let data = tmp.path();
        let key = id().unwrap();
        let owner = load(data, "", None, true).unwrap();
        assert_eq!(owner.user, "owner");
        let project = load(data, &key, None, true).unwrap();
        assert!(project.user.is_empty());
        assert_eq!(
            load(data, &key, Some(24450), false).unwrap().user,
            "vol24450"
        );
        let mut input = json!({"user":"test_user-1", "password":"Test-Kennwort ü1!", "expected_revision":project.revision});
        let saved = save(data, &key, None, &input).unwrap();
        assert!(save(data, &key, None, &input).is_err());
        let reload = load(data, &key, Some(24450), false).unwrap();
        assert!(reload.user == "test_user-1" && reload.password == saved.password);
        assert_eq!(
            fs::metadata(path(data, &key).unwrap()).unwrap().mode() & 0o777,
            0o600
        );
        input["password"] = json!(id().unwrap());
        assert!(save(data, "", None, &input).is_err());
        assert!(load(data, "", None, false).unwrap().password == owner.password);
        input["user"] = json!("private");
        input["password"] = json!(saved.password);
        let updated = save(data, "", None, &input).unwrap();
        assert_eq!(updated.password, saved.password);
        forget(data, &key);
        assert!(!path(data, &key).unwrap().exists());
        input["expected_revision"] = json!(updated.revision);
        input["user"] = json!(saved.user);
        assert!(save(data, "", None, &input).is_ok());
    }
    #[test]
    fn projects_can_share_a_login_but_not_the_owner_identity() {
        let tmp = tempfile::tempdir().unwrap();
        let data = tmp.path();
        let a = id().unwrap();
        let b = id().unwrap();
        let owner = load(data, "", None, true).unwrap();
        for key in [&a, &b] {
            load(data, key, None, true).unwrap();
        }
        let mut input = json!({"user":"test", "password":"test", "expected_revision":"initial"});
        let first = save(data, &a, Some(24450), &input).unwrap();
        assert!(save(data, "", None, &input).is_err());
        input["password"] = json!("different");
        assert!(save(data, &b, None, &input).is_err());
        input["password"] = json!("test");
        let second = save(data, &b, None, &input).unwrap();
        assert_eq!(first.user, second.user);
        assert_eq!(first.password, second.password);
        assert_eq!(
            load(data, &a, None, false).unwrap().revision,
            first.revision
        );
        assert_eq!(
            load(data, "", None, false).unwrap().revision,
            owner.revision
        );
        input["user"] = json!("personal");
        save(data, "", None, &input).unwrap();
        input["expected_revision"] = json!(second.revision);
        assert!(save(data, &b, None, &input).is_err());
        input["user"] = json!("test");
        input["password"] = json!("different");
        assert!(save(data, &b, None, &input).is_err());
        input["user"] = json!("separate");
        save(data, &b, None, &input).unwrap();
        assert_eq!(load(data, &a, None, false).unwrap().password, "test");
    }
    #[test]
    fn custom_passwords_round_trip_verbatim() {
        let tmp = tempfile::tempdir().unwrap();
        let data = tmp.path();
        let key = id().unwrap();
        let mut account = load(data, &key, None, true).unwrap();
        for password in ["test", "x", " ü ", &"ü".repeat(48)] {
            let input =
                json!({"user":"test", "password":password, "expected_revision":account.revision});
            account = save(data, &key, None, &input).unwrap();
            assert_eq!(account.user, "test");
            assert_eq!(account.password, password);
        }
    }
    #[test]
    fn invalid_or_unsafe_credentials_are_rejected() {
        let tmp = tempfile::tempdir().unwrap();
        let secret = id().unwrap();
        for name in [
            "root", "owner", "vol24451", "setup\n", "agent", "a b", "a%U", "-option", "[homes]",
            "Guest",
        ] {
            assert!(validate(name, &secret).is_err());
        }
        for password in [
            "",
            "has-a-newline\ninside",
            "a\u{85}b",
            "0123456789ab\0cd",
            &"a".repeat(97),
            &"ü".repeat(49),
        ] {
            assert!(validate("tester", password).is_err());
        }
        let target = path(tmp.path(), "").unwrap();
        std::os::unix::fs::symlink("/dev/null", target).unwrap();
        assert!(load(tmp.path(), "", None, true).is_err());
        assert!(load(tmp.path(), "../x", None, true).is_err());
    }
}
