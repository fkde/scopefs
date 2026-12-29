//! Daemon lifecycle, bounded resources, and atomic share changes.
use super::*;
use rusqlite::Connection;
use std::os::unix::process::CommandExt;

pub fn crash() {
    assert_eq!(json_ctl(&["status"]), json!([]));
    let dir = tmp("crash");
    let file = dir.path().join("crash.json");
    write_json(
        &file,
        &fixture(&dir.path().join("project"), "F07", "read_only"),
    );
    ctl(&["profile", "import", path(&file)]);
    let mount = PathBuf::from(ctl(&["mount", "F07", "--print-path"]));
    let manifest = mount.join("composer.json");
    let fd = File::open(&manifest).unwrap();
    let pid = service_pid();
    assert!(pid > 1);
    assert_eq!(
        fs::canonicalize(format!("/proc/{pid}/exe")).unwrap(),
        Path::new("/usr/bin/scopefsd")
    );
    assert_eq!(unsafe { libc::kill(pid, libc::SIGKILL) }, 0);
    pause(500);
    assert!(fd.read_at(&mut [0], 0).is_err());
    assert!(fs::read(&manifest).is_err());
    command_code("scopefsctl", &["doctor"], 4);
    until(25, || {
        let new = service_pid();
        new > 1
            && new != pid
            && Command::new("scopefsctl")
                .arg("doctor")
                .stdout(Stdio::null())
                .status()
                .unwrap()
                .success()
    });
    assert!(!runtime().join("lan.json").exists());
    assert_eq!(json_ctl(&["status"]), json!([]));
    if let Err(e) = close(fd) {
        assert_eq!(e.raw_os_error(), Some(libc::ENOTCONN));
    }
    let present = || {
        fs::read_dir(mount.parent().unwrap())
            .unwrap()
            .any(|e| e.unwrap().path() == mount)
    };
    if present() {
        success(Command::new("systemctl").args(["--user", "restart", "scopefsd.service"]));
        pause(1000);
    }
    assert!(!present());
    assert_eq!(json_ctl(&["status"]), json!([]));
    ctl(&["profile", "delete", "F07"]);
    println!("F07 OK");
}

fn limits(pid: i32) -> libc::rlimit {
    let mut limit = libc::rlimit {
        rlim_cur: 0,
        rlim_max: 0,
    };
    assert_eq!(
        unsafe { libc::prlimit(pid, libc::RLIMIT_NOFILE, std::ptr::null(), &mut limit) },
        0
    );
    limit
}
fn set_limits(soft: u64, hard: u64) -> io::Result<()> {
    let new = libc::rlimit {
        rlim_cur: soft,
        rlim_max: hard,
    };
    if unsafe { libc::setrlimit(libc::RLIMIT_NOFILE, &new) } == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}
fn start_limited(binary: &str, hard: u64) -> Daemon {
    let mut cmd = Command::new(binary);
    // Only the async-signal-safe setrlimit syscall runs in the child.
    unsafe {
        cmd.pre_exec(move || set_limits(1024, hard));
    }
    Daemon::spawn(&mut cmd, 10)
}
fn permission(error: io::Error) {
    assert_eq!(error.kind(), io::ErrorKind::PermissionDenied, "{error}");
}

