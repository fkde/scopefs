//! Shared exports only register with the platform. Optional legacy ports use a dedicated container.
//! The container only sees the filtered mount and its own read-only password.
use super::*;
use std::os::fd::AsRawFd;
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread;

const PODMAN: &str = "/usr/bin/podman";
const IMAGE: &str = "localhost/scopefs-samba:1";

pub struct Share {
    number: u64,
    port: Option<u16>,
    cancel: Arc<AtomicBool>,
    status: Arc<Mutex<String>>,
}

// Do not mark an open forwarding socket as a working encrypted share.
// Authenticate from the container itself. Never place passwords in argv.
fn ready(name: &str, password: &str) -> bool {
    use std::io::Write;
    let Ok(mut probe) = limits::restore(&mut Command::new("/usr/bin/timeout"))
        .args([
            "-k",
            "1",
            "5",
            PODMAN,
            "--remote=false",
            "exec",
            "-i",
            "--env",
            "PASSWD_FD=0",
            name,
            "smbclient",
            "-p",
            "1445",
            "--client-protection=encrypt",
            "-U",
            "agent",
            "//127.0.0.1/workspace",
            "-c",
            "quit",
        ])
        .stdin(Stdio::piped())
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .spawn()
    else {
        return false;
    };
    let sent = writeln!(probe.stdin.take().unwrap(), "{password}").is_ok();
    probe.wait().is_ok_and(|s| s.success()) && sent
}

impl Share {
    pub fn spawn(
        data: &Path,
        key: &str,
        path: &Path,
        mode: Mode,
        (number, port): (u64, Option<u16>),
    ) -> Result<Self> {
        use std::io::Write;
        let account = accounts::load(data, key, Some(number), true)?;
        let Some(port) = port else {
            return Ok(Self {
                number,
                port: None,
                cancel: Default::default(),
                status: Arc::new(Mutex::new("mounted".into())),
            });
        };
        // The unmodified per-project image expects a single raw password,
        // never the account metadata. Keep it private for the container lifetime.
        let mut cred = tempfile::NamedTempFile::new_in(runtime()?)?;
        writeln!(cred, "{}", account.password)?;
        let csv = |p: &Path| -> Result<String> {
            p.to_str()
                .filter(|s| !s.contains([',', '"', '\r', '\n']))
                .map(str::to_owned)
                .ok_or(invalid("Pfad für Podman ungeeignet"))
        };
        let bind = if mode == Mode::Direct { "rw" } else { "ro" };
        // Podman 6 on Manjaro uses pasta. Keep the network namespace
        // explicit and retain slirp4netns for older Ubuntu installations.
        let network = if Path::new("/usr/bin/pasta").is_file() {
            "--network=pasta"
        } else {
            "--network=slirp4netns"
        };
        let name = format!("scopefs-smb-{key}");
        let mut command = Command::new(PODMAN);
        command
            .args([
                "--remote=false",
                "run",
                "--rm",
                "--replace",
                "--pull=never",
                "--name",
                &name,
                "--http-proxy=false",
                network,
                "--security-opt=no-new-privileges",
                "--publish",
                &format!("127.0.0.1:{port}:1445"),
                "--mount",
                &format!("type=bind,src={},dst=/credential,ro", csv(cred.path())?),
                "--mount",
                &format!("type=bind,src={},dst=/workspace,{bind}", csv(path)?),
                IMAGE,
                bind,
            ])
            .stdin(Stdio::null())
            .stdout(Stdio::null());
        let cancel = Arc::new(AtomicBool::new(false));
        let status = Arc::new(Mutex::new("starting".into()));
        let stop = cancel.clone();
        let state = status.clone();
        let lock = File::open(accounts::path(data, key)?)?;
        thread::Builder::new().name("smb".into()).spawn(move || {
            let _credential = cred;
            // A replacement waits for the old instance to release its port.
            let mut run = || -> io::Result<()> {
                if unsafe { libc::flock(lock.as_raw_fd(), libc::LOCK_EX) } != 0 {
                    return Err(io::Error::last_os_error());
                }
                if stop.load(Ordering::Acquire) {
                    return Ok(());
                }
                let mut child = limits::restore(&mut command).spawn()?;
                loop {
                    if child.try_wait()?.is_some() {
                        break;
                    }
                    if stop.load(Ordering::Acquire) {
                        // A revoke can arrive while Podman is still creating
                        // the container. Allow creation and --rm cleanup to
                        // finish instead of killing the client mid-operation.
                        for attempt in 0..40 {
                            if child.try_wait()?.is_some() {
                                return Ok(());
                            }
                            if attempt % 8 == 0 {
                                let _ = limits::restore(&mut Command::new(PODMAN))
                                    .args(["--remote=false", "stop", "--ignore", "-t", "1", &name])
                                    .stdout(Stdio::null())
                                    .status();
                            }
                            thread::sleep(Duration::from_millis(100));
                        }
                        if child.try_wait()?.is_none() {
                            let _ = child.kill();
                        }
                        let _ = child.wait();
                        break;
                    }
                    if *state.lock().unwrap() == "starting"
                        && std::net::TcpStream::connect(("127.0.0.1", port)).is_ok()
                        && ready(&name, &account.password)
                    {
                        *state.lock().unwrap() = "ready".into();
                    }
                    thread::sleep(Duration::from_millis(250));
                }
                Ok(())
            };
            let _ = run();
            *state.lock().unwrap() = "stopped".into();
        })?;
        Ok(Self {
            number,
            port: Some(port),
            cancel,
            status,
        })
    }
    pub fn info(&self) -> Value {
        let Some(port) = self.port else {
            return json!({"backend":"shared","account_number":self.number,"state":"mounted","port":null});
        };
        json!({"backend":"separate","account_number":self.number,"port":port,"state":*self.status.lock().unwrap(),"user":"agent",
        "url":format!("smb://127.0.0.1:{}/workspace",port)})
    }
    pub fn stop(&self) {
        self.cancel.store(true, Ordering::Release);
    }
    pub fn stopped(&self) -> bool {
        self.port.is_none() || *self.status.lock().unwrap() == "stopped"
    }
}
impl Drop for Share {
    fn drop(&mut self) {
        self.stop();
    }
}
