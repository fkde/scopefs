//! Loopback and opt-in private LAN listeners for the shared SMB server.
//! Samba handles authentication and encryption. This proxy only relays bytes.
mod choice;
mod discovery;
mod proxy;

use std::fs;
use std::future::pending;
use std::io;
use std::net::{Ipv4Addr, SocketAddr};
use std::path::{Path, PathBuf};
use std::thread;
use std::time::{Duration, Instant};

use choice::Choice;
pub use choice::Sessions;
use discovery::Discovery;
use proxy::{Proxy, CLIENTS, PER_DEVICE, SMB_PORT};
use serde::Deserialize;
use serde_json::{json, Value};
use tokio::net::{TcpListener, TcpStream};
use tokio::sync::mpsc;

const LOCAL: Ipv4Addr = Ipv4Addr::LOCALHOST;
const TICK: Duration = Duration::from_millis(700);

struct Stage {
    sessions: Sessions,
    done: std::sync::mpsc::SyncSender<io::Result<()>>,
}

/// The monitor must continue revoking sockets even while the platform waits
/// for Podman to launch, reload or stop the shared server.
pub struct Network {
    sender: Option<mpsc::UnboundedSender<Stage>>,
    monitor: Option<thread::JoinHandle<()>>,
}

impl Network {
    pub fn start(runtime: &Path, port: u16, demo: bool) -> io::Result<Self> {
        let executor = tokio::runtime::Builder::new_current_thread()
            .enable_all()
            .build()?;
        let (sender, receiver) = mpsc::unbounded_channel();
        let mut state = Monitor::new(runtime, port, demo, Host);
        let monitor = thread::Builder::new()
            .name("ScopeFS LAN".into())
            .spawn(move || executor.block_on(state.run(receiver)))?;
        Ok(Self {
            sender: Some(sender),
            monitor: Some(monitor),
        })
    }

    /// Synchronously revoke listeners before the server publishes new shares.
    pub fn prepare(&self, sessions: Sessions) -> io::Result<()> {
        let offline = || io::Error::other("SMB-Netzwerkdienst nicht verfügbar");
        let (done, response) = std::sync::mpsc::sync_channel(1);
        self.sender
            .as_ref()
            .ok_or_else(offline)?
            .send(Stage { sessions, done })
            .map_err(|_| offline())?;
        response
            .recv_timeout(Duration::from_secs(12))
            .map_err(|_| offline())?
    }
}

impl Drop for Network {
    fn drop(&mut self) {
        self.sender.take();
        if let Some(thread) = self.monitor.take() {
            let _ = thread.join();
        }
    }
}

trait Interfaces {
    fn listen(&self, ip: Ipv4Addr) -> io::Result<TcpListener>;
    fn connected(&self, choice: &Choice) -> io::Result<bool>;
    fn announce(&self, choice: &Choice) -> Option<Discovery>;
}

struct Host;

impl Interfaces for Host {
    fn listen(&self, ip: Ipv4Addr) -> io::Result<TcpListener> {
        proxy::listener(ip)
    }
    fn connected(&self, choice: &Choice) -> io::Result<bool> {
        choice.connected()
    }
    fn announce(&self, choice: &Choice) -> Option<Discovery> {
        Discovery::register(choice).ok()
    }
}

struct Remote {
    socket: Proxy,
    active: Choice,
    discovery: Option<Discovery>,
}

struct Monitor<H> {
    host: H,
    runtime: PathBuf,
    port: u16,
    demo: bool,
    target: Sessions,
    local: Option<Proxy>,
    local_blocked: bool,
    remote: Option<Remote>,
    last_report: Option<(Value, Instant)>,
}

#[derive(Deserialize)]
struct Endpoint {
    sessions: Sessions,
}

impl<H: Interfaces> Monitor<H> {
    fn new(runtime: &Path, port: u16, demo: bool, host: H) -> Self {
        Self {
            host,
            runtime: runtime.to_owned(),
            port,
            demo,
            target: Sessions::new(),
            local: None,
            local_blocked: false,
            remote: None,
            last_report: None,
        }
    }

    fn choice(&self) -> io::Result<Option<Choice>> {
        if self.demo {
            // Only the marked isolated guest has a fixed QEMU gateway.
            return Ok((!self.target.is_empty()).then(|| Choice {
                interface: "enp0s2".into(),
                address: Ipv4Addr::new(10, 0, 2, 15),
                prefix: 24,
                sessions: self.target.clone(),
            }));
        }
        Choice::read(&self.runtime.join("lan.json"))
    }

    fn ready(&self) -> bool {
        if self.target.is_empty() {
            return false;
        }
        // Stale or partially initialized shares cannot grant access even
        // if the replacement has the same project names and server port.
        fs::read(self.runtime.join("platform.json"))
            .ok()
            .and_then(|bytes| serde_json::from_slice::<Endpoint>(&bytes).ok())
            .is_some_and(|endpoint| endpoint.sessions == self.target)
    }

    async fn disable(&mut self) {
        if let Some(remote) = self.remote.take() {
            remote.socket.close().await;
        }
    }

    async fn stage(&mut self, sessions: Sessions) -> io::Result<()> {
        self.target = sessions;
        self.local_blocked = false;
        if let Some(remote) = &self.remote {
            let approved = self.choice().ok().flatten().is_some_and(|choice| {
                choice.permits(&remote.active, &self.target)
                    && self.host.connected(&choice).unwrap_or(false)
            });
            if !approved {
                self.disable().await;
            }
        }
        if self.target.is_empty() {
            if let Some(local) = self.local.take() {
                local.close().await;
            }
        } else if self.local.is_none() {
            match self.host.listen(LOCAL) {
                Ok(listener) => self.local = Some(Proxy::new(listener)),
                Err(error) => {
                    self.local_blocked = true;
                    return Err(error);
                }
            }
        }
        Ok(())
    }