pub fn descriptors(binary: &str) {
    const FILES: usize = 3000;
    let hard = limits(0).rlim_max;
    assert!(hard > 4096);
    let lab = Sandbox::new("files");
    let db = lab.path().join("data/scopefs/scopefs.sqlite3");
    let source = lab.path().join("project");
    smb::populate(&source, FILES);
    // A raised limit must not mask leaked descriptors during traversal.
    let proc = start_limited(binary, 1024);
    let key = call!("profile.save","profile":profile("Files",&source))["id"].clone();
    let mount = || {
        PathBuf::from(strval(
            &call!("session.mount","profile_id":key,"expected_revision":1)["path"],
        ))
    };
    let view = mount();
    let before = open_fds(proc.0.id());
    let mut visited = 0;
    for dir in fs::read_dir(&view).unwrap() {
        for file in fs::read_dir(dir.unwrap().path()).unwrap() {
            let file = file.unwrap().path();
            assert_eq!(
                fs::read_to_string(&file).unwrap(),
                file.file_stem().unwrap().to_str().unwrap()
            );
            visited += 1;
        }
    }
    assert_eq!(visited, FILES);
    let after = open_fds(proc.0.id());
    assert!(after < before + 50, "{before} -> {after}");
    println!("{visited} files read, descriptors {before} -> {after} OK");
    fs::write(source.join("dir0/new"), "changed").unwrap();
    fs::rename(source.join("dir0/new"), source.join("dir0/7.txt")).unwrap();
    assert_eq!(
        fs::read_to_string(view.join("dir0/7.txt")).unwrap(),
        "changed"
    );
    // Hold a descriptor so the kernel cannot forget the old object before
    // the next lookup. This covers the editor-save race deterministically.
    let replaced = view.join("dir0/7.txt");
    let original = File::open(&replaced).unwrap();
    fs::write(source.join("dir0/new"), "replacement").unwrap();
    fs::rename(source.join("dir0/new"), source.join("dir0/7.txt")).unwrap();
    assert_eq!(fs::read_to_string(&replaced).unwrap(), "replacement");
    assert_eq!(
        original.read_at(&mut [0], 0).unwrap_err().raw_os_error(),
        Some(libc::ESTALE)
    );
    drop(original);
    assert_eq!(fs::read_to_string(&replaced).unwrap(), "replacement");
    println!("Replaced source file is readable OK");

    let mut held = Vec::new();
    loop {
        assert!(held.len() < 1000, "open files are not limited");
        match File::open(view.join(format!("dir0/{}.txt", held.len() % 100))) {
            Ok(file) => held.push(file),
            Err(e) => {
                assert_eq!(e.raw_os_error(), Some(libc::EMFILE));
                break;
            }
        }
    }
    let count = held.len();
    assert!(count > 0);
    assert_eq!(list(&call!("session.list")).len(), 1);
    assert_eq!(
        call!("session.revoke","profile_id":key)["status"],
        "blocked_busy"
    );
    for fd in held {
        permission(fd.read_at(&mut [0], 0).unwrap_err());
        permission(close(fd).unwrap_err());
    }
    until(10, || {
        call!("session.cleanup","profile_id":key)["status"] == "inactive"
    });
    println!("Revocation with {count} open files OK");

    set_limits(4096, hard).unwrap();
    let mut crowd = Vec::new();
    for _ in 0..1100 {
        // Bound each connect even when the daemon's accept queue is full.
        let sock =
            socket2::Socket::new(socket2::Domain::UNIX, socket2::Type::STREAM, None).unwrap();
        if sock
            .connect_timeout(&socket2::SockAddr::unix(socket()).unwrap(), seconds(5))
            .is_err()
        {
            break;
        }
        crowd.push(sock);
    }
    let n = crowd.len();
    until(10, || open_fds(proc.0.id()) >= 1023);
    drop(crowd);
    assert!(Path::new(&format!("/proc/{}", proc.0.id())).exists());
    until(20, || open_fds(proc.0.id()) < before + 50);
    assert_eq!(call!("session.list"), json!([]));
    println!("{n} simultaneous connections survived OK");
    proc.stop(20);

    let proc = start_limited(binary, hard);
    let limit = limits(proc.0.id() as i32);
    assert_eq!((limit.rlim_cur, limit.rlim_max), (hard, hard));
    println!("Soft limit raised OK");
    // Inject a failed durable revoke in this private test database only.
    {
        let c = Connection::open(&db).unwrap();
        c.execute(
            "INSERT INTO volume_exports(profile_id, port, revision) VALUES(?,24450,1)",
            [strval(&key)],
        )
        .unwrap();
        c.execute_batch(
            "CREATE TRIGGER reject_disable BEFORE UPDATE ON volume_exports
                         BEGIN SELECT RAISE(FAIL, 'test write failure'); END",
        )
        .unwrap();
    }
    let fd = File::open(mount().join("dir0/7.txt")).unwrap();
    reject!("REVOKE_PERSIST","session.revoke","profile_id":key);
    permission(fd.read_at(&mut [0], 0).unwrap_err());
    if let Err(e) = close(fd) {
        permission(e);
    }
    Connection::open(&db)
        .unwrap()
        .execute_batch("DROP TRIGGER reject_disable")
        .unwrap();
    proc.stop(20);
    let proc = start_limited(binary, hard);
    assert_eq!(call!("session.list"), json!([]));
    assert_eq!(call!("system.doctor")["recovered"], true);
    let revision: Option<i64> = Connection::open(&db)
        .unwrap()
        .query_row("SELECT revision FROM volume_exports", [], |row| row.get(0))
        .unwrap();
    assert_eq!(revision, None);
    proc.stop(20);
    println!("Failed durable revocation survives restart OK");
}

