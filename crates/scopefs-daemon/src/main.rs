use scopefs_core::*;
use scopefs_ipc::*;
use scopefs_storage::Store;
use serde_json::{json, Value};
use std::{
    fs::{self, File},
    io,
    os::unix::fs::{FileTypeExt, MetadataExt, PermissionsExt},
    path::{Path, PathBuf},
    sync::{Arc, Mutex},
};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    net::{UnixListener, UnixStream},
    signal::unix::{signal, SignalKind},
    time::{timeout, Duration},
};

mod accounts;
mod limits;
mod samba;
mod sessions;
mod shares;

struct State {
    batch: Mutex<()>,
    sessions: Mutex<Vec<Live>>,
    orphans: usize,
    stopping: std::sync::atomic::AtomicBool,
    unsafe_resume: std::sync::atomic::AtomicBool,
    recovered: bool,
    db: Mutex<Store>,
    _db_lock: File,
    runtime: PathBuf,
    data: PathBuf,
    default_data: PathBuf,
}
fn private(p: &Path, create: bool) -> Result<()> {
    if !p.is_absolute() {
        return Err(invalid("Absoluter Pfad erforderlich"));
    }
    if create {
        fs::create_dir_all(p)?;
    }
    let m = fs::symlink_metadata(p)?;
    if !m.is_dir()
        || m.uid() != unsafe { libc::getuid() }
        || m.mode() & 0o777 != 0o700
        || fs::canonicalize(p)? != p
    {
        return Err(invalid(format!(
            "Unsicheres Verzeichnis {} (0700 erforderlich)",
            p.display()
        )));
    }
    Ok(())
}
fn setup() -> Result<(Arc<State>, UnixListener, File)> {
    unsafe {
        libc::umask(0o077);
    }
    if unsafe { libc::getuid() } == 0 {
        return Err(invalid("Nur als normaler Benutzer starten"));
    }
    let rt = runtime()?;
    private(rt.parent().unwrap(), false)?;
    private(&rt, true)?;
    private(&rt.join("mounts"), true)?;
    private(&rt.join("exports"), true)?;
    let lock = File::options()
        .write(true)
        .create(true)
        .truncate(false)
        .open(rt.join("instance.lock"))?;
    if unsafe {
        libc::flock(
            std::os::fd::AsRawFd::as_raw_fd(&lock),
            libc::LOCK_EX | libc::LOCK_NB,
        )
    } != 0
    {
        return Err(err("BUSY", "Dienst läuft schon"));
    }
    let home = std::env::var_os("HOME")
        .map(PathBuf::from)
        .filter(|p| p.is_absolute())
        .ok_or(invalid("Benutzerverzeichnis fehlt"))?;
    let default_data = home.canonicalize()?.join(".local/share/scopefs");
    let data = std::env::var_os("XDG_DATA_HOME")
        .map(PathBuf::from)
        .map(|p| p.join("scopefs"))
        .unwrap_or_else(|| default_data.clone());
    private(&data, true)?;
    let data = data.canonicalize()?;
    let db_lock = File::options()
        .write(true)
        .create(true)
        .truncate(false)
        .open(data.join("store.lock"))?;
    if unsafe {
        libc::flock(
            std::os::fd::AsRawFd::as_raw_fd(&db_lock),
            libc::LOCK_EX | libc::LOCK_NB,
        )
    } != 0
    {
        return Err(err("BUSY", "Datenbank bereits in Gebrauch"));
    }
    let path = data.join("scopefs.sqlite3");
    if let Ok(m) = fs::symlink_metadata(&path) {
        if !m.is_file()
            || m.nlink() != 1
            || m.mode() & 0o077 != 0
            || m.uid() != unsafe { libc::getuid() }
        {
            return Err(invalid("Unsichere Datenbank"));
        }
    }
    shares::local(&rt)?;
    let mut db = Store::open(&path)?;
    let recovered = db.begin_run()?;
    if recovered {
        eprintln!("Unvollständiges Dienstende. Freigaben bleiben bis zur Bestätigung gesperrt.");
    }
    let socket = rt.join("control.sock");
    if fs::symlink_metadata(&socket)
        .is_ok_and(|m| m.file_type().is_socket() && m.uid() == unsafe { libc::getuid() })
    {
        fs::remove_file(&socket)?;
    }
    let l = UnixListener::bind(&socket)?;
    fs::set_permissions(&socket, fs::Permissions::from_mode(0o600))?;
    Ok((
        Arc::new(State {
            db: Mutex::new(db),
            batch: Default::default(),
            _db_lock: db_lock,
            sessions: Mutex::new(vec![]),
            orphans: sessions::orphans(&rt)?,
            stopping: Default::default(),
            unsafe_resume: Default::default(),
            recovered,
            runtime: rt,
            data,
            default_data,
        }),
        l,
        lock,
    ))
}
use scopefs_fuse::{overlaps, Source};
use scopefs_policy::Policy;
use sessions::Live;
fn string<'a>(v: &'a Value, k: &str) -> Result<&'a str> {
    v[k].as_str().ok_or_else(|| invalid(format!("{k} fehlt")))
}
fn expected(v: &Value) -> Result<u64> {
    v["expected_revision"]
        .as_u64()
        .ok_or(invalid("Revision erforderlich"))
}
fn busy() -> Error {
    err(
        "BUSY",
        "Eine Sitzung ist noch aktiv oder die Quelle überschneidet sich.",
    )
}
// A new volume only permits traversal of the root. Count effective grants
// independently of the visible page, including exclusions and read-only mode.
fn configured(p: &Profile, pol: &Policy) -> bool {
    p.rules.iter().any(|rule| {
        if rule.path == "/" && rule.scope == Scope::Node {
            return false;
        }
        let Ok(target) = VPath::new(&rule.path) else {
            return false;
        };
        let rights = pol.evaluate(&target);
        rights[V].allowed
            && rule.rights()[R..]
                .iter()
                .zip(&rights[R..])
                .any(|(grant, effective)| *grant == Right::Allow && effective.allowed)
    })
}