    async fn refresh(&mut self) -> io::Result<Value> {
        if self.local_blocked {
            return Ok(
                json!({"state":"port_unavailable", "address":LOCAL, "port":SMB_PORT,
                "sessions":self.target}),
            );
        }
        let Some(choice) = self.choice()? else {
            self.disable().await;
            return Ok(json!({"state":"local"}));
        };
        if !self.host.connected(&choice)? {
            self.disable().await;
            // Do not reuse consent on a later network with the same address.
            if !self.demo && self.choice()?.as_ref() == Some(&choice) {
                fs::remove_file(self.runtime.join("lan.json"))?;
            }
            return Ok(json!({"state":"unavailable"}));
        }
        if self.remote.as_ref().is_some_and(|remote| {
            !choice.permits(&remote.active, &self.target)
                || !self.runtime.join("platform.json").exists()
        }) {
            self.disable().await;
        }
        if choice.sessions != self.target || !self.ready() {
            return Ok(json!({"state":"waiting"}));
        }
        let mut report = serde_json::to_value(&choice)?;
        report["port"] = json!(SMB_PORT);
        let remote = if let Some(remote) = &mut self.remote {
            remote.active = choice;
            remote
        } else {
            let Ok(listener) = self.host.listen(choice.address) else {
                report["state"] = json!("port_unavailable");
                return Ok(report);
            };
            let discovery = if self.demo {
                None
            } else {
                self.host.announce(&choice)
            };
            self.remote.insert(Remote {
                socket: Proxy::new(listener),
                active: choice,
                discovery,
            })
        };
        if remote.discovery.as_ref().is_some_and(Discovery::failed) {
            remote.discovery = None;
        }
        report["name"] = json!(if remote.discovery.is_some() {
            "ScopeFS"
        } else {
            ""
        });
        report["state"] = json!("active");
        Ok(report)
    }

    fn report(&mut self, state: Value) -> io::Result<()> {
        if self.last_report.as_ref().is_some_and(|(previous, when)| {
            previous == &state && when.elapsed() < Duration::from_secs(2)
        }) {
            return Ok(());
        }
        let mut tmp = tempfile::NamedTempFile::new_in(&self.runtime)?;
        serde_json::to_writer(&mut tmp, &state)?;
        tmp.persist(self.runtime.join("lan-state.json"))
            .map_err(|e| e.error)?;
        self.last_report = Some((state, Instant::now()));
        Ok(())
    }

    async fn tick(&mut self) -> Duration {
        let state = match self.refresh().await {
            Ok(state) => state,
            Err(_) => {
                self.disable().await;
                json!({"state":"error"})
            }
        };
        let blocked = state["state"] == "port_unavailable";
        if self.report(state).is_err() {
            self.disable().await;
        }
        if blocked {
            Duration::from_secs(2)
        } else {
            TICK
        }
    }

    fn accept(&mut self, local: bool, client: TcpStream, peer: SocketAddr) -> io::Result<()> {
        let SocketAddr::V4(peer) = peer else {
            return Ok(());
        };
        let ip = *peer.ip();
        if local {
            if ip == LOCAL && self.ready() {
                if let Some(server) = self.local.as_mut() {
                    server.reap();
                    if !server.full(ip, CLIENTS) {
                        server.forward(client, ip, self.port)?;
                    }
                }
            }
            return Ok(());
        }
        let Some(remote) = &self.remote else {
            return Ok(());
        };
        if (self.demo && ip != Ipv4Addr::new(10, 0, 2, 2))
            || !remote.active.contains(ip)
            || remote.active.sessions != self.target
            || !self.ready()
            || self.choice()?.as_ref() != Some(&remote.active)
            || !self.host.connected(&remote.active)?
        {
            return Ok(());
        }
        if let Some(Remote { socket, .. }) = &mut self.remote {
            socket.reap();
            if !socket.full(ip, if self.demo { CLIENTS } else { PER_DEVICE }) {
                socket.forward(client, ip, self.port)?;
            }
        }
        Ok(())
    }

    async fn run(&mut self, mut commands: mpsc::UnboundedReceiver<Stage>) {
        let mut delay = Duration::ZERO;
        loop {
            let next = tokio::time::sleep(delay);
            tokio::pin!(next);
            loop {
                let (local, result) = tokio::select! {
                    command = commands.recv() => {
                        let Some(cmd) = command else {
                            self.stage(Sessions::new()).await.ok();
                            let _ = fs::remove_file(self.runtime.join("lan-state.json"));
                            return;
                        };
                        let result = self.stage(cmd.sessions).await;
                        let _ = cmd.done.send(result);
                        break;
                    }
                    _ = &mut next => break,
                    result = accept(self.local.as_ref()) => (true, result),
                    result = accept(self.remote.as_ref().map(|r| &r.socket)) => (false, result),
                };
                match result {
                    Ok((socket, peer)) => {
                        let _ = self.accept(local, socket, peer);
                    }
                    Err(_) => tokio::time::sleep(Duration::from_millis(50)).await,
                }
            }
            delay = self.tick().await;
        }
    }
}

async fn accept(server: Option<&Proxy>) -> io::Result<(TcpStream, SocketAddr)> {
    match server {
        Some(proxy) => proxy.listener.accept().await,
        None => pending().await,
    }
}

#[cfg(test)]
mod tests;
