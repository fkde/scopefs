//! Shared local SMB front end for the per-user daemon.
mod containers;
use caseless::Caseless;
use scopefs_network::{Network, Sessions};
use scopefs_platform::{checked, id, lock, mount, run, runtime, HELPER, IMAGE, PODMAN};
use serde::Deserialize;
use serde_json::{json, Value};
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::io::{self, BufRead, BufReader, IsTerminal, Read, Write};
use std::net::{Ipv4Addr, SocketAddr, TcpStream};
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread;
use std::time::{Duration, Instant};
use unicode_normalization::UnicodeNormalization;

static STOP: AtomicBool = AtomicBool::new(false);
extern "C" fn stop(_: libc::c_int) {
    STOP.store(true, Ordering::Relaxed);
}
fn invalid() -> io::Error {
    io::Error::other("Ungültige Parameter oder Sitzung geändert")
}
struct Options {
    address: Ipv4Addr,
    port: u16,
    announce: bool,
    owner: bool,
    login: bool,
}
impl Options {
    fn parse() -> io::Result<Self> {
        let mut o = Self {
            address: Ipv4Addr::LOCALHOST,
            port: 445,
            announce: false,
            owner: false,
            login: false,
        };
        let mut args = std::env::args().skip(1);
        while let Some(a) = args.next() {
            let (key, value) = a
                .split_once('=')
                .map_or((a.as_str(), None), |(k, v)| (k, Some(v.to_owned())));
            match key {
                "--bind" => {
                    o.address = value
                        .or_else(|| args.next())
                        .ok_or_else(invalid)?
                        .parse()
                        .map_err(|_| invalid())?
                }
                "--port" => {
                    o.port = value
                        .or_else(|| args.next())
                        .ok_or_else(invalid)?
                        .parse()
                        .map_err(|_| invalid())?
                }
                "--announce" if value.is_none() => o.announce = true,
                "--owner-login" if value.is_none() => o.login = true,
                "--owner-password" if value.is_none() => o.owner = true,
                "--help" | "-h" => {
                    println!("scopefs-platform [--bind IPv4] [--port PORT] [--announce] [--owner-password | --owner-login]");
                    std::process::exit(0)
                }
                _ => return Err(invalid()),
            }
        }
        let local = o.address == Ipv4Addr::LOCALHOST;
        if !(local || o.address.is_private() && o.port != 445)
            || (o.port != 445 && o.port < 1024)
            || (24450..=24481).contains(&o.port)
            || (o.announce && local)
        {
            return Err(invalid());
        }
        Ok(o)
    }
    fn backend(&self) -> u16 {
        if self.port == 445 {
            1445
        } else {
            self.port
        }
    }
    fn url(&self) -> String {
        if self.port == 445 {
            format!("smb://{}", self.address)
        } else {
            format!("smb://{}:{}", self.address, self.port)
        }
    }
}
#[derive(Clone, PartialEq, Eq, PartialOrd, Ord)]
struct Row {
    key: String,
    sid: String,
    mode: String,
    number: u64,
}
#[derive(Deserialize)]
struct Login {
    user: String,
    password: String,
    locked: bool,
    account_number: Option<u64>,
}
struct Daemon(PathBuf);
impl Daemon {
    fn request(&self, method: &str, params: Value) -> io::Result<Value> {
        let mut socket = UnixStream::connect(self.0.join("control.sock"))?;
        let limit = Some(Duration::from_secs(20));
        socket.set_read_timeout(limit)?;
        socket.set_write_timeout(limit)?;
        writeln!(
            socket,
            "{}",
            json!({"v":1,"id":"platform","method":method,"params":params})
        )?;
        let mut line = Vec::new();
        BufReader::new(socket)
            .take(1048576)
            .read_until(b'\n', &mut line)?;
        if !line.ends_with(b"\n") {
            return Err(invalid());
        }
        let mut response: Value = serde_json::from_slice(&line).map_err(|_| invalid())?;
        if response["id"] != "platform" || response.get("error").is_some() {
            return Err(invalid());
        }
        Ok(response["result"].take())
    }
    fn login(&self, key: &str) -> io::Result<Login> {
        serde_json::from_value(self.request("share.credentials", json!({"profile_id":key}))?)
            .map_err(|_| invalid())
    }
    fn current(&self) -> io::Result<Vec<Row>> {
        let mut rows = Vec::new();
        let mut offset = 0;
        loop {
            let value = self.request("session.list", json!({"offset":offset}))?;
            let page = value.as_array().ok_or_else(invalid)?;
            for s in page {
                if s["status"] == "active"
                    && matches!(s["samba"]["state"].as_str(), Some("ready" | "mounted"))
                {
                    let row = Row {
                        key: s["profile_id"].as_str().ok_or_else(invalid)?.into(),
                        sid: s["session_id"].as_str().ok_or_else(invalid)?.into(),
                        mode: s["mode"].as_str().ok_or_else(invalid)?.into(),
                        number: s["samba"]["account_number"].as_u64().ok_or_else(invalid)?,
                    };
                    if !id(&row.key, 32) || !id(&row.sid, 32) {
                        return Err(invalid());
                    }
                    rows.push(row);
                }
            }
            if page.len() < 200 {
                break;
            }
            offset += page.len();
        }
        rows.sort();
        Ok(rows)
    }
}
fn fold(s: &str) -> String {
    s.chars().default_case_fold().collect()
}
fn share_name(raw: &str, number: u64, taken: &BTreeSet<String>) -> String {
    let filtered: String = raw
        .nfkc()
        .map(|c| {
            if c.is_alphanumeric() || matches!(c, '_' | ' ' | '.' | '-') {
                c
            } else {
                '_'
            }
        })
        .collect();
    let name: String = filtered
        .trim_matches([' ', '.', '-'])
        .chars()
        .take(36)
        .collect();
    let name = name.trim_end_matches([' ', '.']);
    if !name.is_empty() && name.len() <= 64 && !taken.contains(&fold(name)) {
        return name.into();
    }
    let mut fallback = format!("Volume-{number}");
    while taken.contains(&fold(&fallback)) {
        fallback.push('_');
    }
    fallback
}
fn quote(name: &str) -> String {
    let mut text = String::new();
    for b in name.bytes() {
        if b.is_ascii_alphanumeric() || b"-._~".contains(&b) {
            text.push(b as char)
        } else {
            text.push_str(&format!("%{b:02X}"));
        }
    }
    text
}
#[derive(Default)]
struct Plan {
    rows: Vec<Row>,
    assigned: BTreeMap<String, String>,
    projects: BTreeMap<String, String>,
    links: BTreeMap<String, String>,
    owner: String,
}
impl Plan {
    fn sessions(&self) -> Sessions {
        self.rows
            .iter()
            .map(|r| (r.key.clone(), r.sid.clone()))
            .collect()
    }
    fn prepare(
        daemon: &Daemon,
        rows: Vec<Row>,
        previous: &Self,
        opts: &Options,
    ) -> io::Result<(Self, Vec<u8>)> {
        let owner = daemon.login("")?;
        if !owner.locked {
            return Err(invalid());
        }
        let mut batch = json!({"owner":owner.password,"owner_user":owner.user,"volumes":[]});
        let mut plan = Plan {
            rows,
            owner: owner.user,
            assigned: previous.assigned.clone(),
            ..Self::default()
        };
        let mut names: BTreeSet<_> = ["global", "printers", "homes", "ipc", "print", "volumes"]
            .map(str::to_owned)
            .into();
        names.extend(plan.assigned.values().map(|s| fold(s)));
        for row in &plan.rows {
            if !mount(&daemon.0.join("exports").join(&row.sid)) {
                return Err(io::Error::other("Mount fehlt"));
            }
            let key = &row.key;
            let info = daemon.request("profile.get", json!({"profile_id":key}))?;
            let name = plan.assigned.entry(row.sid.clone()).or_insert_with(|| {
                share_name(
                    info["profile"]["name"].as_str().unwrap_or_default(),
                    row.number,
                    &names,
                )
            });
            names.insert(fold(name));
            let access = daemon.login(key)?;
            if access.account_number != Some(row.number) || !access.locked {
                return Err(invalid());
            }
            batch["volumes"]
                .as_array_mut()
                .unwrap()
                .push(json!({"name":name,"session":row.sid,
                "user":access.user,"password":access.password,"write":row.mode=="direct"}));
            plan.projects.insert(key.clone(), access.user);
            plan.links
                .insert(key.clone(), format!("{}/{}", opts.url(), quote(name)));
        }
        if daemon.current()? != plan.rows {
            return Err(invalid());
        }
        Ok((plan, serde_json::to_vec(&batch)?))
    }
}

