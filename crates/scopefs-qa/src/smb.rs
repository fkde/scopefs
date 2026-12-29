//! Packaged SMB acceptance tests. The client never takes credentials in argv.
use super::*;
use std::collections::BTreeSet;
use std::net::TcpStream;

pub fn status() -> PathBuf {
    runtime().join("platform.json")
}

pub fn read_status(file: &Path) -> Option<Value> {
    match fs::read(file) {
        Ok(bytes) => Some(serde_json::from_slice(&bytes).unwrap()),
        Err(e) if e.kind() == io::ErrorKind::NotFound => None,
        Err(e) => panic!("{}: {e}", file.display()),
    }
}

pub fn disks(output: &str) -> BTreeSet<String> {
    output
        .lines()
        .filter_map(|line| line.strip_prefix("Disk|"))
        .map(|line| line.split('|').next().unwrap().to_owned())
        .collect()
}

fn client(password: &Value, args: &[&str], timeout: u64) -> (bool, String) {
    let out=output(timed(timeout,"podman").args([
        "run","--rm","-i","--pull=never","--network=host","--cap-drop=all",
        "--security-opt=no-new-privileges","--http-proxy=false","--entrypoint=/bin/sh",
        IMAGE,"-ec",
        r#"umask 077; cat >/tmp/password; export PASSWD_FILE=/tmp/password; exec smbclient --client-protection=encrypt "$@""#,
        "test"]).args(args),Some(format!("{}\n",strval(password)).as_bytes()));
    (out.status.success(), diagnostic(&out))
}

pub fn request(access: &Value, args: &[&str]) -> (bool, String) {
    let mut options = vec!["-p", "445", "-g", "-U", strval(&access["user"])];
    options.extend_from_slice(args);
    client(&access["password"], &options, 90)
}

fn shares(access: &Value) -> BTreeSet<String> {
    let (ok, out) = request(access, &["-L", "127.0.0.1"]);
    assert!(ok, "{out}");
    disks(&out)
}

fn verify(projects: [&str; 2]) {
    let info = wait_for(90, || {
        let info = read_status(&status())?;
        assert_eq!(info["url"], "smb://127.0.0.1/Volumes");
        if field_count(&info["projects"]) != 2 {
            return None;
        }
        // Port forwarding is available even during account creation.
        let server = output(
            timed(30, "podman").args(["exec", "scopefs-platform", "cat", "/proc/1/comm"]),
            None,
        );
        (text(&server) == "smbd").then_some(info)
    });
    let owner = call!("share.credentials","profile_id":"");
    assert_eq!(owner["locked"], true);
    assert_eq!(owner["user"], info["owner"]);
    assert_eq!(shares(&owner), BTreeSet::from(projects.map(String::from)));
    let (ok, out) = request(
        &owner,
        &[
            "//127.0.0.1/Volumes",
            "-c",
            &format!(r#"ls; get "{}/composer.json" /tmp/ok"#, projects[0]),
        ],
    );
    assert!(
        ok && projects.iter().all(|name| out.contains(name)),
        "{out}"
    );
    println!("ScopeFS: owner sees both synthetic volumes");
    for (i, name) in projects.into_iter().enumerate() {
        let key = &call!("profile.get","name":name)["id"];
        let access = call!("share.credentials","profile_id":key);
        assert_eq!(access["locked"], true);
        assert_eq!(info["projects"][strval(key)], access["user"]);
        assert_eq!(shares(&access), BTreeSet::from([name.to_owned()]));
        let (ok, out) = request(
            &access,
            &[
                &format!("//127.0.0.1/{name}"),
                "-c",
                "ls; get composer.json /tmp/ok",
            ],
        );
        assert!(
            ok && out.contains("composer.json") && !out.contains(".env"),
            "{out}"
        );
        for denied in [projects[1 - i], "Volumes"] {
            let (ok, out) = request(&access, &[&format!("//127.0.0.1/{denied}"), "-c", "ls"]);
            assert!(!ok && out.contains("ACCESS_DENIED"), "{out}");
        }
        println!("Encrypted listing and read OK for {name} · other volume denied");
    }
}

pub fn demo() {
    assert_eq!(
        fs::read_to_string("/proc/sys/kernel/hostname")
            .unwrap()
            .trim(),
        "scopefs-demo"
    );
    assert_eq!(home(), Path::new("/home/demo"));
    verify(["Example", "PHP Coding"]);
}

// Revoke and remove only profiles created here, also after a failed assertion.
// Resume the original error after cleaning up the test environment.
#[derive(Default)]
struct Projects {
    keys: Vec<Value>,
    rows: Vec<Value>,
}
impl Projects {
    fn save(&mut self, p: Value, with_access: bool) -> Value {
        let key = call!("profile.save","profile":p,"with_access":with_access)["id"].clone();
        self.keys.push(key.clone());
        key
    }
    fn run(body: impl FnOnce(&mut Self)) {
        let mut projects = Self::default();
        let outcome =
            std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| body(&mut projects)));
        if !projects.rows.is_empty() {
            call!("share.stop","projects":projects.rows);
            until(90, || {
                list(&call!("session.list")).is_empty() && !status().exists() && !listening()
            });
        } else {
            for key in &projects.keys {
                call!("session.revoke","profile_id":key);
            }
            until(90, || list(&call!("session.list")).is_empty());
        }
        for key in projects.keys {
            call!("profile.delete","profile_id":key,"expected_revision":1);
        }
        if let Err(e) = outcome {
            std::panic::resume_unwind(e);
        }
    }
}

