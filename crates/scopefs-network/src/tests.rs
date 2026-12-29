use super::*;
use std::cell::{Cell, RefCell};
use std::io::IoSlice;
use std::os::fd::AsRawFd;
use std::os::unix::fs::{symlink, PermissionsExt};
use std::os::unix::net::UnixStream;
use std::time::Duration;

use nix::sys::socket::{sendmsg, ControlMessage, MsgFlags};
use socket2::{Domain, Protocol, Socket, Type};
use tempfile::tempdir;
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpSocket;
use tokio::time::{sleep, timeout};

const TIMEOUT: Duration = Duration::from_secs(3);

fn sessions() -> Sessions {
    Sessions::from([("a".repeat(32), "b".repeat(32))])
}

fn private() -> Choice {
    Choice {
        interface: "testlan".into(),
        address: Ipv4Addr::new(192, 168, 77, 1),
        prefix: 24,
        sessions: sessions(),
    }
}

fn save(runtime: &Path, choice: &impl serde::Serialize) {
    let path = runtime.join("lan.json");
    fs::write(&path, serde_json::to_vec(choice).unwrap()).unwrap();
    fs::set_permissions(path, fs::Permissions::from_mode(0o600)).unwrap();
}

fn endpoint(runtime: &Path, value: &impl serde::Serialize) {
    fs::write(
        runtime.join("platform.json"),
        json!({"sessions":value}).to_string(),
    )
    .unwrap();
}

#[test]
fn private_session_file() {
    let tmp = tempdir().unwrap();
    let path = tmp.path().join("lan.json");
    assert_eq!(Choice::read(&path).unwrap(), None);
    save(tmp.path(), &private());
    let selected = Choice::read(&path).unwrap().unwrap();
    assert_eq!(selected, private());
    assert_eq!(selected.sessions, sessions());
    assert!(selected.contains(Ipv4Addr::new(192, 168, 77, 0)));
    assert!(selected.contains(Ipv4Addr::new(192, 168, 77, 255)));
    assert!(!selected.contains(Ipv4Addr::new(192, 168, 78, 1)));
    fs::set_permissions(&path, fs::Permissions::from_mode(0o644)).unwrap();
    assert!(Choice::read(&path).is_err());
    fs::set_permissions(&path, fs::Permissions::from_mode(0o600)).unwrap();
    let link = path.with_extension("link");
    symlink(&path, &link).unwrap();
    assert!(Choice::read(&link).is_err());
    fs::write(&path, format!("{}{}", json!(private()), " ".repeat(65536))).unwrap();
    assert!(Choice::read(&path).is_err());
}

#[test]
fn no_stale_or_partial_shares() {
    let tmp = tempdir().unwrap();
    let path = tmp.path().join("lan.json");
    let mut m = Monitor::new(tmp.path(), 1445, false, Host);
    let mut invalid = json!(private());
    for bad in [
        Value::Null,
        json!({}),
        json!({"a":"b"}),
        json!({"a".repeat(32):null}),
        json!({"a".repeat(32):"B".repeat(32)}),
    ] {
        invalid["sessions"] = bad;
        save(tmp.path(), &invalid);
        assert!(Choice::read(&path).is_err());
    }
    save(tmp.path(), &private());
    m.target = m.choice().unwrap().unwrap().sessions;
    for wrong in [
        Value::Null,
        json!({}),
        json!({"a".repeat(32):"c".repeat(32)}),
        json!({"a".repeat(32):"b".repeat(32),"d".repeat(32):"e".repeat(32)}),
    ] {
        endpoint(tmp.path(), &wrong);
        assert!(!m.ready());
    }
    endpoint(tmp.path(), &m.target);
    assert!(m.ready());
    m.target.clear();
    assert!(!m.ready());
}