pub fn shares(binary: &str) {
    let lab = Sandbox::new("batch");
    let lan = runtime().join("lan.json");
    let proc = Daemon::start(binary, 20);
    let [first, second, third] = ["first", "second", "third"].map(|name| {
        let folder = lab.path().join(name);
        fs::create_dir(&folder).unwrap();
        fs::write(folder.join("visible"), name).unwrap();
        let key = call!("profile.save","profile":profile(name,&folder))["id"].clone();
        json!({"profile_id":key,"expected_revision":1})
    });
    let row = one(&call!("share.start","projects":[first])).clone();
    let login = call!("share.credentials","profile_id":first["profile_id"]);
    assert_eq!(login.get("port"), Some(&Value::Null));
    assert_eq!(login["user"], format!("vol{}", login["account_number"]));
    assert_eq!(row["samba"]["state"], "mounted");
    assert!(!lan.exists());
    reject!("INVALID","volume.credentials","profile_id":first["profile_id"]);
    let mut stale = third.clone();
    stale["expected_revision"] = json!(2);
    reject!("REVISION_CONFLICT","share.start","projects":[second,stale]);
    assert_eq!(call!("session.list"), json!([row]));
    let mut ids = sessions(std::slice::from_ref(&row));
    let network = json!({"address":"10.1.1.1","prefix":24,"interface":"test"});
    reject!("BUSY","network.set","network":network,"sessions":{});
    let mut bad = network.clone();
    bad["prefix"] = json!(1);
    reject!("INVALID","network.set","network":bad,"sessions":ids);
    call!("network.set","network":network,"sessions":ids);
    let mut choice = network.clone();
    choice["sessions"] = ids.clone();
    assert_eq!(call!("share.status")["choice"], choice);
    assert_eq!(fs::metadata(&lan).unwrap().mode() & 0o077, 0);
    let mut empty = network.clone();
    empty["sessions"] = json!({});
    reject!("BUSY","share.start","projects":[second],"extend_network":empty);
    let others = call!("share.start","projects":[second,third],"extend_network":choice);
    ids.as_object_mut()
        .unwrap()
        .extend(sessions(list(&others)).as_object().unwrap().clone());
    choice["sessions"] = ids.clone();
    assert_eq!(read_json(&lan), choice);
    call!("share.stop","projects":[row]);
    ids.as_object_mut()
        .unwrap()
        .remove(strval(&row["profile_id"]))
        .unwrap();
    assert_eq!(read_json(&lan)["sessions"], ids);
    assert_eq!(list(&call!("session.list")).len(), 2);
    call!("share.stop","projects":[row]);
    assert_eq!(list(&call!("session.list")).len(), 2);
    call!("network.set","network":null,"sessions":ids);
    assert!(!lan.exists());
    call!("network.set","network":network,"sessions":ids);
    proc.stop(25);

    let mut proc = Daemon::start(binary, 20);
    let info = call!("system.info");
    let resumed = wait_for(20, || {
        let rows = call!("session.list");
        (!list(&rows).is_empty()).then_some(rows)
    });
    assert_eq!(list(&resumed).len(), 2);
    assert!(!lan.exists());
    assert_eq!(info["recovered"], false);
    for row in list(&resumed) {
        assert_eq!(row["samba"]["backend"], "shared");
        assert!(!ids
            .as_object()
            .unwrap()
            .values()
            .any(|v| v == &row["session_id"]));
    }
    call!("share.stop","projects":others);
    assert_eq!(list(&call!("session.list")).len(), 2);
    println!("Batch rollback, stale stop, LAN consent, local-only resume OK");
    proc.0.kill().unwrap();
    wait_for(10, || proc.0.try_wait().unwrap());
    let proc = Daemon::start(binary, 20);
    assert_eq!(call!("system.info")["recovered"], true);
    assert_eq!(call!("session.list"), json!([]));
    assert!(!lan.exists());
    proc.stop(25);
    println!("Crash recovery with active shared sessions OK");
}
