//! Exercise actual FUSE callbacks with an isolated user daemon.
use super::*;
use std::ffi::{CStr, CString};
use std::os::unix::ffi::OsStrExt;
use std::os::unix::fs::symlink;

#[track_caller]
fn denied<T>(result: io::Result<T>) {
    match result {
        Err(e)
            if matches!(
                e.kind(),
                io::ErrorKind::PermissionDenied | io::ErrorKind::NotFound
            ) => {}
        Err(e) => panic!("unexpected error: {e}"),
        Ok(_) => panic!("unexpectedly allowed operation"),
    }
}
pub fn cpath(p: &Path) -> CString {
    CString::new(p.as_os_str().as_bytes()).unwrap()
}
fn syscall(status: i32) -> io::Result<()> {
    if status == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}
pub fn fifo(p: &Path) -> io::Result<()> {
    syscall(unsafe { libc::mkfifo(cpath(p).as_ptr(), 0o600) })
}
pub fn xattr(p: &Path, key: &CStr, bytes: &[u8]) -> io::Result<()> {
    syscall(unsafe {
        libc::setxattr(
            cpath(p).as_ptr(),
            key.as_ptr(),
            bytes.as_ptr().cast(),
            bytes.len(),
            0,
        )
    })
}
fn utime(p: &Path, historical: bool) -> io::Result<()> {
    let times = libc::utimbuf {
        actime: 42,
        modtime: 42,
    };
    let target = if historical { &times } else { std::ptr::null() };
    syscall(unsafe { libc::utime(cpath(p).as_ptr(), target) })
}
fn chmod(file: &Path, mode: u32) {
    fs::set_permissions(file, fs::Permissions::from_mode(mode)).unwrap();
}
fn mode(file: &Path) -> u32 {
    fs::metadata(file).unwrap().mode() & 0o7777
}
pub fn names(dir: &Path) -> Vec<String> {
    let mut list = fs::read_dir(dir)
        .unwrap()
        .map(|e| e.unwrap().file_name().into_string().unwrap())
        .collect::<Vec<_>>();
    list.sort();
    list
}

