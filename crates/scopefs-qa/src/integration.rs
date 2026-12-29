//! End-to-end CLI, IPC, container and FUSE tests on fresh synthetic data.
use super::*;
use std::ffi::OsStr;
use std::os::unix::ffi::OsStrExt;
use std::os::unix::fs::{symlink, FileTypeExt};

const PROBE: &str = r#"
test "$(id -u)" = 0
grep -Eq "^[[:space:]]*0[[:space:]]+$1[[:space:]]+1$" /proc/self/uid_map
grep -Eq "^CapEff:[[:space:]]+0+$" /proc/self/status
for bin in cat ls grep mv rm truncate; do command -v "$bin" >/dev/null; done
shift
for item; do test ! -e "$item"; done
cat composer.json src/Allowed.php src/Protected.php >/dev/null
printf 'probe\n' >src/scopefs-probe.txt
grep -qx probe src/scopefs-probe.txt
rm src/scopefs-probe.txt
entries="$(ls -A .)"
if printf '%s\n' "$entries" | grep -Fxq .env; then exit 10; fi
for file in .env src/.env.local config/.env.local .git/config private.txt src/link src/hard src/fifo; do
  if cat "$file" >/dev/null 2>&1; then exit 11; fi
done
if (printf x >composer.json) 2>/dev/null; then exit 14; fi
if (printf x >src/Protected.php) 2>/dev/null; then exit 15; fi
if truncate -s 0 src/Protected.php 2>/dev/null; then exit 16; fi
if rm src/Protected.php 2>/dev/null; then exit 17; fi
echo changed >src/.tmp
if mv -f src/.tmp src/Protected.php 2>/dev/null; then exit 18; fi
mv -f src/.tmp src/Allowed.php
grep -qx changed src/Allowed.php
"#;

fn expect(code: i32, args: &[&str]) {
    command_code("scopefsctl", args, code);
}
fn ipc(key: &Value, p: &Value) {
    {
        let mut s = connect(30).unwrap();
        let q = request("system.info", json!({}));
        s.write_all(&q[..5]).unwrap();
        pause(20);
        s.write_all(&[&q[5..], b"{\n", &q].concat()).unwrap();
        let mut reader = BufReader::new(s);
        for expected in [true, false, true] {
            assert_eq!(response(&mut reader).get("result").is_some(), expected);
        }
    }
    {
        let mut s = connect(30).unwrap();
        let mut buf = vec![b'x'; 1_048_576];
        buf.push(b'\n');
        s.write_all(&buf).unwrap();
        assert_eq!(
            response(&mut BufReader::new(s))["error"]["code"],
            "TOO_LARGE"
        );
    }
    thread::scope(|scope| {
        let handles = [0, 1].map(|_| {
            scope.spawn(|| {
                rpc(
                    "profile.save",
                    json!({"profile":p,"profile_id":key,"expected_revision":1}),
                )
            })
        });
        let results = handles.map(|h| h.join().unwrap());
        assert_eq!(
            results.iter().filter(|r| r.get("result").is_some()).count(),
            1
        );
        assert_eq!(
            results
                .iter()
                .filter(|r| r["error"]["code"] == "REVISION_CONFLICT")
                .count(),
            1
        );
    });
    println!("I02 OK");
}

fn mount(name: &str, direct: bool) -> PathBuf {
    let mut args = vec!["mount", name];
    if direct {
        args.push("--confirm-direct");
    }
    args.push("--print-path");
    let result = PathBuf::from(ctl(&args));
    assert!(result.is_absolute());
    success(Command::new("mountpoint").arg("-q").arg(&result));
    assert_eq!(
        command_code(
            "findmnt",
            &["-rnM", path(&result), "-o", "FSTYPE,SOURCE"],
            0
        ),
        "fuse.scopefs scopefs"
    );
    result
}

fn wait_message(out: &mut BufReader<std::process::ChildStdout>, word: &str) {
    let mut poll = libc::pollfd {
        fd: out.get_ref().as_raw_fd(),
        events: libc::POLLIN,
        revents: 0,
    };
    assert_eq!(unsafe { libc::poll(&mut poll, 1, 40000) }, 1);
    let mut line = String::new();
    out.read_line(&mut line).unwrap();
    assert_eq!(line, format!("{word}\n"));
}