#[test]
fn private_subnets_only() {
    let tmp = tempdir().unwrap();
    let path = tmp.path().join("lan.json");
    for (addr, prefix) in [
        ("192.168.1.1", json!(15)),
        ("172.16.0.1", json!(11)),
        ("10.0.0.1", json!(7)),
        ("0.0.0.0", json!(0)),
        ("127.0.0.1", json!(24)),
        ("192.0.2.1", json!(24)),
        ("192.168.1.1", json!(true)),
        ("192.168.1.1", json!(32)),
        ("::1", json!(24)),
    ] {
        save(
            tmp.path(),
            &json!({"interface":"testlan","prefix":prefix,"address":addr,"sessions":sessions()}),
        );
        assert!(Choice::read(&path).is_err(), "{addr}/{prefix}");
    }
    for (addr, prefix) in [
        ("192.168.1.1", 16),
        ("172.31.0.1", 12),
        ("10.0.0.1", 8),
        ("10.1.2.1", 30),
    ] {
        save(
            tmp.path(),
            &json!({"interface":"testlan","prefix":prefix,"address":addr,"sessions":sessions()}),
        );
        assert!(Choice::read(&path).unwrap().is_some());
    }
}

#[test]
fn listener_verifies_socket_from_helper() {
    let server = Socket::new(Domain::IPV4, Type::STREAM, Some(Protocol::TCP)).unwrap();
    server.bind(&SocketAddr::from((LOCAL, 0)).into()).unwrap();
    let local = server.local_addr().unwrap().as_socket().unwrap();
    let receive = |ip, port, marker, count| {
        let (reader, writer) = UnixStream::pair().unwrap();
        let fds = vec![server.as_raw_fd(); count];
        sendmsg::<()>(
            writer.as_raw_fd(),
            &[IoSlice::new(&[marker])],
            &[ControlMessage::ScmRights(&fds)],
            MsgFlags::empty(),
            None,
        )
        .unwrap();
        proxy::receive(&reader, ip, port)
    };
    assert_eq!(SMB_PORT, 445);
    assert!(receive(LOCAL, SMB_PORT, b'S', 1).is_err());
    assert!(receive(LOCAL, local.port(), b'S', 1).is_err());
    server.listen(1).unwrap();
    assert!(receive(private().address, local.port(), b'S', 1).is_err());
    assert!(receive(LOCAL, SMB_PORT, b'S', 1).is_err());
    assert!(receive(LOCAL, local.port(), b'X', 1).is_err());
    assert!(receive(LOCAL, local.port(), b'S', 2).is_err());
    let socket = receive(LOCAL, local.port(), b'S', 1).unwrap();
    assert_eq!(socket.local_addr().unwrap().as_socket(), Some(local));
}

#[derive(Default)]
struct Fake {
    offline: Cell<bool>,
    busy: Cell<bool>,
    bound: RefCell<Vec<Ipv4Addr>>,
    announcements: Cell<usize>,
}
impl Interfaces for Fake {
    fn listen(&self, ip: Ipv4Addr) -> io::Result<TcpListener> {
        self.bound.borrow_mut().push(ip);
        if self.busy.replace(false) {
            return Err(io::Error::from(io::ErrorKind::AddrInUse));
        }
        let sock = std::net::TcpListener::bind((LOCAL, 0))?;
        sock.set_nonblocking(true)?;
        TcpListener::from_std(sock)
    }
    fn connected(&self, _: &Choice) -> io::Result<bool> {
        Ok(!self.offline.get())
    }
    fn announce(&self, _: &Choice) -> Option<Discovery> {
        self.announcements.set(self.announcements.get() + 1);
        // Discovery is optional. The selected IP must remain usable without it.
        None
    }
}

impl Monitor<Fake> {
    async fn reported(&mut self) -> Value {
        self.tick().await;
        serde_json::from_slice(&fs::read(self.runtime.join("lan-state.json")).unwrap()).unwrap()
    }
    fn proxy(&mut self, local: bool) -> &mut Proxy {
        if local {
            self.local.as_mut().unwrap()
        } else {
            &mut self.remote.as_mut().unwrap().socket
        }
    }
}

