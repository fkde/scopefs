//! Native Linux acceptance tests. Never installed by the desktop packages.
//! Assertions must also run when the VM uses the release-mode test binary.
use serde_json::{json, Value};
use std::env;
use std::fs::{self, File};
use std::io::{self, BufRead, BufReader, Read, Write};
use std::os::fd::{AsRawFd, IntoRawFd};
use std::os::unix::fs::{FileExt, MetadataExt, PermissionsExt};
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Output, Stdio};
use std::thread::{self, sleep};
use std::time::{Duration, Instant};
use tempfile::{Builder, TempDir};

const IMAGE: &str = "localhost/scopefs-samba:1";

macro_rules! call {
    ($method:expr $(,$($params:tt)*)?) => {
        checked(rpc($method, json!({$($($params)*)?})))
    }
}
macro_rules! reject {
    ($code:literal, $method:literal, $($params:tt)*) => {
        assert_eq!(rpc($method, json!({$($params)*}))["error"]["code"], $code, $method)
    }
}

mod desktop;
mod files;
mod integration;
mod lan;
mod service;
mod smb;

fn main() {
    // All suites operate as a normal user. Only the explicit demo can run outside
    // a disposable guest, and even it must be launched with the test image.
    assert_ne!(unsafe { libc::getuid() }, 0);
    unsafe {
        libc::umask(0o077);
    }
    let args: Vec<_> = env::args().skip(1).collect();
    let (suite, args) = args.split_first().expect("missing test suite");
    if suite != "integration" {
        assert!(flag("SCOPEFS_TEST_VM"));
    }
    match suite.as_str() {
        "integration" => integration::exercise(),
        "crash" => service::crash(),
        "descriptors" => service::descriptors(&args[0]),
        "shares" => service::shares(&args[0]),
        "file_operations" => files::exercise(&args[0]),
        "credentials" => desktop::credentials(args),
        "desktop_local" => desktop::local(&args[0], &args[1]),
        "volumes" => smb::volumes(),
        "agent_platform" => smb::demo(),
        "smb_startup" => smb::startup(),
        "smb_stress" => smb::stress(),
        "lan" => lan::exercise(&args[0]),
        "check-source" => assert_eq!(json_ctl(&["doctor", &args[0], "--json"])["source_ok"], true),
        other => panic!("Unknown test suite {other}"),
    }
}

fn flag(name: &str) -> bool {
    env::var(name).is_ok_and(|s| s == "1")
}
fn home() -> PathBuf {
    env::var_os("HOME").unwrap().into()
}
fn runtime() -> PathBuf {
    PathBuf::from(env::var_os("XDG_RUNTIME_DIR").unwrap()).join("scopefs")
}
fn socket() -> PathBuf {
    runtime().join("control.sock")
}
fn path(s: &Path) -> &str {
    s.to_str().unwrap()
}
fn strval(v: &Value) -> &str {
    v.as_str().unwrap()
}
fn list(v: &Value) -> &[Value] {
    v.as_array().unwrap()
}
fn one(v: &Value) -> &Value {
    assert_eq!(list(v).len(), 1);
    &v[0]
}
fn field_count(v: &Value) -> usize {
    v.as_object().unwrap().len()
}
fn read_json(file: impl AsRef<Path>) -> Value {
    serde_json::from_slice(&fs::read(file).unwrap()).unwrap()
}
fn write_json(file: impl AsRef<Path>, data: &Value) {
    fs::write(file, serde_json::to_vec(data).unwrap()).unwrap()
}
fn tmp(name: &str) -> TempDir {
    Builder::new()
        .prefix(&format!("scopefs-{name}-"))
        .tempdir()
        .unwrap()
}

fn seconds(n: u64) -> Duration {
    Duration::from_secs(n)
}
fn pause(ms: u64) {
    sleep(Duration::from_millis(ms));
}
#[track_caller]
fn wait_for<T>(timeout: u64, mut check: impl FnMut() -> Option<T>) -> T {
    let end = Instant::now() + seconds(timeout);
    loop {
        if let Some(value) = check() {
            return value;
        }
        assert!(Instant::now() < end, "timeout after {timeout} seconds");
        pause(250);
    }
}
#[track_caller]
fn until(timeout: u64, mut check: impl FnMut() -> bool) {
    wait_for(timeout, || check().then_some(()))
}
fn connect(timeout: u64) -> io::Result<UnixStream> {
    let stream = UnixStream::connect(socket())?;
    stream.set_read_timeout(Some(seconds(timeout)))?;
    stream.set_write_timeout(Some(seconds(timeout)))?;
    Ok(stream)
}
fn request(method: &str, params: Value) -> Vec<u8> {
    let mut bytes =
        serde_json::to_vec(&json!({"v":1,"id":"qa","method":method,"params":params})).unwrap();
    bytes.push(b'\n');
    bytes
}
fn response(reader: &mut impl BufRead) -> Value {
    let mut line = String::new();
    reader.read_line(&mut line).unwrap();
    assert!(line.ends_with('\n'));
    serde_json::from_str(&line).unwrap()
}
fn exchange(mut s: UnixStream, method: &str, params: Value) -> Value {
    s.write_all(&request(method, params)).unwrap();
    response(&mut BufReader::new(s))
}
fn rpc(method: &str, params: Value) -> Value {
    exchange(connect(45).unwrap(), method, params)
}
#[track_caller]
fn checked(mut reply: Value) -> Value {
    assert!(
        reply.get("error").is_none(),
        "IPC error: {}",
        reply["error"]["code"]
    );
    reply.get_mut("result").expect("missing result").take()
}
fn profile(name: &str, source: &Path) -> Value {
    json!({"schema":1,"name":name,"source":source,"mode":"read_only","rules":[
        {"path":"/","scope":"subtree","visible":"allow","read":"allow"}
    ]})
}
fn fixture(source: &Path, name: &str, mode: &str) -> Value {
    success(Command::new("scripts/fixture").arg(source));
    let mut p = read_json("tests/demo-profile.json");
    p["name"] = json!(name);
    p["source"] = json!(source);
    p["mode"] = json!(mode);
    p
}
fn sessions(rows: &[Value]) -> Value {
    Value::Object(
        rows.iter()
            .map(|r| (strval(&r["profile_id"]).to_owned(), r["session_id"].clone()))
            .collect(),
    )
}

