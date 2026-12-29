//! Qt tests in isolated runtime directories. Never modify production profiles.
use super::*;
use std::collections::BTreeSet;

fn simulate() -> Result<(), String> {
    let rows = call!("session.list");
    let active = list(&rows)
        .iter()
        .filter(|s| s["samba"].is_object() && s["status"] == "active")
        .cloned()
        .collect::<Vec<_>>();
    if active.is_empty() {
        return Ok(());
    }
    let ids = sessions(&active);
    let mut info = json!({"sessions":ids,"url":"smb://127.0.0.1/Volumes","projects":{},"links":{},
         "owner":call!("share.credentials","profile_id":"")["user"]});
    for key in ids.as_object().unwrap().keys() {
        let lookup = |method: &str| {
            let reply = rpc(method, json!({"profile_id":key}));
            if let Some(error) = reply.get("error") {
                Err(strval(&error["code"]).to_owned())
            } else {
                Ok(checked(reply))
            }
        };
        let project = lookup("profile.get")?;
        info["links"][key] = json!(format!(
            "smb://127.0.0.1/{}",
            strval(&project["profile"]["name"])
        ));
        info["projects"][key] = lookup("share.credentials")?["user"].clone();
    }
    for (name, data) in [
        ("platform.json", info),
        ("lan-state.json", json!({"state":"local"})),
    ] {
        let file = runtime().join(name);
        let pending = file.with_extension("next");
        write_json(&pending, &data);
        fs::rename(pending, file).unwrap();
    }
    Ok(())
}

pub fn local(binary: &str, desktop: &str) {
    let _lab = Sandbox::new("ui");
    env::remove_var("SCOPEFS_TEST_LAN");
    env::set_var("QT_QPA_PLATFORM", "offscreen");
    let server = Daemon::start(binary, 20);
    success(timed(140, desktop).args(["workflow", "-v1"]));
    assert_eq!(call!("session.list"), json!([]));
    assert_eq!(call!("profile.list"), json!([]));
    println!("Multiple projects with simulated loopback server reports");
    let mut ui = Daemon(
        Command::new(desktop)
            .args(["multiple", "-v1"])
            .spawn()
            .unwrap(),
    );
    wait_for(180, || {
        if let Some(status) = ui.0.try_wait().unwrap() {
            return Some(status);
        }
        // A project may disappear between list and profile.get.
        if let Err(code) = simulate() {
            assert_eq!(code, "NOT_FOUND");
        }
        None
    })
    .success()
    .then_some(())
    .expect("desktop multiple failed");
    assert_eq!(call!("session.list"), json!([]));
    assert_eq!(call!("profile.list"), json!([]));
    server.stop(25);
}

pub fn credentials(args: &[String]) {
    assert!(args.len() == 3 || args.len() == 4 && args[3] == "--gui-only");
    let [binary, desktop, init] = [0, 1, 2].map(|i| {
        let p = fs::canonicalize(&args[i]).unwrap();
        assert!(p.is_file());
        p
    });
    let lab = Sandbox::new("accounts");
    env::set_var("SCOPEFS_CREDENTIAL_TEST", "1");
    env::set_var("QT_QPA_PLATFORM", "offscreen");
    let server = Daemon::start(path(&binary), 10);
    assert_eq!(call!("session.list"), json!([]));
    assert_eq!(call!("profile.list"), json!([]));
    let add = |name: &str| {
        let folder = lab.path().join(name);
        fs::create_dir(&folder).unwrap();
        fs::write(folder.join("file.txt"), format!("sample {name}")).unwrap();
        call!("profile.save","profile":profile(name,&folder))["id"].clone()
    };
    let alpha = add("Alpha");
    let beta = add("Beta");
    let before = call!("share.credentials","profile_id":alpha);
    success(timed(90, desktop).arg("inactiveCredentials"));
    let gamma = add("Gamma");
    let login = call!("share.credentials","profile_id":gamma);
    call!("share.credentials.save","profile_id":gamma,"expected_revision":login["revision"],"user":"independent","password":login["password"]);
    assert_eq!(call!("session.list"), json!([]));
    server.stop(20);
    let server = Daemon::start(path(&binary), 10);
    let owner = call!("share.credentials","profile_id":"");
    let accounts = [&alpha, &beta, &gamma].map(|key| call!("share.credentials","profile_id":key));
    for login in &accounts[..2] {
        assert!(login["user"] == "test" && login["password"] == "test");
    }
    assert!(owner["user"] == "dev_all" && owner["password"] == "ScopeFS-test only!43");
    assert!(accounts[0]["password"] != before["password"] && accounts[0]["locked"] == false);
    assert_eq!(accounts[0].get("port"), Some(&Value::Null));
    reject!("REVISION_CONFLICT","share.credentials.save","profile_id":alpha,
        "expected_revision":before["revision"],"user":"stale","password":before["password"]);
    println!("Inactive GUI edits survived restart without sharing or allocating a port");
    let updated = call!("share.credentials.save","profile_id":"","expected_revision":owner["revision"],
        "user":owner["user"],"password":format!(" Ein Test ü!{} ",token(16)));
    if args.len() == 3 {
        lab.restore();
        verify_samba(lab.path(), &init, &accounts, &updated, &before["password"]);
    }
    server.stop(20);
}