fn revoke_and_remount(name: &str, m: &Path) -> PathBuf {
    let mut proc = Daemon(
        Command::new("scripts/agent")
            .arg(m)
            .arg("/bin/hold")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .unwrap(),
    );
    let mut out = BufReader::new(proc.0.stdout.take().unwrap());
    let mut input = proc.0.stdin.take().unwrap();
    wait_message(&mut out, "ready");
    assert_eq!(json_ctl(&["revoke", name])["status"], "blocked_busy");
    let denied = output(
        timed(30, "scripts/agent")
            .arg(m)
            .args(["sh", "-c", "exit 0"]),
        None,
    );
    assert_eq!(denied.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&denied.stderr).contains("Keine aktive"));
    input.write_all(b"a").unwrap();
    wait_message(&mut out, "blocked");
    let fresh = mount(name, true);
    assert_ne!(fresh, m);
    input.write_all(b"b").unwrap();
    wait_message(&mut out, "blocked");
    assert!(wait_for(40, || proc.0.try_wait().unwrap()).success());
    assert_eq!(
        fs::read_to_string(fresh.join("src/Allowed.php")).unwrap(),
        "changed\n"
    );
    ctl(&["cleanup", name]);
    println!("F06 OK");
    fresh
}

fn many_files(src: &Path, mount: &Path, key: &Value) {
    let dir = src.join("src/large");
    fs::create_dir(&dir).unwrap();
    let mut expected = Vec::new();
    for i in 0..600 {
        expected.push(i.to_string());
        File::create(dir.join(i.to_string())).unwrap();
    }
    for i in 0..100 {
        File::create(dir.join(format!(".env{i}"))).unwrap();
    }
    expected.sort();
    assert_eq!(files::names(&mount.join("src/large")), expected);
    let mut rows = Vec::new();
    let mut offset = 0;
    loop {
        let page =
            call!("tree.list","profile_id":key,"path":"/src/large","preview":true,"offset":offset);
        assert!(list(&page["entries"]).len() <= 200);
        rows.extend(
            list(&page["entries"])
                .iter()
                .map(|e| strval(&e["name"]).to_owned()),
        );
        if page["next"].is_null() {
            break;
        }
        let next = page["next"].as_u64().unwrap();
        assert!(next > offset);
        offset = next;
    }
    assert_eq!(rows, expected);
    thread::scope(|scope| {
        for i in 0..4 {
            scope.spawn(move || {
                let target = mount.join(format!("src/item{i}"));
                let tmp = mount.join(format!("src/tmp{i}"));
                for k in 0..12 {
                    fs::write(&tmp, k.to_string()).unwrap();
                    fs::rename(&tmp, &target).unwrap();
                    assert_eq!(fs::read_to_string(&target).unwrap(), k.to_string());
                }
            });
        }
    });
    println!("F08 OK");
}

fn restricted_operations(m: &Path) {
    for target in ["src/link", "src/hard", "src/fifo", "src/Protected.php"] {
        let probe = m.join("src/probe");
        fs::write(&probe, "x").unwrap();
        fs::rename(&probe, m.join(target)).unwrap_err();
        fs::remove_file(probe).unwrap();
    }
    let evil = m.join("src/evil");
    let allowed = m.join("src/Allowed.php");
    symlink("/tmp", &evil).unwrap_err();
    fs::hard_link(&allowed, &evil).unwrap_err();
    files::fifo(&evil).unwrap_err();
    fs::set_permissions(&allowed, fs::Permissions::from_mode(0o777)).unwrap_err();
    files::xattr(&allowed, c"user.test", b"x").unwrap_err();
}

fn moves(m: &Path, src: &Path) {
    // These names are hidden, but must never become writable by O_EXCL.
    for name in ["src/hard", "src/link", "src/fifo"] {
        File::options()
            .write(true)
            .create_new(true)
            .open(m.join(name))
            .unwrap_err();
    }
    let protected = m.join("src/Protected.php");
    File::options()
        .read(true)
        .write(true)
        .truncate(true)
        .open(&protected)
        .unwrap_err();
    assert_eq!(
        unsafe { libc::truncate(files::cpath(&protected).as_ptr(), 0) },
        -1
    );
    let moved = m.join("tests/moved.txt");
    fs::write(m.join("src/move.txt"), "move").unwrap();
    fs::rename(m.join("src/move.txt"), &moved).unwrap();
    assert_eq!(
        fs::read_to_string(src.join("tests/moved.txt")).unwrap(),
        "move"
    );
    for target in ["src/Protected.php", "src/.env", "config/denied"] {
        fs::rename(&moved, m.join(target)).unwrap_err();
    }
    fs::remove_file(moved).unwrap();
    let dir = m.join("src/dir");
    fs::create_dir(&dir).unwrap();
    fs::rename(&dir, m.join("src/other")).unwrap_err();
    let hidden = src.join("src/dir/.env");
    File::create(&hidden).unwrap();
    fs::remove_dir(&dir).unwrap_err();
    fs::remove_file(hidden).unwrap();
    fs::remove_dir(dir).unwrap();
    let file = m.join("src/replace");
    fs::write(&file, "demo").unwrap();
    let fd = File::options().read(true).write(true).open(&file).unwrap();
    fs::rename(&file, m.join("src/renamed")).unwrap();
    fd.read_at(&mut [0], 0).unwrap_err();
    fd.write_at(b"x", 0).unwrap_err();
    let _ = close(fd);
    assert_eq!(fs::read_to_string(src.join("src/renamed")).unwrap(), "demo");
    println!("F04 OK");
}