struct Server {
    process: Child,
    directory: tempfile::TempDir,
}
impl Server {
    fn cid(&self) -> io::Result<String> {
        let cid = fs::read_to_string(self.directory.path().join("id"))?
            .trim()
            .to_owned();
        if !id(&cid, 64) {
            return Err(invalid());
        }
        Ok(cid)
    }
    fn launch(daemon: &Daemon, opts: &Options, payload: &[u8]) -> io::Result<Self> {
        let directory = tempfile::tempdir_in(&daemon.0)?;
        let path = daemon.0.join("exports");
        let path = path
            .to_str()
            .filter(|s| !s.contains([',', '"', '\r', '\n']))
            .ok_or_else(invalid)?;
        let network = if Path::new("/usr/bin/pasta").is_file() {
            "pasta"
        } else {
            "slirp4netns"
        };
        let process = Command::new(PODMAN)
            .args([
                "--remote=false",
                "run",
                "--rm",
                "--pull=never",
                "-i",
                "--name",
                containers::NAME,
                "--cidfile",
            ])
            .arg(directory.path().join("id"))
            .args([
                &format!("--network={network}"),
                "--security-opt=no-new-privileges",
                "--http-proxy=false",
                "--publish",
                &format!("{}:{}:1445", opts.address, opts.backend()),
                "--entrypoint=/platform-init",
                "--mount",
                &format!("type=bind,src={HELPER},dst=/platform-init,ro"),
                "--mount",
                &format!("type=bind,src={path},dst=/exports/.views,bind-propagation=rslave"),
                IMAGE,
            ])
            .stdin(Stdio::piped())
            .spawn()?;
        let mut server = Self { process, directory };
        server
            .process
            .stdin
            .take()
            .ok_or_else(invalid)?
            .write_all(payload)?;
        Ok(server)
    }
    fn ready(&self, opts: &Options) -> bool {
        let Ok(cid) = self.cid() else { return false };
        let address = SocketAddr::from((opts.address, opts.backend()));
        run(PODMAN, &["exec", &cid, "cat", "/proc/1/comm"], None, 30)
            .is_ok_and(|o| o.status.success() && o.stdout == b"smbd\n")
            && TcpStream::connect_timeout(&address, Duration::from_secs(1)).is_ok()
    }
    fn add(&self, payload: &[u8]) -> io::Result<()> {
        let output = run(
            PODMAN,
            &["exec", "-i", &self.cid()?, "/platform-init", "--add"],
            Some(payload),
            60,
        )?;
        if !output.status.success() {
            return Err(io::Error::other(
                "Samba-Konfiguration konnte nicht aktualisiert werden.",
            ));
        }
        Ok(())
    }
    fn publish(&self, daemon: &Daemon, opts: &Options, plan: &Plan) -> io::Result<()> {
        if !self.ready(opts) {
            return Err(invalid());
        }
        let cid = self.cid()?;
        // A listening TCP socket alone is insufficient. Verify every encrypted tree.
        for (key, user, share) in
            std::iter::once(("", &plan.owner, "Volumes")).chain(plan.rows.iter().map(|r| {
                (
                    r.key.as_str(),
                    &plan.projects[&r.key],
                    plan.assigned[&r.sid].as_str(),
                )
            }))
        {
            let mut login = daemon.login(key)?;
            if !login.locked || login.user != *user {
                return Err(invalid());
            }
            login.password.push('\n');
            let auth = run(
                PODMAN,
                &[
                    "exec",
                    "-i",
                    "--env",
                    "PASSWD_FD=0",
                    &cid,
                    "smbclient",
                    "-p",
                    "1445",
                    "--client-protection=encrypt",
                    "-U",
                    user,
                    &format!("//127.0.0.1/{share}"),
                    "-c",
                    "quit",
                ],
                Some(login.password.as_bytes()),
                12,
            )?;
            if !auth.status.success() {
                return Err(invalid());
            }
        }
        if daemon.current()? != plan.rows {
            return Err(invalid());
        }
        let data = json!({"url":format!("{}/Volumes",opts.url()),"links":plan.links,"sessions":plan.sessions(),
                         "projects":plan.projects,"owner":plan.owner});
        let mut file = tempfile::NamedTempFile::new_in(&daemon.0)?;
        serde_json::to_writer(&mut file, &data)?;
        file.persist(daemon.0.join("platform.json"))?;
        Ok(())
    }
}
impl Drop for Server {
    fn drop(&mut self) {
        if let Ok(None) = self.process.try_wait() {
            // Target only our immutable container ID. Never stop an unrelated
            // process that took over the public name between calls.
            // A revocation can arrive before podman has written its cidfile.
            let until = Instant::now() + Duration::from_secs(45);
            while Instant::now() < until && matches!(self.process.try_wait(), Ok(None)) {
                if let Ok(cid) = self.cid() {
                    let _ = run(PODMAN, &["stop", "-t", "1", &cid], None, 10);
                }
                thread::sleep(Duration::from_millis(100));
            }
            let _ = self.process.kill();
            let _ = self.process.wait();
        }
    }
}