struct PrivateServer {
    name: String,
    child: Child,
}
impl Drop for PrivateServer {
    fn drop(&mut self) {
        if self.child.try_wait().is_ok_and(|s| s.is_none()) {
            let _ = timed(45, "podman")
                .args(["stop", "-t", "1", &self.name])
                .stdout(Stdio::null())
                .status();
            let end = Instant::now() + seconds(15);
            while Instant::now() < end && self.child.try_wait().is_ok_and(|s| s.is_none()) {
                pause(100);
            }
            let _ = self.child.kill();
            let _ = self.child.wait();
        }
    }
}

// Mount synthetic folders in an isolated container with no forwarded ports.
fn verify_samba(dir: &Path, init: &Path, accounts: &[Value; 3], owner: &Value, previous: &Value) {
    let name = format!("scopefs-credentials-{}", token(6));
    let labels = ["Alpha", "Beta", "Gamma"];
    let mut config = json!({"owner":owner["password"],"owner_user":owner["user"],"volumes":[]});
    let mut cmd = Command::new("podman");
    cmd.args([
        "run",
        "--rm",
        "--pull=never",
        "-i",
        "--name",
        &name,
        "--network=none",
        "--security-opt=no-new-privileges",
        "--http-proxy=false",
        "--entrypoint=/platform-init",
        "--mount",
        &format!("type=bind,src={},dst=/platform-init,ro", init.display()),
    ]);
    for (label, account) in labels.into_iter().zip(accounts) {
        let sid = token(16);
        config["volumes"]
            .as_array_mut()
            .unwrap()
            .push(json!({"name":label,"session":sid,
            "user":account["user"],"password":account["password"],"write":false}));
        cmd.arg("--mount").arg(format!(
            "type=bind,src={}/{label},dst=/exports/.views/{sid},ro",
            dir.display()
        ));
    }
    let child = cmd
        .arg(IMAGE)
        .stdin(Stdio::piped())
        .stdout(Stdio::null())
        .spawn()
        .unwrap();
    let mut server = PrivateServer {
        name: name.clone(),
        child,
    };
    serde_json::to_writer(server.child.stdin.take().unwrap(), &config).unwrap();
    until(50, || {
        assert!(server.child.try_wait().unwrap().is_none());
        // The container may not even exist when the first probe runs.
        let out = timed(20, "podman")
            .args(["exec", &name, "cat", "/proc/1/comm"])
            .output()
            .unwrap();
        out.status.success() && text(&out) == "smbd"
    });
    pause(1000);
    let client = |account: &Value, args: &[&str]| {
        output(
            timed(30, "podman")
                .args([
                    "exec",
                    "-i",
                    &name,
                    "env",
                    "PASSWD_FD=0",
                    "smbclient",
                    "-p",
                    "1445",
                    "--client-protection=encrypt",
                    "-U",
                    strval(&account["user"]),
                ])
                .args(args),
            Some(format!("{}\n", strval(&account["password"])).as_bytes()),
        )
    };
    let shares = |account: &Value| {
        let result = client(account, &["-g", "-L", "127.0.0.1"]);
        assert!(result.status.success());
        smb::disks(text(&result))
    };
    let login = |account: &Value, share: &str, succeeds: bool| {
        let cmd = if share == "Volumes" {
            "ls"
        } else {
            "get file.txt -"
        };
        let result = client(account, &[&format!("//127.0.0.1/{share}"), "-c", cmd]);
        assert_eq!(result.status.success(), succeeds, "{share}");
        if succeeds && share != "Volumes" {
            assert!(text(&result).contains(&format!("sample {share}")));
        }
    };
    let [alpha, _, gamma] = accounts;
    assert_eq!(shares(owner), BTreeSet::from(labels.map(String::from)));
    assert_eq!(
        shares(alpha),
        BTreeSet::from(["Alpha".into(), "Beta".into()])
    );
    assert_eq!(shares(gamma), BTreeSet::from(["Gamma".into()]));
    login(owner, "Volumes", true);
    login(alpha, "Alpha", true);
    login(alpha, "Beta", true);
    login(alpha, "Gamma", false);
    login(gamma, "Gamma", true);
    login(gamma, "Beta", false);
    login(alpha, "Volumes", false);
    login(
        &json!({"user":alpha["user"],"password":previous}),
        "Alpha",
        false,
    );
    println!(
        "Shared login across two projects, SMB listing, isolation and password replacement OK"
    );
}