#[tokio::test]
async fn port_busy_then_available() {
    let tmp = tempdir().unwrap();
    endpoint(tmp.path(), &sessions());
    let mut m = Monitor::new(tmp.path(), 1445, true, Fake::default());
    m.host.busy.set(true);
    assert!(m.stage(sessions()).await.is_err());
    let first = m.reported().await;
    m.stage(sessions()).await.unwrap();
    let local = m.proxy(true).listener.local_addr().unwrap();
    m.host.busy.set(true);
    let second = m.reported().await;
    let third = m.reported().await;
    for (report, state, address) in [
        (first, "port_unavailable", "127.0.0.1"),
        (second, "port_unavailable", "10.0.2.15"),
        (third, "active", "10.0.2.15"),
    ] {
        assert_eq!(report["state"], state);
        assert_eq!(report["address"], address);
        assert_eq!(report["port"], 445);
        assert_eq!(report["sessions"], json!(sessions()));
    }
    assert_eq!(m.host.announcements.get(), 0);
    let remote = m.proxy(false).listener.local_addr().unwrap();
    m.stage(Sessions::new()).await.unwrap();
    assert!(m.remote.is_none() && m.local.is_none());
    assert!(TcpStream::connect(local).await.is_err());
    assert!(TcpStream::connect(remote).await.is_err());
}

#[tokio::test]
async fn session_extension() {
    let tmp = tempdir().unwrap();
    let mut choice = private();
    save(tmp.path(), &choice);
    endpoint(tmp.path(), &sessions());
    let mut m = Monitor::new(tmp.path(), 1445, false, Fake::default());
    m.stage(sessions()).await.unwrap();
    assert_eq!(m.reported().await["state"], "active");
    let original = m.proxy(false).listener.local_addr().unwrap();
    choice.sessions.insert("c".repeat(32), "d".repeat(32));
    save(tmp.path(), &choice);
    m.stage(choice.sessions.clone()).await.unwrap();
    assert_eq!(m.reported().await["state"], "waiting");
    let active = &m.remote.as_ref().unwrap().active;
    let wrong = Choice {
        interface: "eth1".into(),
        ..choice.clone()
    };
    assert!(!wrong.permits(active, &m.target));
    assert!(!private().permits(active, &m.target));
    endpoint(tmp.path(), &choice.sessions);
    assert_eq!(m.reported().await["state"], "active");
    assert_eq!(m.proxy(false).listener.local_addr().unwrap(), original);
    m.stage(Sessions::from([("a".repeat(32), "e".repeat(32))]))
        .await
        .unwrap();
    assert!(m.remote.is_none());
    assert!(TcpStream::connect(original).await.is_err());
}

#[tokio::test]
async fn only_while_active_and_connected() {
    let tmp = tempdir().unwrap();
    save(tmp.path(), &private());
    let mut m = Monitor::new(tmp.path(), 1445, false, Fake::default());
    m.stage(sessions()).await.unwrap();
    assert_eq!(m.reported().await["state"], "waiting");
    endpoint(tmp.path(), &sessions());
    let report = m.reported().await;
    assert_eq!(report["state"], "active");
    assert_eq!(report["name"], "");
    assert_eq!(m.host.announcements.get(), 1);
    let remote = m.proxy(false).listener.local_addr().unwrap();
    m.host.offline.set(true);
    assert_eq!(m.reported().await["state"], "unavailable");
    assert!(!tmp.path().join("lan.json").exists());
    assert_eq!(*m.host.bound.borrow(), [LOCAL, private().address]);
    assert!(m.remote.is_none());
    assert!(TcpStream::connect(remote).await.is_err());
    assert!(m.local.is_some());
    m.host.offline.set(false);
    assert_eq!(m.reported().await["state"], "local");
    assert!(m.remote.is_none());
}