fn local(info: &Value, password: &Value, cmd: &str) -> (bool, String) {
    client(
        password,
        &[
            "//127.0.0.1/workspace",
            "-p",
            &info["port"].to_string(),
            "-U",
            "agent",
            "-c",
            cmd,
        ],
        100,
    )
}

pub fn volumes() {
    let tmp = tmp("volumes");
    let base = tmp.path();
    assert!(list(&call!("session.list")).is_empty());
    let names = ["SMB Demo 0", "SMB Demo 1"];
    Projects::run(|projects| {
        for (i, mode) in ["read_only", "direct"].into_iter().enumerate() {
            let root = base.join(i.to_string());
            let mut p = fixture(&root, names[i], mode);
            fs::write(root.join("src/trace.log"), "hidden").unwrap();
            fs::write(
                root.join(format!("src/project{i}.txt")),
                format!("project{i}"),
            )
            .unwrap();
            fs::write(root.join("src/Grüße.txt"), "test").unwrap();
            p["exclude"].as_array_mut().unwrap().push(json!("*.log"));
            let key = projects.save(p, false);
            call!("session.mount","profile_id":key,"expected_revision":1,"samba":true,"confirm_direct":i==1);
        }
        until(90, || {
            let rows = call!("session.list");
            assert!(list(&rows).iter().all(|s| s["samba"]["state"] != "stopped"));
            list(&rows).len() == 2 && list(&rows).iter().all(|s| s["samba"]["state"] == "ready")
        });
        for row in list(&call!("session.list")) {
            let path = files::cpath(Path::new(strval(&row["path"])));
            let mut vfs = std::mem::MaybeUninit::uninit();
            assert_eq!(unsafe { libc::statvfs(path.as_ptr(), vfs.as_mut_ptr()) }, 0);
            assert!(unsafe { vfs.assume_init() }.f_blocks > 0);
        }
        let [first, second] =
            [0, 1].map(|i| call!("volume.credentials","profile_id":projects.keys[i]));
        for key in std::iter::once(&json!("")).chain(&projects.keys) {
            let account = call!("share.credentials","profile_id":key);
            assert_eq!(account["locked"], true);
            reject!("BUSY","share.credentials.save","profile_id":key,"user":account["user"],
                "password":account["password"],"expected_revision":account["revision"]);
        }
        assert_ne!(first["port"], second["port"]);
        assert!(first["password"] != second["password"]);
        assert!(list(&call!("session.list"))
            .iter()
            .all(|r| r["samba"].get("password").is_none()));
        println!("Two separate local SMB endpoints ready");
        if flag("SCOPEFS_TEST_PLATFORM") {
            verify(names);
        }
        for (i, data) in [&first, &second].into_iter().enumerate() {
            let (ok, out) = local(
                data,
                &data["password"],
                "ls; ls src/*; get composer.json /tmp/ok",
            );
            assert!(
                ok && out.contains(&format!("project{i}.txt"))
                    && !out.contains(&format!("project{}.txt", 1 - i)),
                "{out}"
            );
            assert!(
                out.contains("Grüße.txt") && !out.contains("trace.log") && !out.contains(".env"),
                "{out}"
            );
        }
        let (ok, out) = local(&second, &first["password"], "ls");
        assert!(!ok && out.contains("LOGON_FAILURE"), "{out}");
        println!("SMB3 encrypted directory, Unicode, filters and account separation OK");
        let (ok, out) = local(&first, &first["password"], "put /etc/hostname src/denied");
        assert!(!ok && !base.join("0/src/denied").exists(), "{out}");
        call!("session.revoke","profile_id":projects.keys[0]);
        until(90, || {
            list(&call!("session.list"))
                .iter()
                .all(|s| s["profile_id"] != projects.keys[0])
        });
        for (command, file) in [
            (
                "get composer.json /tmp/copy; put /tmp/copy src/allowed",
                "1/src/allowed",
            ),
            ("rename src/allowed tests/moved", "1/tests/moved"),
        ] {
            let (ok, out) = local(&second, &second["password"], command);
            assert!(ok, "{out}");
            assert_eq!(fs::read_to_string(base.join(file)).unwrap(), "{}\n");
        }
        let (ok, out) = local(&second, &second["password"], "rename tests/moved src/.env");
        assert!(
            !ok && base.join("1/tests/moved").exists() && !base.join("1/src/.env").exists(),
            "{out}"
        );
        println!("SMB read-only binding, independent revocation and direct write OK");
    });
}