struct Service {
    daemon: Daemon,
    opts: Options,
    endpoint: PathBuf,
    lan: Option<Network>,
    server: Option<Server>,
    plan: Plan,
    announce: Option<Child>,
    dirty: bool,
}
impl Service {
    fn clear(&mut self) -> io::Result<()> {
        let _ = fs::remove_file(&self.endpoint);
        let stage = self
            .lan
            .as_ref()
            .map(|n| n.prepare(Sessions::new()))
            .transpose();
        if let Some(mut child) = self.announce.take() {
            let _ = child.kill();
            let _ = child.wait();
        }
        self.server = None;
        self.plan = Plan::default();
        self.dirty = false;
        stage.map(|_| ())
    }
    fn configure(&mut self, rows: Vec<Row>) -> io::Result<()> {
        if let Some(server) = &self.server {
            if !server.ready(&self.opts) {
                return Ok(());
            }
        } else {
            containers::prepare()?;
        }
        let (plan, payload) = Plan::prepare(&self.daemon, rows, &self.plan, &self.opts)?;
        if let Some(lan) = &self.lan {
            lan.prepare(plan.sessions())?;
        }
        if let Some(server) = &self.server {
            server.add(&payload)?;
        } else {
            self.server = Some(Server::launch(&self.daemon, &self.opts, &payload)?);
        }
        self.plan = plan;
        self.dirty = true;
        Ok(())
    }
    fn tick(&mut self) -> io::Result<()> {
        let rows = self.daemon.current().unwrap_or_default();
        if let Some(server) = &mut self.server {
            // A strict extension may retain clients. Revoke or replacement must
            // tear down the old server and its credentials before proceeding.
            if server.process.try_wait()?.is_some()
                || !self.plan.rows.iter().all(|r| rows.contains(r))
            {
                self.clear()?;
            }
        }
        if rows.is_empty() {
            return Ok(());
        }
        if self.plan.rows != rows {
            self.configure(rows.clone())?;
        }
        if let Some(server) = &self.server {
            if rows != self.plan.rows {
                return Ok(());
            }
            if self.dirty || !self.endpoint.exists() {
                self.dirty = server
                    .publish(&self.daemon, &self.opts, &self.plan)
                    .is_err();
            } else if self
                .endpoint
                .metadata()?
                .modified()?
                .elapsed()
                .unwrap_or_default()
                >= Duration::from_secs(2)
            {
                fs::OpenOptions::new()
                    .write(true)
                    .open(&self.endpoint)?
                    .set_modified(std::time::SystemTime::now())?;
            }
            if self.opts.announce
                && self.endpoint.exists()
                && self
                    .announce
                    .as_mut()
                    .is_none_or(|a| matches!(a.try_wait(), Ok(Some(_))))
            {
                self.announce = Some(
                    Command::new("avahi-publish-service")
                        .args(["ScopeFS", "_smb._tcp", &self.opts.port.to_string()])
                        .spawn()?,
                );
            }
        }
        Ok(())
    }
}
impl Drop for Service {
    fn drop(&mut self) {
        let _ = self.clear();
    }
}
fn main() -> io::Result<()> {
    let opts = Options::parse()?;
    let daemon = Daemon(runtime()?.join("scopefs"));
    if opts.owner || opts.login {
        if !io::stdout().is_terminal() {
            return Err(io::Error::other("Ausgabe nur an einem Terminal erlaubt."));
        }
        let owner = daemon.login("")?;
        if opts.login {
            println!("{}", owner.user);
        }
        println!("{}", owner.password);
        return Ok(());
    }
    if checked(run(
        PODMAN,
        &["info", "--format", "{{.Host.Security.Rootless}}"],
        None,
        60,
    )?)? != "true"
    {
        return Err(io::Error::other("Rootless Podman erforderlich"));
    }
    let _lock = lock(&daemon.0.join("platform.lock"), false)?;
    let endpoint = daemon.0.join("platform.json");
    let _ = fs::remove_file(&endpoint);
    unsafe {
        libc::signal(libc::SIGTERM, stop as *const () as libc::sighandler_t);
        libc::signal(libc::SIGINT, stop as *const () as libc::sighandler_t);
    }
    let lan = if opts.port == 445 {
        Some(Network::start(
            &daemon.0,
            opts.backend(),
            Path::new("/etc/scopefs/mac-demo").is_file(),
        )?)
    } else {
        None
    };
    let mut service = Service {
        daemon,
        opts,
        endpoint,
        lan,
        server: None,
        plan: Plan::default(),
        announce: None,
        dirty: false,
    };
    while !STOP.load(Ordering::Relaxed) {
        let delay = if let Err(err) = service.tick() {
            eprintln!("Freigabe aufgeschoben: {err}");
            30
        } else {
            10
        };
        for _ in 0..delay {
            if STOP.load(Ordering::Relaxed) {
                break;
            }
            thread::sleep(Duration::from_millis(100));
        }
    }
    Ok(())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn share_names_preserve_unicode_and_avoid_collisions() {
        let taken = BTreeSet::from(["volumes".into(), "strasse".into(), "volume-7".into()]);
        assert_eq!(share_name(" Straße ", 7, &taken), "Volume-7_");
        assert_eq!(share_name("Ｖolumes", 5, &taken), "Volume-5");
        assert_eq!(share_name(" .Ä [1]. ", 2, &taken), "Ä _1_");
        assert_eq!(quote("Test Öl"), "Test%20%C3%96l");
        assert_eq!(share_name(&"Ä".repeat(36), 12, &taken), "Volume-12");
    }
}