fn read_only(other: &Path) {
    let allowed = other.join("src/Allowed.php");
    assert!(!fs::read_to_string(&allowed).unwrap().is_empty());
    fs::write(&allowed, "bad").unwrap_err();
    File::create(other.join("src/temp")).unwrap_err();
    fs::rename(&allowed, other.join("src/temp")).unwrap_err();
    fs::remove_file(&allowed).unwrap_err();
    success(timed(40,"scripts/agent").arg(other).args(["sh","-ec",
        r#"cat src/Allowed.php >/dev/null; grep -Eq " /workspace ro," /proc/self/mountinfo; grep -Eq "^NoNewPrivs:[[:space:]]+1$" /proc/self/status"#]));
    println!("F05 OK · read-only container and NoNewPrivs");
}

fn check_sources(p: &Value, key: &Value, src: &Path) {
    for invalid in [
        PathBuf::from("/"),
        runtime(),
        home(),
        home().join(".local/share/scopefs"),
        "/proc".into(),
        "/sys".into(),
        "/dev".into(),
        src.join("src/link"),
    ] {
        let mut invalid_profile = p.clone();
        invalid_profile["source"] = json!(invalid);
        assert!(
            rpc("policy.validate", json!({"profile":invalid_profile}))
                .get("error")
                .is_some(),
            "{invalid:?}"
        );
    }
    println!("Source exclusions OK");
    let mut invalid = p.clone();
    invalid["rules"] = json!([{"path":"/","scope":"self","read":"yes"}]);
    assert!(rpc("policy.validate", json!({"profile":invalid}))
        .get("error")
        .is_some());
    let mut unsafe_profile = p.clone();
    unsafe_profile["exclude"] = json!([]);
    assert!(rpc(
        "profile.save",
        json!({"profile":unsafe_profile,"profile_id":key,"expected_revision":1})
    )
    .get("error")
    .is_some());
}

pub fn exercise() {
    let _image = env::var("SCOPEFS_TEST_IMAGE").unwrap();
    let tmp = tmp("test");
    let base = tmp.path();
    expect(
        1,
        &["profile", "import", path(&base.join("does-not-exist"))],
    );
    let src = base.join("project");
    let name = format!("PHP Coding {}", base.file_name().unwrap().to_str().unwrap());
    let p = fixture(&src, &name, "direct");
    let file = base.join("profile.json");
    write_json(&file, &p);
    let key = json_ctl(&["profile", "import", path(&file)])["id"].clone();
    let mut names = vec![name.clone()];
    let foreign = base.join("outside");
    fs::write(&foreign, "outside").unwrap();
    symlink(&foreign, src.join("src/link")).unwrap();
    fs::hard_link(&foreign, src.join("src/hard")).unwrap();
    files::fifo(&src.join("src/fifo")).unwrap();
    File::create(src.join("src").join(OsStr::from_bytes(b"\xff"))).unwrap();
    let mut hidden = vec![
        ".env",
        "config/.env.local",
        "src/.env.local",
        ".git/config",
        "private.txt",
        "src/link",
        "src/hard",
    ];
    let mut protected = hidden.clone();
    protected.extend(["composer.json", "src/Protected.php"]);
    let snapshot = || {
        protected
            .iter()
            .map(|name| {
                let path = src.join(name);
                (fs::metadata(&path).unwrap().ino(), fs::read(&path).unwrap())
            })
            .collect::<Vec<_>>()
    };
    let before = snapshot();
    hidden.push("src/fifo");
    let submount = src.join("src/mounted");
    fs::create_dir(&submount).unwrap();
    let with_mount = flag("SCOPEFS_VM_FIXTURE");
    if with_mount {
        success(
            Command::new("sudo")
                .args([
                    "mount",
                    "-t",
                    "tmpfs",
                    "-o",
                    &format!("uid={},mode=700", unsafe { libc::getuid() }),
                    "tmpfs",
                ])
                .arg(&submount),
        );
    } else {
        println!("F04 Unter-Mount ausgelassen (SCOPEFS_VM_FIXTURE=1 nur in der VM)");
    }

    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        if with_mount {
            fs::write(submount.join("outside"), "external").unwrap();
            hidden.push("src/mounted/outside");
        }
        expect(5, &["profile", "import", path(&file)]);
        expect(
            3,
            &[
                "explain",
                &name,
                "/src/Protected.php",
                "--operation",
                "write",
            ],
        );
        expect(
            2,
            &["explain", &name, "/src/../file", "--operation", "read"],
        );
        expect(2, &["mount", &name]);
        check_sources(&p, &key, &src);
        ipc(&key, &p);
        assert_eq!(
            json_ctl(&["profile", "export", &name])["source"],
            path(&src)
        );
        let alias = format!("{name} second");
        let mut other = fixture(&base.join("other"), &alias, "read_only");
        write_json(&file, &other);
        ctl(&["profile", "import", path(&file)]);
        names.push(alias.clone());
        let other_mount = mount(&alias, false);
        let m = mount(&name, true);
        expect(5, &["mount", &name, "--confirm-direct"]);
        reject!("BUSY","profile.save","profile_id":key,"expected_revision":2,"profile":p);
        let sibling = format!("{name} nested");
        for root in [src.as_path(), &src.join("src"), base] {
            other["name"] = json!(sibling);
            other["source"] = json!(root);
            write_json(&file, &other);
            ctl(&["profile", "import", path(&file)]);
            names.push(sibling.clone());
            expect(5, &["mount", &sibling]);
            ctl(&["profile", "delete", &sibling]);
            names.pop();
        }
        assert!(
            call!("tree.list","profile_id":key,"path":"/src","preview":false)["skipped"]
                .as_u64()
                .unwrap()
                >= 4
        );
        assert!(list(
            &call!("tree.list","profile_id":key,"path":"/.git","preview":true)["entries"]
        )
        .is_empty());
        assert!(hidden.iter().all(|h| src.join(h).exists()));
        assert!(
            other_mount.join("composer.json").is_file()
                && fs::metadata(socket()).unwrap().file_type().is_socket()
        );
        {
            let marker = Builder::new().prefix("marker-").tempfile_in(base).unwrap();
            marker.as_file().write_all(b"demo").unwrap();
            let home_marker = if with_mount {
                home().join(marker.path().file_name().unwrap())
            } else {
                marker.path().to_owned()
            };
            if with_mount {
                File::create_new(&home_marker)
                    .unwrap()
                    .write_all(b"demo")
                    .unwrap();
            }
            let status = timed(80, "scripts/agent")
                .arg(&m)
                .args(["sh", "-eu", "-c", PROBE, "agent"])
                .arg(unsafe { libc::getuid() }.to_string())
                .arg(socket())
                .arg(&home_marker)
                .arg(&other_mount)
                .arg(&src)
                .status();
            if with_mount {
                fs::remove_file(home_marker).unwrap();
            }
            assert!(status.unwrap().success());
        }
        assert_eq!(
            fs::read_to_string(src.join("src/Allowed.php")).unwrap(),
            "changed\n"
        );
        assert_eq!(before, snapshot());
        println!("F01 F02 F03 I01 OK");
        for h in &hidden {
            assert!(src.join(h).exists());
            assert_eq!(
                fs::metadata(m.join(h)).unwrap_err().kind(),
                io::ErrorKind::NotFound,
                "{h}"
            );
        }
        restricted_operations(&m);
        assert_eq!(before, snapshot());
        let preview = call!("tree.list","profile_id":key,"path":"/","preview":true);
        let mut entries: Vec<_> = list(&preview["entries"])
            .iter()
            .map(|e| strval(&e["name"]))
            .collect();
        entries.sort();
        assert_eq!(entries, files::names(&m));
        moves(&m, &src);
        assert_eq!(before, snapshot());
        read_only(&other_mount);
        let fresh = revoke_and_remount(&name, &m);
        many_files(&src, &fresh, &key);
        assert_eq!(before, snapshot());
        assert!(!list(&json_ctl(&["audit", &name, "--limit", "20"])).is_empty());
    }));
    if with_mount {
        success(Command::new("sudo").arg("umount").arg(submount));
    }
    for n in names {
        ctl(&["revoke", &n]);
        ctl(&["cleanup", &n]);
        ctl(&["profile", "delete", &n]);
    }
    if let Err(e) = result {
        std::panic::resume_unwind(e);
    }
}