fn listening() -> bool {
    TcpStream::connect_timeout(&([127, 0, 0, 1], 445).into(), seconds(1)).is_ok()
}

pub fn startup() {
    let tmp = Builder::new()
        .prefix("smb-startup-")
        .tempdir_in(home())
        .unwrap();
    assert!(list(&call!("session.list")).is_empty() && list(&call!("profile.list")).is_empty());
    until(90, || !status().exists() && !listening());
    Projects::run(|projects| {
        let names = ["First", "Second"];
        for name in names {
            let src = tmp.path().join(name);
            fs::create_dir(&src).unwrap();
            fs::write(src.join(format!("{name}.txt")), name).unwrap();
            projects.save(profile(name, &src), true);
        }
        for key in &projects.keys {
            if !projects.rows.is_empty() {
                // Port 445 opens after the first snapshot. Start the second
                // project immediately, before smbd publishes the first URL.
                let end = Instant::now() + seconds(45);
                while !listening() {
                    assert!(Instant::now() < end, "Local SMB listener missing");
                    pause(20);
                }
                assert!(!status().exists(), "Missed the SMB startup window");
            }
            projects.rows.push(
                one(&call!("share.start","projects":[{"profile_id":key,"expected_revision":1}]))
                    .clone(),
            );
        }
        assert!(
            !status().exists(),
            "First address published before second start"
        );
        println!("Second project started before first SMB address");
        let server = wait_for(120, || {
            call!("share.status")
                .get("server")
                .filter(|s| s.is_object())
                .cloned()
        });
        assert_eq!(server["sessions"], sessions(&projects.rows));
        for (key, name) in projects.keys.iter().zip(names) {
            assert_eq!(
                server["links"][strval(key)],
                format!("smb://127.0.0.1/{name}")
            );
            let access = call!("share.credentials","profile_id":key);
            let (ok, out) = request(
                &access,
                &[
                    &format!("//127.0.0.1/{name}"),
                    "-c",
                    &format!("get {name}.txt /tmp/read"),
                ],
            );
            assert!(ok, "{out}");
        }
        println!("Both original sessions published and readable over encrypted SMB");
    });
}

pub fn populate(source: &Path, count: usize) {
    for i in 0..count {
        let dir = source.join(format!("dir{}", i / 100));
        if i % 100 == 0 {
            fs::create_dir_all(&dir).unwrap();
        }
        fs::write(dir.join(format!("{i}.txt")), i.to_string()).unwrap();
    }
}

fn verify_contents(archive: &[u8], count: usize) {
    let mut seen = vec![false; count];
    let mut tar = tar::Archive::new(archive);
    for entry in tar.entries().unwrap() {
        let mut entry = entry.unwrap();
        if entry.header().entry_type().is_dir() {
            continue;
        }
        assert!(entry.header().entry_type().is_file());
        let name = entry.path().unwrap().to_str().unwrap().replace('\\', "/");
        let file = Path::new(name.trim_start_matches("./"));
        let i: usize = file.file_stem().unwrap().to_str().unwrap().parse().unwrap();
        assert_eq!(file, Path::new(&format!("dir{}/{i}.txt", i / 100)));
        let mut bytes = Vec::new();
        entry.read_to_end(&mut bytes).unwrap();
        assert_eq!(bytes, i.to_string().as_bytes());
        assert!(!seen[i], "Duplicate file {name}");
        seen[i] = true;
    }
    assert!(seen.into_iter().all(|s| s), "Missing files");
}