async fn backend() -> u16 {
    let upstream = TcpListener::bind((LOCAL, 0)).await.unwrap();
    let port = upstream.local_addr().unwrap().port();
    tokio::spawn(async move {
        while let Ok((mut client, _)) = upstream.accept().await {
            tokio::spawn(async move {
                if client.write_all(b"S").await.is_err() {
                    return;
                }
                let mut byte = [0];
                if client.read(&mut byte).await.ok() == Some(1) && byte[0] == b'!' {
                    let _ = client.write_all(&vec![0; 32 << 20]).await;
                }
                let _ = client.read(&mut byte).await;
            });
        }
    });
    port
}

async fn answer(m: &mut Monitor<Fake>, local: bool, device: u8, allowed: bool) -> TcpStream {
    let addr = m.proxy(local).listener.local_addr().unwrap();
    let client = TcpSocket::new_v4().unwrap();
    client.set_recv_buffer_size(1024).unwrap();
    let source = Ipv4Addr::new(127, 0, 0, device);
    client.bind(SocketAddr::from((source, 0))).unwrap();
    let mut client = client.connect(addr).await.unwrap();
    let (server, actual) = m.proxy(local).listener.accept().await.unwrap();
    assert_eq!(actual.ip(), source);
    // Keep distinct loopback devices but map their network to the authorized
    // private test subnet. No root privileges or real LAN devices required.
    let peer = if local {
        actual
    } else {
        let [a, b, c, _] = m.remote.as_ref().unwrap().active.address.octets();
        SocketAddr::from((Ipv4Addr::new(a, b, c, device), actual.port()))
    };
    let inspect = socket2::SockRef::from(&server).try_clone().unwrap();
    m.accept(local, server, peer).unwrap();
    assert_eq!(inspect.keepalive().unwrap(), allowed);
    if allowed {
        assert_eq!(
            inspect.tcp_keepalive_time().unwrap(),
            Duration::from_secs(60)
        );
        assert_eq!(
            inspect.tcp_keepalive_interval().unwrap(),
            Duration::from_secs(15)
        );
        assert_eq!(inspect.tcp_keepalive_retries().unwrap(), 4);
    }
    drop(inspect);
    let mut response = [0];
    let n = timeout(TIMEOUT, client.read(&mut response))
        .await
        .unwrap()
        .unwrap();
    if allowed {
        assert_eq!(n, 1);
        assert_eq!(&response, b"S");
    } else {
        assert_eq!(n, 0);
    }
    client
}

#[tokio::test]
async fn one_device_cannot_take_every_place() {
    let tmp = tempdir().unwrap();
    save(tmp.path(), &private());
    endpoint(tmp.path(), &sessions());
    let mut m = Monitor::new(tmp.path(), backend().await, false, Fake::default());
    m.stage(sessions()).await.unwrap();
    assert_eq!(m.reported().await["state"], "active");
    let mut writers = Vec::new();
    assert_eq!(PER_DEVICE, 16);
    assert_eq!(CLIENTS, 64);
    for _ in 0..PER_DEVICE {
        writers.push(answer(&mut m, false, 1, true).await);
    }
    answer(&mut m, false, 1, false).await;
    writers.push(answer(&mut m, false, 2, true).await);
    drop(writers.remove(0));
    timeout(TIMEOUT, async {
        while m.proxy(false).count() > PER_DEVICE {
            sleep(Duration::from_millis(10)).await;
        }
    })
    .await
    .unwrap();
    writers.push(answer(&mut m, false, 1, true).await);
    m.demo = true;
    answer(&mut m, false, 2, false).await;
    m.demo = false;
    for device in 3..=49 {
        writers.push(answer(&mut m, false, device, true).await);
    }
    assert_eq!(m.proxy(false).count(), CLIENTS);
    answer(&mut m, false, 50, false).await;
    m.disable().await;
    for mut writer in writers {
        let n = timeout(TIMEOUT, writer.read(&mut [0]))
            .await
            .unwrap()
            .unwrap();
        assert_eq!(n, 0);
    }
}