fn describe(saved: Saved, params: &Value) -> Result<Value> {
    let mut out = json!(saved);
    if params["with_access"] == true {
        out["configured"] = json!(configured(&saved.profile, &Policy::new(&saved.profile)?));
    }
    Ok(out)
}

impl State {
    fn source(&self, p: &Profile) -> Result<Source> {
        self.source_path(&p.source)
    }
    fn source_path(&self, path: &str) -> Result<Source> {
        // Keep the home directory and the default store protected even if
        // XDG_DATA_HOME points outside the user's home for this session.
        if overlaps(Path::new(path), &self.default_data) {
            return Err(invalid(
                "Bitte einen Projektordner außerhalb der ScopeFS-Daten wählen",
            ));
        }
        Source::open(path, &self.runtime, &self.data)
    }
    fn doctor(&self, params: &Value) -> Result<Value> {
        let device = File::options().read(true).write(true).open("/dev/fuse");
        let helper = Path::new("/usr/bin/fusermount3").is_file()
            && unsafe { libc::access(c"/usr/bin/fusermount3".as_ptr(), libc::X_OK) } == 0;
        let openat2 = scopefs_fuse::supported();
        let mut report = json!({
            "version": env!("CARGO_PKG_VERSION"), "ipc": 1,
            "fuse": device.is_ok() && helper, "openat2": openat2,
            "runtime": self.runtime.is_dir(), "database": self.data.is_dir(),
            "direct": true, "defaults": DEFAULTS, "orphans": self.orphans,
            "recovered": self.recovered
        });
        if let Err(e) = device {
            report["mount_error"] = json!(format!(
                "Kein Zugriff auf /dev/fuse ({e}). Bitte FUSE und die Geräteberechtigungen prüfen."
            ));
        } else if !helper {
            report["mount_error"] =
                json!("fusermount3 fehlt oder ist nicht ausführbar. Bitte das Paket fuse3 prüfen.");
        } else if !openat2 {
            report["mount_error"] =
                json!("Der Linux-Kernel erlaubt die sichere Pfadauflösung mit openat2 nicht.");
        }
        if params.get("source").is_some() {
            let path = string(params, "source")?;
            self.source_path(path)?;
            report["source_ok"] = json!(true);
        }
        Ok(report)
    }
    fn get(&self, v: &Value) -> Result<Saved> {
        let db = self.db.lock().unwrap();
        if let Some(name) = v["name"].as_str() {
            db.get(name, true)
        } else {
            db.get(string(v, "profile_id")?, false)
        }
    }
    fn handle(&self, r: Request) -> Result<Value> {
        let v = &r.params;
        let method = r.method.as_str();
        let offset = v["offset"].as_u64().unwrap_or(0);
        let limit = v["limit"].as_u64().unwrap_or(200).clamp(1, 200);
        match method {
            "system.info" | "system.doctor" => self.doctor(v),
            "profile.list" => {
                let db = self.db.lock().unwrap();
                let mut list = db.list(offset, limit)?;
                if v["with_access"] == true {
                    for row in &mut list {
                        let p = db.get(string(row, "id")?, false)?.profile;
                        row["configured"] = json!(configured(&p, &Policy::new(&p)?));
                    }
                }
                Ok(json!(list))
            }
            "profile.get" => describe(self.get(v)?, v),
            "share.credentials" | "share.credentials.save" => {
                let key = string(v, "profile_id")?;
                // Serialize saving with mount reservations, revocation and deletion.
                let sessions = self.sessions.lock().unwrap();
                let locked = sessions
                    .iter()
                    .any(|s| (key.is_empty() || s.key == key) && (s.pending || s.share.is_some()));
                let account_id = if key.is_empty() {
                    None
                } else {
                    let db = self.db.lock().unwrap();
                    db.get(key, false)?;
                    db.account(key)?
                };
                let number = account_id.map(|(n, _)| n);
                let account = if method == "share.credentials.save" {
                    if locked {
                        return Err(err("BUSY", "Bitte zuerst die Freigabe deaktivieren."));
                    }
                    accounts::save(&self.data, key, number, v)?
                } else {
                    accounts::load(&self.data, key, number, true)?
                };
                Ok(json!({"user":account.user, "password":account.password,
                    "revision":account.revision, "locked":locked, "port":account_id.and_then(|(_,p)|p),"account_number":number}))
            }
            "volume.credentials" => {
                let key = string(v, "profile_id")?;
                let sessions = self.sessions.lock().unwrap();
                let live = sessions
                    .iter()
                    .find(|s| s.key == key && s.status == "active" && s.share.is_some())
                    .ok_or(invalid("Keine aktive SMB-Freigabe"))?;
                let mut out = live.info()["samba"].take();
                if out["port"].is_null() {
                    return Err(invalid(
                        "Kein Einzelport. Bitte share.credentials verwenden.",
                    ));
                }
                out["password"] = json!(accounts::load(&self.data, key, None, false)?.password);
                Ok(out)
            }
            "policy.selection" => {
                let saved = self.get(v)?;
                if saved.revision != expected(v)? {
                    return Err(err(
                        "REVISION_CONFLICT",
                        "Profil wurde inzwischen geändert.",
                    ));
                }
                let mut p = saved.profile;
                let selection = scopefs_policy::Selection::new(
                    &p,
                    serde_json::from_value(v["selection"].clone())?,
                )?;
                let (profile, parents) = if let Some(change) = v.get("change") {
                    let parents =
                        selection.apply(&mut p, serde_json::from_value(change.clone())?)?;
                    (Some(&p), parents)
                } else {
                    (None, vec![])
                };
                Ok(json!({"rights": selection.rights(&p)?, "profile": profile, "parents": parents}))
            }
            "profile.save" | "policy.validate" => {
                let mut p: Profile = serde_json::from_value(v["profile"].clone())?;
                let key = v["profile_id"].as_str();
                if v["import"] == true {
                    if key.is_some() {
                        return Err(invalid("Import erstellt ein neues Profil"));
                    }
                    p.protect()
                }
                if method == "profile.save" && v["confirm_exclusions"] != true {
                    if let Some(k) = key {
                        let old = self.db.lock().unwrap().get(k, false)?;
                        if old.profile.exclude.iter().any(|e| !p.exclude.contains(e)) {
                            return Err(invalid("Entfernen der Ausschlüsse bestätigen"));
                        }
                    } else {
                        p.protect()
                    }
                }
                Policy::new(&p)?;
                self.source(&p)?;
                if serde_json::to_vec(&p)?.len() > 850_000 {
                    return Err(invalid("Profil zu groß"));
                }
                if method == "policy.validate" {
                    return Ok(json!({"valid":true}));
                }
                let guard = self.sessions.lock().unwrap();
                if guard
                    .iter()
                    .any(|s| Some(s.key.as_str()) == key && s.live())
                {
                    return Err(busy());
                }
                let rev = if key.is_some() { expected(v)? } else { 0 };
                describe(self.db.lock().unwrap().save(&p, key, rev)?, v)
            }
            "profile.delete" => {
                let key = string(v, "profile_id")?;
                let guard = self.sessions.lock().unwrap();
                if guard.iter().any(|s| s.key == key) {
                    return Err(busy());
                }
                self.db.lock().unwrap().delete(key, expected(v)?)?;
                accounts::forget(&self.data, key);
                Ok(json!({"deleted":true}))
            }
            "tree.list" | "policy.explain" => {
                let (p, rev) = if let Some(draft) = v.get("draft") {
                    (serde_json::from_value(draft.clone())?, None)
                } else {
                    let a = self.get(v)?;
                    (a.profile, Some(a.revision))
                };
                let pol = Policy::new(&p)?;
                let path = VPath::new(string(v, "path")?)?;
                if method == "tree.list" {
                    return self.source(&p)?.list(
                        &pol,
                        &path,
                        v["preview"] == true,
                        offset as usize,
                        limit as usize,
                    );
                }
                let op = string(v, "operation")?;
                let index = RIGHTS
                    .iter()
                    .position(|k| *k == op)
                    .ok_or(invalid("Unbekanntes Recht"))?;
                let mut out = json!(pol.evaluate(&path)[index]);
                out["revision"] = json!(rev);
                Ok(out)
            }
            "session.mount" => {
                let a = self.get(v)?;
                if expected(v)? != a.revision {
                    let mut e = err("REVISION_CONFLICT", "Revision veraltet");
                    e.current_revision = Some(a.revision);
                    return Err(e);
                }
                if a.profile.mode == Mode::Direct && v["confirm_direct"] != true {
                    return Err(invalid(
                        "Direktmodus erfordert Freigabe und --confirm-direct",
                    ));
                }
                let pol = Policy::new(&a.profile)?;
                if v["require_configured"] == true && !configured(&a.profile, &pol) {
                    return Err(invalid("Bitte zuerst Zugriffsrechte vergeben"));
                }
                let src = self.source(&a.profile)?;
                let mut live = Live::new(&a, &self.runtime, src.key()?, v["samba"] == true)?;
                {
                    let mut sessions = self.sessions.lock().unwrap();
                    if sessions.iter().any(|s| {
                        s.live()
                            && (s.key == a.id
                                || overlaps(&s.root, &live.root)
                                || s.identity == live.identity)
                    }) {
                        return Err(busy());
                    }
                    if self.get(v)?.revision != a.revision {
                        return Err(busy());
                    }
                    sessions.push(live.reservation());
                }
                let result = live.start(src, pol);
                if let Err(e) = &result {
                    live.block();
                    live.cleanup();
                    live.status = "error";
                    live.cause = e.message.clone();
                }
                let mut sessions = self.sessions.lock().unwrap();
                let index = sessions
                    .iter()
                    .position(|s| s.sid == live.sid)
                    .ok_or_else(busy)?;
                if sessions[index].status != "mounting"
                    || self.stopping.load(std::sync::atomic::Ordering::SeqCst)
                {
                    live.block();
                    live.cleanup();
                    sessions.remove(index);
                    return Err(busy());
                }
                if result.is_ok() && v["samba"] == true {
                    let db = self.db.lock().unwrap();
                    let r = db
                        .enable_volume(&a.id, a.revision, v["shared"] != true)
                        .and_then(|port| live.export(&self.data, port));
                    if let Err(e) = r {
                        live.block();
                        live.cleanup();
                        sessions.remove(index);
                        if let Err(failure) = db.disable_volume(&a.id) {
                            self.unsafe_resume
                                .store(true, std::sync::atomic::Ordering::SeqCst);
                            return Err(failure);
                        }
                        return Err(e);
                    }
                }
                let out = live.info();
                let logged = self.db.lock().unwrap().event(
                    &a.id,
                    &live.sid,
                    a.revision,
                    method,
                    live.status,
                    result.as_ref().err().map_or("", |e| &e.code),
                );
                if logged.is_err() {
                    if live.share.is_some()
                        && self.db.lock().unwrap().disable_volume(&a.id).is_err()
                    {
                        self.unsafe_resume
                            .store(true, std::sync::atomic::Ordering::SeqCst);
                    }
                    live.block();
                    live.cleanup();
                    sessions.remove(index);
                    logged?
                }
                sessions[index] = live;
                result?;
                Ok(out)
            }
            "share.start" => self.start_shares(v),
            "share.stop" => {
                let _batch = self.batch.lock().unwrap();
                self.stop_shares(v["projects"].as_array().ok_or(invalid("Projekte fehlen"))?)
            }
            "network.set" => self.network(v),
            "session.list" | "share.status" => {
                let _batch = self.batch.lock().unwrap();
                let mut sessions = self.sessions.lock().unwrap();
                // One consistent mount snapshot per page, independent of the number of views.
                let table = if sessions.iter().any(|s| s.status == "active") {
                    fs::read_to_string("/proc/self/mountinfo").unwrap_or_default()
                } else {
                    String::new()
                };
                for s in sessions.iter_mut() {
                    s.refresh(&table);
                    if s.status == "blocked_busy" && s.share.is_some() {
                        s.cleanup();
                    }
                }
                sessions.retain(|s| s.status != "inactive");
                let page = json!(sessions
                    .iter()
                    .skip(offset as usize)
                    .take(limit as usize)
                    .map(Live::info)
                    .collect::<Vec<_>>());
                if method == "share.status" {
                    Ok(self.status(&sessions, page))
                } else {
                    Ok(page)
                }
            }
            "session.revoke" | "session.cleanup" => {
                let key = string(v, "profile_id")?;
                let sid = v
                    .get("session_id")
                    .filter(|s| !s.is_null())
                    .map(|s| s.as_str().ok_or_else(|| invalid("Ungültige Sitzungs-ID")))
                    .transpose()?;
                let mut sessions = self.sessions.lock().unwrap();
                if self.stopping.load(std::sync::atomic::Ordering::SeqCst) {
                    return Err(busy());
                }
                let mut out = json!({"status":"inactive"});
                let target = |s: &Live| s.key == key && sid.is_none_or(|id| id == s.sid);
                let mut failure = None;
                if method == "session.revoke" {
                    let disable = sid.is_none() || sessions.iter().any(|s| target(s) && s.live());
                    // Block every matching gate before the first fallible operation.
                    for s in sessions.iter_mut().filter(|s| target(s)) {
                        s.block();
                    }
                    self.narrow(&sessions);
                    if disable {
                        if let Err(e) = self.db.lock().unwrap().disable_volume(key) {
                            self.unsafe_resume
                                .store(true, std::sync::atomic::Ordering::SeqCst);
                            failure = Some(err("REVOKE_PERSIST", format!("Zugriff gesperrt. Speicherung fehlgeschlagen. Beim Neustart bleiben alle Freigaben aus. {}", e.message)));
                        }
                    }
                }
                for s in sessions.iter_mut().filter(|s| target(s)) {
                    if method == "session.cleanup" && matches!(s.status, "mounting" | "active") {
                        out = s.info();
                        continue;
                    }
                    if s.pending {
                        s.block();
                        out = s.info();
                        continue;
                    }
                    s.block();
                    for _ in 0..100 {
                        s.cleanup();
                        if s.status != "revoking" {
                            break;
                        }
                        std::thread::sleep(Duration::from_millis(10))
                    }
                    if let Err(e) = self
                        .db
                        .lock()
                        .unwrap()
                        .event(key, &s.sid, s.revision, method, s.status, "")
                    {
                        failure.get_or_insert(e);
                    }
                    if out["status"] != "revoking"
                        && (out["status"] != "blocked_busy" || s.status == "revoking")
                    {
                        out = s.info()
                    }
                }
                sessions.retain(|s| s.status != "inactive");
                if let Some(e) = failure {
                    return Err(e);
                }
                if out["status"] == "revoking" {
                    return Err(err("BUSY", "Sperre noch ausstehend"));
                }
                Ok(out)
            }
            "access.stats" => {
                let key = string(v, "profile_id")?;
                let sid = string(v, "session_id")?;
                let enable = v
                    .get("enabled")
                    .map(|v| v.as_bool().ok_or(invalid("Ungültige Auswahl")))
                    .transpose()?;
                let sessions = self.sessions.lock().unwrap();
                let live = sessions
                    .iter()
                    .find(|s| s.key == key && s.sid == sid && s.status == "active")
                    .ok_or_else(busy)?;
                Ok(live.activity(enable))
            }
            "audit.list" => Ok(json!(self.db.lock().unwrap().audit(
                string(v, "profile_id")?,
                offset,
                limit
            )?)),
            "audit.clear" => {
                Ok(json!({"removed":self.db.lock().unwrap().clear(string(v,"profile_id")?)?}))
            }
            _ => Err(err("UNKNOWN_METHOD", "Unbekannte Methode")),
        }
    }
    fn shutdown(&self) {
        let _batch = self.batch.lock().unwrap();
        self.stopping
            .store(true, std::sync::atomic::Ordering::SeqCst);
        let mut sessions = self.sessions.lock().unwrap();
        for s in sessions.iter_mut() {
            s.block()
        }
        let _ = shares::local(&self.runtime);
        // systemd signals the daemon first. Leave the Podman clients alive
        // while their workers stop the servers and release the bind mounts.
        let deadline = std::time::Instant::now() + Duration::from_secs(12);
        while sessions
            .iter()
            .filter_map(|s| s.share.as_ref())
            .any(|s| !s.stopped())
            && std::time::Instant::now() < deadline
        {
            std::thread::sleep(Duration::from_millis(100));
        }
        for s in sessions.iter_mut() {
            s.cleanup()
        }
    }
}
async fn client(s: Arc<State>, mut socket: UnixStream) -> io::Result<()> {
    if socket.peer_cred()?.uid() != unsafe { libc::getuid() } {
        return Ok(());
    }
    let mut buf = [0; 8192];
    let mut line = Vec::new();
    loop {
        let n = timeout(Duration::from_secs(30), socket.read(&mut buf)).await??;
        if n == 0 {
            return Ok(());
        }
        for &c in &buf[..n] {
            if line.len() >= MAX {
                socket
                    .write_all(&response("", Err(err("TOO_LARGE", "Nachricht über 1 MiB"))))
                    .await?;
                return Ok(());
            }
            if c != b'\n' {
                line.push(c);
                continue;
            }
            let b = match parse(&line) {
                Ok(req) => {
                    let id = req.id.clone();
                    let state = s.clone();
                    tokio::task::spawn_blocking(move || response(&id, state.handle(req))).await?
                }
                Err(e) => response("", Err(e)),
            };
            socket.write_all(&b).await?;
            line.clear();
        }
    }
}
#[tokio::main]
async fn main() -> Result<()> {
    if let Err(e) = limits::raise() {
        eprintln!("Limit für offene Dateien bleibt unverändert: {e}");
    }
    let (s, l, _lock) = setup()?;
    // Only resume explicitly registered volumes at the exact allowed revision.
    // A regular CLI session is always transient.
    let volumes = s.db.lock().unwrap().volumes()?;
    for (key, revision, separate) in volumes {
        if let Err(e)=s.handle(Request{v:1,id:"startup".into(),method:"session.mount".into(),
            params:json!({"profile_id":key,"expected_revision":revision,"samba":true,"shared":!separate,"confirm_direct":true})}){
            eprintln!("Projekt {key}: {}",e.message);
        }
    }
    let mut term = signal(SignalKind::terminate())?;
    loop {
        tokio::select! {
        con=l.accept()=>match con {
            Ok((socket,_))=>{tokio::spawn(client(s.clone(),socket));}
            // A temporary shortage must not end the service with all its views.
            Err(e)=>{
                eprintln!("Verbindung nicht angenommen: {e}");
                tokio::time::sleep(Duration::from_millis(250)).await;
            }
        },
        _=term.recv()=>break,
        _=tokio::signal::ctrl_c()=>break,
        }
    }
    s.shutdown();
    fs::remove_file(s.runtime.join("control.sock"))?;
    if !s.unsafe_resume.load(std::sync::atomic::Ordering::SeqCst) {
        s.db.lock().unwrap().finish_run()?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_effective_access_counts_for_desktop_sharing() {
        let mut p: Profile = serde_json::from_value(json!({
            "schema":1,"name":"Example","source":"/example","mode":"read_only",
            "rules":[{"path":"/","scope":"self","visible":"allow","read":"allow"}]
        }))
        .unwrap();
        let ready = |p: &Profile| configured(p, &Policy::new(p).unwrap());
        assert!(!ready(&p));
        p.rules[0].scope = Scope::Subtree;
        assert!(ready(&p));
        p.rules[0].scope = Scope::Node;
        p.rules.push(
            serde_json::from_value(json!({
                "path":"/project.log","scope":"self","visible":"allow","write":"allow"
            }))
            .unwrap(),
        );
        assert!(!ready(&p));
        p.mode = Mode::Direct;
        assert!(ready(&p));
        p.exclude.push("*.log".into());
        assert!(!ready(&p));
        p.exclude.clear();
        p.rules[0].visible = Right::Deny;
        assert!(!ready(&p));
    }
}