pub fn stress() {
    let count = env::var("SCOPEFS_STRESS_FILES").map_or(3000, |s| s.parse().unwrap());
    assert!(matches!(count, 3000 | 10000 | 50000));
    assert!(list(&call!("session.list")).is_empty());
    let pid = service_pid();
    assert!(pid > 1);
    let work = tmp("stress");
    let src = work.path().join("project");
    populate(&src, count);
    fs::write(src.join(".env"), "excluded").unwrap();
    Projects::run(|projects| {
        let key = projects.save(profile("SMB Stress", &src), false);
        let started = Instant::now();
        let rows = call!("share.start","projects":[{"profile_id":key,"expected_revision":1}]);
        let row = one(&rows);
        assert_eq!(row["samba"]["backend"], "shared");
        assert_eq!(row["samba"].get("port"), Some(&Value::Null));
        let server = wait_for(180, || {
            read_status(&status()).filter(|s| s["sessions"] == sessions(list(&rows)))
        });
        println!(
            "Shared SMB startup {:.1} s",
            started.elapsed().as_secs_f64()
        );
        // This fixture contains just one URL-escaped character, the space.
        let share = strval(&server["links"][strval(&key)])
            .rsplit_once('/')
            .unwrap()
            .1
            .replace("%20", " ");
        let access = call!("share.credentials","profile_id":key);
        let before = open_fds(pid as u32);
        let start = Instant::now();
        thread::scope(|scope| {
            for _ in 0..2 {
                scope.spawn(|| {
                    let out = output(
                        timed(300.max(count as u64 / 2), "podman").args([
                            "exec",
                            "-i",
                            "--env",
                            "PASSWD_FD=0",
                            "scopefs-platform",
                            "smbclient",
                            "-p",
                            "1445",
                            "--client-protection=encrypt",
                            "-U",
                            strval(&access["user"]),
                            &format!("//127.0.0.1/{share}"),
                            "-Tc",
                            "-",
                        ]),
                        Some(format!("{}\n", strval(&access["password"])).as_bytes()),
                    );
                    assert!(
                        out.status.success(),
                        "{}",
                        String::from_utf8_lossy(
                            &out.stderr[out.stderr.len().saturating_sub(400)..]
                        )
                    );
                    verify_contents(&out.stdout, count);
                });
            }
        });
        println!(
            "SMB3 encrypted, 2 clients × {count} verified files in {:.1} s",
            start.elapsed().as_secs_f64()
        );
        let after = open_fds(pid as u32);
        assert!(after < before + 50, "{before} -> {after}");
        assert_eq!(call!("session.list")[0]["session_id"], row["session_id"]);
        println!("Descriptors {before} -> {after}");
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    fn archive(files: &[(&str, &str)]) -> Vec<u8> {
        let mut archive = tar::Builder::new(Vec::new());
        for &(name, content) in files {
            let mut header = tar::Header::new_gnu();
            header.set_size(content.len() as u64);
            header.set_mode(0o600);
            archive
                .append_data(&mut header, name, content.as_bytes())
                .unwrap();
        }
        archive.into_inner().unwrap()
    }

    #[test]
    fn smb_tar_accepts_both_directory_separators() {
        verify_contents(
            &archive(&[(r".\dir0\0.txt", "0"), ("./dir0/1.txt", "1")]),
            2,
        );
    }

    #[test]
    fn smb_tar_rejects_missing_extra_duplicate_or_corrupt_data() {
        let first = ("dir0/0.txt", "0");
        let second = ("dir0/1.txt", "1");
        for files in [
            vec![first],
            vec![first, second, (".env", "hidden")],
            vec![first, second, first],
            vec![first, ("dir0/1.txt", "0")],
            vec![first, ("dir1/1.txt", "1")],
        ] {
            let bytes = archive(&files);
            assert!(std::panic::catch_unwind(|| verify_contents(&bytes, 2)).is_err());
        }
    }
}