#[track_caller]
fn success(cmd: &mut Command) {
    assert!(cmd.status().unwrap().success(), "command failed: {cmd:?}");
}
fn timed(timeout: u64, program: impl AsRef<std::ffi::OsStr>) -> Command {
    let mut cmd = Command::new("timeout");
    cmd.arg("--kill-after=5")
        .arg(timeout.to_string())
        .arg(program);
    cmd
}
fn output(cmd: &mut Command, input: Option<&[u8]>) -> Output {
    cmd.stdout(Stdio::piped()).stderr(Stdio::piped());
    if input.is_some() {
        cmd.stdin(Stdio::piped());
    }
    let mut child = cmd.spawn().unwrap();
    if let Some(buf) = input {
        child.stdin.take().unwrap().write_all(buf).unwrap();
    }
    let out = child.wait_with_output().unwrap();
    assert!(
        !matches!(out.status.code(), None | Some(124..=127)),
        "command timed out or failed to start: {cmd:?}"
    );
    out
}
fn text(out: &Output) -> &str {
    std::str::from_utf8(&out.stdout).unwrap().trim()
}
fn diagnostic(out: &Output) -> String {
    format!(
        "{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    )
}
fn command_code(program: &str, args: &[&str], code: i32) -> String {
    let out = output(timed(45, program).args(args), None);
    assert_eq!(
        out.status.code(),
        Some(code),
        "{program} {args:?}: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    text(&out).to_owned()
}
fn ctl(args: &[&str]) -> String {
    command_code("scopefsctl", args, 0)
}
fn json_ctl(args: &[&str]) -> Value {
    serde_json::from_str(&ctl(args)).unwrap()
}
fn service_pid() -> i32 {
    command_code(
        "systemctl",
        &[
            "--user",
            "show",
            "-p",
            "MainPID",
            "--value",
            "scopefsd.service",
        ],
        0,
    )
    .parse()
    .unwrap()
}
fn open_fds(pid: u32) -> usize {
    fs::read_dir(format!("/proc/{pid}/fd")).unwrap().count()
}
fn close(file: File) -> io::Result<()> {
    if unsafe { libc::close(file.into_raw_fd()) } == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}
fn token(n: usize) -> String {
    let mut bytes = vec![0; n];
    File::open("/dev/urandom")
        .unwrap()
        .read_exact(&mut bytes)
        .unwrap();
    bytes.iter().map(|x| format!("{x:02x}")).collect()
}

// The test daemon and desktop share an isolated runtime and data store. Keep
// the account's original environment available for rootless Podman.
struct Sandbox {
    dir: TempDir,
    original: Vec<(&'static str, Option<std::ffi::OsString>)>,
}
impl Sandbox {
    fn new(name: &str) -> Self {
        let dir = tmp(name);
        fs::create_dir(dir.path().join("run")).unwrap();
        let original = [
            "XDG_RUNTIME_DIR",
            "XDG_DATA_HOME",
            "QT_QPA_PLATFORM",
            "SCOPEFS_CREDENTIAL_TEST",
            "SCOPEFS_TEST_LAN",
        ]
        .into_iter()
        .map(|key| (key, env::var_os(key)))
        .collect();
        env::set_var("XDG_RUNTIME_DIR", dir.path().join("run"));
        env::set_var("XDG_DATA_HOME", dir.path().join("data"));
        Self { dir, original }
    }
    fn path(&self) -> &Path {
        self.dir.path()
    }
    fn restore(&self) {
        for (k, v) in &self.original {
            if let Some(value) = v {
                env::set_var(k, value)
            } else {
                env::remove_var(k)
            }
        }
    }
}
impl Drop for Sandbox {
    fn drop(&mut self) {
        self.restore();
    }
}

struct Daemon(Child);
impl Daemon {
    fn start(binary: &str, timeout: u64) -> Self {
        Self::spawn(&mut Command::new(binary), timeout)
    }
    fn spawn(cmd: &mut Command, timeout: u64) -> Self {
        let mut daemon = Self(cmd.spawn().unwrap());
        until(timeout, || {
            assert!(daemon.0.try_wait().unwrap().is_none(), "daemon stopped");
            match connect(timeout) {
                Ok(s) => {
                    checked(exchange(s, "system.info", json!({})));
                    true
                }
                Err(e)
                    if matches!(
                        e.kind(),
                        io::ErrorKind::NotFound | io::ErrorKind::ConnectionRefused
                    ) =>
                {
                    false
                }
                Err(e) => panic!("{e}"),
            }
        });
        daemon
    }
    fn stop(mut self, timeout: u64) {
        assert_eq!(unsafe { libc::kill(self.0.id() as i32, libc::SIGTERM) }, 0);
        let status = wait_for(timeout, || self.0.try_wait().unwrap());
        assert!(status.success(), "{status}");
    }
}
impl Drop for Daemon {
    fn drop(&mut self) {
        if self.0.try_wait().is_ok_and(|s| s.is_none()) {
            let _ = self.0.kill();
            let _ = self.0.wait();
        }
    }
}