#[tokio::test]
async fn demo_accepts_only_gateway_and_shares_its_quota() {
    let tmp = tempdir().unwrap();
    endpoint(tmp.path(), &sessions());
    let mut m = Monitor::new(tmp.path(), backend().await, true, Fake::default());
    m.stage(sessions()).await.unwrap();
    assert_eq!(m.reported().await["state"], "active");
    answer(&mut m, false, 1, false).await;
    let mut clients = Vec::new();
    for _ in 0..=PER_DEVICE {
        clients.push(answer(&mut m, false, 2, true).await);
    }
    assert_eq!(m.proxy(false).count(), clients.len());
    assert_eq!(m.host.announcements.get(), 0);
    m.stage(Sessions::new()).await.unwrap();
}

#[tokio::test]
async fn revocation_disconnects_open_clients() {
    let port = backend().await;
    for (local, withdraw) in [(true, true), (true, false), (false, false)] {
        for request in [b"?", b"!"] {
            let tmp = tempdir().unwrap();
            save(tmp.path(), &private());
            endpoint(tmp.path(), &sessions());
            let mut m = Monitor::new(tmp.path(), port, false, Fake::default());
            m.stage(sessions()).await.unwrap();
            assert_eq!(m.reported().await["state"], "active");
            let mut client = answer(&mut m, local, 1, true).await;
            let addr = m.proxy(local).listener.local_addr().unwrap();
            client.write_all(request).await.unwrap();
            // The upstream either stays idle or attempts a 32 MiB transfer
            // while this client never drains its tiny receive buffer.
            sleep(Duration::from_millis(200)).await;
            assert_eq!(m.proxy(local).count(), 1);
            timeout(TIMEOUT, async {
                if withdraw {
                    m.stage(Sessions::new()).await.unwrap();
                } else {
                    let (sender, receiver) = mpsc::unbounded_channel();
                    drop(sender);
                    m.run(receiver).await;
                    assert!(!tmp.path().join("lan-state.json").exists());
                }
            })
            .await
            .unwrap();
            assert!(m.local.is_none() && m.remote.is_none());
            assert!(TcpStream::connect(addr).await.is_err());
        }
    }
}

#[tokio::test]
async fn stale_choice_refused_on_accept_and_closes_existing_connections() {
    let tmp = tempdir().unwrap();
    save(tmp.path(), &private());
    endpoint(tmp.path(), &sessions());
    let mut m = Monitor::new(tmp.path(), backend().await, false, Fake::default());
    m.stage(sessions()).await.unwrap();
    assert_eq!(m.reported().await["state"], "active");
    let mut client = answer(&mut m, false, 2, true).await;
    let mut local = answer(&mut m, true, 1, true).await;
    answer(&mut m, true, 2, false).await;
    fs::remove_file(tmp.path().join("lan.json")).unwrap();
    answer(&mut m, false, 3, false).await;
    assert_eq!(m.reported().await["state"], "local");
    assert_eq!(
        timeout(TIMEOUT, client.read(&mut [0]))
            .await
            .unwrap()
            .unwrap(),
        0
    );
    assert!(timeout(Duration::from_millis(100), local.read(&mut [0]))
        .await
        .is_err());
    assert_eq!(m.proxy(true).count(), 1);
    m.stage(Sessions::new()).await.unwrap();
    assert_eq!(
        timeout(TIMEOUT, local.read(&mut [0]))
            .await
            .unwrap()
            .unwrap(),
        0
    );
}

#[test]
fn monitor_lifecycle() {
    let tmp = tempdir().unwrap();
    let net = Network::start(tmp.path(), 1445, false).unwrap();
    net.prepare(Sessions::new()).unwrap();
    drop(net);
    assert!(!tmp.path().join("lan-state.json").exists());
}