pub fn exercise(binary: &str) {
    let lab = Sandbox::new("ops");
    let base = lab.path();
    let source = base.join("source");
    for folder in ["a", "b", "restricted"] {
        fs::create_dir_all(source.join(folder)).unwrap();
    }
    for name in [
        "a/original",
        "a/other",
        "a/.env",
        "a/locked",
        "a/script",
        "b/protected",
    ] {
        fs::write(source.join(name), "old\n").unwrap();
    }
    let script = source.join("a/script");
    let source_original = source.join("a/original");
    chmod(&script, 0o700);
    chmod(&source_original, 0o644);
    chmod(&source.join("a/locked"), 0o400);
    symlink("original", source.join("a/symlink")).unwrap();
    let secrets = [".ENV.local", ".NpmRc", "ID_RSA", "cert.P12", "output.LOG"];
    for name in secrets {
        fs::write(source.join("a").join(name), "hidden").unwrap();
    }

    let proc = Daemon::start(binary, 10);
    let rules = json!([
      {"path":"/","scope":"subtree","visible":"allow","read":"allow","write":"allow","create":"allow","delete":"deny"},
      {"path":"/b/protected","scope":"self","write":"deny","delete":"deny"},
      {"path":"/restricted","scope":"subtree","create":"deny","delete":"deny"}
    ]);
    let profile = json!({"schema":1,"name":"Save","source":source,"mode":"direct","rules":rules,"exclude":["*.log"]});
    let key = call!("profile.save","profile":profile)["id"].clone();
    let mount = |revision| {
        PathBuf::from(strval(
            &call!("session.mount","profile_id":key,"expected_revision":revision,"confirm_direct":true)
                ["path"],
        ))
    };
    let view = mount(1);
    let a = view.join("a");
    for name in secrets {
        denied(fs::read(a.join(name)));
        denied(fs::write(a.join(name), "overwritten"));
        assert_eq!(fs::read(source.join("a").join(name)).unwrap(), b"hidden");
    }
    denied(fs::write(a.join("another.P12"), "new"));
    assert!(!source.join("a/another.P12").exists());

    let rows = call!("session.list");
    let mut stats = json!({"profile_id":key,"session_id":one(&rows)["session_id"]});
    assert_eq!(
        checked(rpc("access.stats", stats.clone()))["enabled"],
        false
    );
    stats["enabled"] = json!(true);
    checked(rpc("access.stats", stats.clone()));
    stats.as_object_mut().unwrap().remove("enabled");
    let original = a.join("original");
    utime(&source_original, true).unwrap();
    success(Command::new("touch").arg(&original));
    assert!(fs::metadata(&source_original).unwrap().mtime() > 42);
    denied(utime(&original, true));
    denied(fs::set_permissions(
        &original,
        fs::Permissions::from_mode(0o777),
    ));
    for name in ["b/protected", "a/symlink", "a"] {
        denied(utime(&view.join(name), false));
    }
    denied(fs::rename(a.join("other"), &original));
    let temp = a.join("temp");
    fs::write(&temp, "replacement\n").unwrap();
    for target in [
        "a/.env",
        "a/locked",
        "a/script",
        "a/symlink",
        "b/different",
        "a/not-present",
    ] {
        denied(fs::rename(&temp, view.join(target)));
    }
    denied(fs::remove_file(&temp));
    let old = File::open(&original).unwrap();
    fs::rename(&temp, &original).unwrap();
    assert_eq!(
        old.read_at(&mut [0], 0).unwrap_err().raw_os_error(),
        Some(libc::ESTALE)
    );
    if let Err(e) = close(old) {
        assert_eq!(e.raw_os_error(), Some(libc::ESTALE));
    }
    assert_eq!(fs::read(&original).unwrap(), b"replacement\n");
    assert_eq!(mode(&source_original), 0o644);
    denied(fs::remove_file(&original));

    // Host cleanup of an abandoned save must not poison future saves.
    fs::write(&temp, "abandoned\n").unwrap();
    fs::remove_file(source.join("a/temp")).unwrap();
    for text in ["replacement\n", "saved again\n", "replacement\n"] {
        fs::write(&temp, text).unwrap();
        fs::rename(&temp, &original).unwrap();
        assert_eq!(fs::read_to_string(&source_original).unwrap(), text);
    }
    assert_eq!(mode(&source_original), 0o644);
    success(
        Command::new("sed")
            .args(["-i", "s/replacement/saved/"])
            .arg(&original),
    );
    assert_eq!(fs::read(&source_original).unwrap(), b"saved\n");
    assert_eq!(names(&a), ["locked", "original", "other", "script"]);
    println!("Current timestamps, sed -i, mode preservation, no general delete OK");

    let data = base.join("payload");
    fs::write(&data, "copy probe").unwrap();
    utime(&data, true).unwrap();
    success(Command::new("cp").arg(&data).arg(a.join("plain")));
    assert_eq!(fs::read(source.join("a/plain")).unwrap(), b"copy probe");
    let preserve = Command::new("cp")
        .arg("-p")
        .arg(&data)
        .arg(a.join("preserved"))
        .output()
        .unwrap();
    assert!(!preserve.status.success());
    assert_ne!(
        fs::metadata(source.join("a/preserved")).unwrap().mtime(),
        42
    );
    let archive = base.join("bundle.tar");
    success(
        Command::new("tar")
            .arg("-cf")
            .arg(&archive)
            .arg("-C")
            .arg(base)
            .arg("payload"),
    );
    success(
        Command::new("tar")
            .args(["--no-same-owner", "--no-same-permissions", "-xm", "-f"])
            .arg(&archive)
            .arg("-C")
            .arg(&a),
    );
    assert_eq!(fs::read(source.join("a/payload")).unwrap(), b"copy probe");
    println!("cp and tar without metadata OK, cp -p refused");
    let activity = checked(rpc("access.stats", stats.clone()));
    for key in ["read", "write", "failed"] {
        assert!(activity[key].as_u64().unwrap() > 0);
    }
    assert_eq!(activity["rename"], 5);
    assert!(!activity.to_string().contains("original"));
    stats["enabled"] = json!(false);
    for value in checked(rpc("access.stats", stats))
        .as_object()
        .unwrap()
        .values()
    {
        assert!(*value == false || *value == 0);
    }
    call!("session.revoke","profile_id":key);
    let mut profile = call!("profile.get","profile_id":key)["profile"].clone();
    profile["rules"][0]["delete"] = json!("allow");
    call!("profile.save","profile":profile,"profile_id":key,"expected_revision":1);

    let view = mount(2);
    let a = view.join("a");
    denied(fs::rename(&a, view.join("renamed")));
    for target in ["b/.env", "b/protected", "restricted/file"] {
        denied(fs::rename(a.join("other"), view.join(target)));
    }
    fs::rename(a.join("other"), view.join("b/moved")).unwrap();
    assert_eq!(fs::read(source.join("b/moved")).unwrap(), b"old\n");
    assert_eq!(fs::read(source.join("a/.env")).unwrap(), b"old\n");

    // New files may adopt ordinary permission bits, never set-id.
    let temp = a.join("temp");
    for (name, bits) in [
        ("a/script", 0o755),
        ("a/original", 0o644),
        ("a/locked", 0o440),
        ("b/moved", 0o4750),
    ] {
        let file = source.join(name);
        chmod(&file, bits);
        fs::write(&temp, name).unwrap();
        fs::rename(&temp, view.join(name)).unwrap();
        assert_eq!(fs::read_to_string(&file).unwrap(), name);
        assert_eq!(mode(&file), bits & 0o777);
    }
    // macOS removes first, editors also rename to a backup.
    for (name, bits) in [("a/script", 0o750), ("a/original", 0o664)] {
        for backup in [false, true] {
            for direct in [false, true] {
                let file = source.join(name);
                let exposed = view.join(name);
                chmod(&file, bits);
                if backup {
                    fs::rename(&exposed, a.join("backup")).unwrap();
                } else {
                    fs::remove_file(&exposed).unwrap();
                }
                if direct {
                    fs::write(&exposed, "new").unwrap();
                } else {
                    fs::write(&temp, "new").unwrap();
                    fs::rename(&temp, &exposed).unwrap();
                }
                assert_eq!(fs::read(&file).unwrap(), b"new");
                assert_eq!(mode(&file), bits);
            }
        }
    }
    assert_eq!(mode(&source.join("a/backup")), 0o664);
    fs::write(a.join("fresh"), "new").unwrap();
    assert_eq!(mode(&source.join("a/fresh")), 0o600);
    // Replacing a file with an owner's private one must not expose it.
    fs::write(source.join("a/private"), "private").unwrap();
    chmod(&source.join("a/private"), 0o600);
    fs::remove_file(a.join("original")).unwrap();
    fs::rename(a.join("private"), a.join("original")).unwrap();
    assert_eq!(fs::read(&source_original).unwrap(), b"private");
    assert_eq!(mode(&source_original), 0o600);
    // An ACL's group bits encode the mask. Never apply them without the ACL.
    chmod(&script, 0o640);
    let mut acl = 2u32.to_le_bytes().to_vec();
    for (tag, rights, who) in [
        (1u16, 6u16, u32::MAX),
        (2, 6, 65534),
        (4, 0, u32::MAX),
        (16, 6, u32::MAX),
        (32, 0, u32::MAX),
    ] {
        acl.extend(tag.to_le_bytes());
        acl.extend(rights.to_le_bytes());
        acl.extend(who.to_le_bytes());
    }
    xattr(&script, c"system.posix_acl_access", &acl).unwrap();
    assert_eq!(mode(&script) & 0o777, 0o660);
    fs::write(&temp, "acl").unwrap();
    fs::rename(&temp, a.join("script")).unwrap();
    assert_eq!(mode(&script), 0o600);
    println!("Mode adopted only for files created in this view OK");
    call!("session.revoke","profile_id":key);
    println!("Cross-directory moves and denied destinations OK");
    proc.stop(20);
}
