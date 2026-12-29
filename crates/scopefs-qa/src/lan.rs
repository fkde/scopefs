//! Three stages in a disposable guest. Only the peer runs inside the
//! network namespace. The control socket is shared by the same test account.
use super::*;
use mdns_sd::{IfKind, ServiceDaemon, ServiceEvent};
use nix::sys::socket::{recvmsg, ControlMessageOwned, MsgFlags};
use socket2::{Domain, Socket, Type};
use std::io::IoSliceMut;
use std::net::{Ipv4Addr, SocketAddr, TcpListener, TcpStream};
use std::os::fd::{FromRawFd, OwnedFd, RawFd};

const SERVER: Ipv4Addr = Ipv4Addr::new(192, 168, 77, 1);
const PEER: Ipv4Addr = Ipv4Addr::new(192, 168, 77, 2);
const PREFIX: &str = "scopefs-test-lan-";

fn choice() -> PathBuf {
    runtime().join("lan.json")
}
fn selection() -> Value {
    json!({"interface":"testlan","address":SERVER,"prefix":24,"sessions":read_json(smb::status())["sessions"]})
}
fn report() -> Value {
    smb::read_status(&runtime().join("lan-state.json")).unwrap_or(json!({}))
}
fn mount(root: &Path, name: &str, previous: Value) -> Value {
    let source = root.join(name);
    fs::create_dir(&source).unwrap();
    fs::write(source.join("project.txt"), name).unwrap();
    fs::write(source.join(".env"), "hidden").unwrap();
    let item = call!("profile.save","profile":profile(name,&source),"with_access":true);
    assert_eq!(item["configured"], true);
    one(&call!("share.start","projects":[{"profile_id":item["id"],"expected_revision":1}],"extend_network":previous)).clone()
}
fn project_root(p: &Value, name: &str) -> PathBuf {
    assert_eq!(p["profile"]["name"], name);
    let source = Path::new(strval(&p["profile"]["source"]));
    let root = source.parent().unwrap();
    assert_eq!(source.file_name().unwrap(), name);
    assert_eq!(root.parent().unwrap(), home());
    assert!(root
        .file_name()
        .unwrap()
        .to_str()
        .unwrap()
        .starts_with(PREFIX));
    root.to_owned()
}
fn hold_port(host: Ipv4Addr) -> TcpListener {
    let (parent, child) = UnixStream::pair().unwrap();
    success(
        timed(10, "/usr/lib/scopefs/bind445")
            .arg(host.to_string())
            .stdout(OwnedFd::from(child)),
    );
    let mut buffer = [0; 1];
    let mut data = [IoSliceMut::new(&mut buffer)];
    let mut control = nix::cmsg_space!([RawFd; 1]);
    let msg = recvmsg::<()>(
        parent.as_raw_fd(),
        &mut data,
        Some(&mut control),
        MsgFlags::MSG_CMSG_CLOEXEC,
    )
    .unwrap();
    let mut messages = msg.cmsgs().unwrap();
    let Some(ControlMessageOwned::ScmRights(fds)) = messages.next() else {
        panic!("missing listener")
    };
    assert_eq!(fds.len(), 1);
    assert!(messages.next().is_none());
    // SAFETY: SCM_RIGHTS delivered a new, owned descriptor to this process.
    let socket = unsafe { TcpListener::from_raw_fd(fds[0]) };
    assert_eq!(socket.local_addr().unwrap(), (host, 445).into());
    socket
}
fn listen_test(port: u16, timeout: u64) -> io::Result<TcpStream> {
    TcpStream::connect_timeout(&(SERVER, port).into(), seconds(timeout))
}

fn read_alpha() {
    let key = call!("profile.get","name":"Alpha")["id"].clone();
    let access = call!("share.credentials","profile_id":key);
    assert_eq!(
        read_json(smb::status())["projects"][strval(&key)],
        access["user"]
    );
    let (ok, out) = smb::request(
        &access,
        &[
            &format!("//{SERVER}/Alpha"),
            "-c",
            "ls; get project.txt /tmp/read",
        ],
    );
    assert!(
        ok && out.contains("project.txt") && !out.contains(".env"),
        "{out}"
    );
}

fn start() {
    assert!(
        !choice().exists()
            && list(&call!("session.list")).is_empty()
            && list(&call!("profile.list")).is_empty()
    );
    until(90, || !smb::status().exists());
    assert_ne!(unsafe { libc::if_nametoindex(c"testlan".as_ptr()) }, 0);
    assert!(listen_test(445, 5).is_err());
    let root = Builder::new()
        .prefix(PREFIX)
        .tempdir_in(home())
        .unwrap()
        .keep();
    {
        let _blocker = hold_port(Ipv4Addr::LOCALHOST);
        mount(&root, "Alpha", Value::Null);
        until(180, || report()["state"] == "port_unavailable");
        assert_eq!(report()["address"], "127.0.0.1");
        assert!(!smb::status().exists());
    }
    until(180, || {
        smb::read_status(&smb::status()).is_some_and(|s| field_count(&s["projects"]) == 1)
    });
    assert_eq!(report()["state"], "local");
    println!("Local port conflict reported, no alternate URL, automatic retry succeeded");
    assert!(listen_test(445, 5).is_err());
    {
        let _blocker = hold_port(SERVER);
        let current = selection();
        call!("network.set","network":current,"sessions":current["sessions"]);
        until(20, || report()["state"] == "port_unavailable");
        assert_eq!(report()["port"], 445);
        assert_eq!(report()["sessions"], selection()["sessions"]);
        TcpStream::connect_timeout(&(Ipv4Addr::LOCALHOST, 445).into(), seconds(5)).unwrap();
    }
    until(90, || report()["state"] == "active");
    assert_eq!(report()["name"], "ScopeFS");
    assert_eq!(report()["port"], 445);
    println!("LAN port conflict reported, local access retained, retry on 445 succeeded");
    read_alpha();
    println!("Encrypted read using the LAN IP on the Linux server itself OK");
    println!("Local only by default, first volume online, ScopeFS announced");
}

fn resolve() {
    let mdns = ServiceDaemon::new().unwrap();
    mdns.disable_interface(IfKind::All).unwrap();
    mdns.enable_interface(IfKind::Addr(PEER.into())).unwrap();
    let events = mdns.browse("_smb._tcp.local.").unwrap();
    let end = Instant::now() + seconds(15);
    loop {
        let event = events
            .recv_timeout(end.saturating_duration_since(Instant::now()))
            .unwrap();
        if let ServiceEvent::ServiceResolved(info) = event {
            if info.get_fullname() != "ScopeFS._smb._tcp.local." {
                continue;
            }
            assert_eq!(info.get_hostname(), "scopefs.local.");
            assert_eq!(info.get_port(), 445);
            assert_eq!(info.get_addresses().len(), 1);
            assert!(info.get_addresses_v4().contains(&SERVER));
            break;
        }
    }
    mdns.shutdown().unwrap();
}
fn still_open(stream: &mut TcpStream) {
    stream
        .set_read_timeout(Some(Duration::from_millis(600)))
        .unwrap();
    assert!(matches!(
        stream.read(&mut [0]).unwrap_err().kind(),
        io::ErrorKind::TimedOut | io::ErrorKind::WouldBlock
    ));
}
fn disable() {
    call!("network.set","network":null,"sessions":selection()["sessions"]);
}

fn client() {
    assert_ne!(unsafe { libc::if_nametoindex(c"peer".as_ptr()) }, 0);
    resolve();
    println!("Independent peer resolved ScopeFS via mDNS at 192.168.77.1:445");
    for port in [1445, 24449] {
        assert!(listen_test(port, 3).is_err());
    }
    {
        let socket = Socket::new(Domain::IPV4, Type::STREAM, None).unwrap();
        socket
            .bind(&SocketAddr::from(([192, 168, 78, 2], 0)).into())
            .unwrap();
        socket
            .connect_timeout(&SocketAddr::from((SERVER, 445)).into(), seconds(6))
            .unwrap();
        socket.set_read_timeout(Some(seconds(6))).unwrap();
        assert_eq!(TcpStream::from(socket).read(&mut [0]).unwrap(), 0);
    }
    println!("Client outside the selected subnet disconnected");
    // Match GUI ordering. Keep the first connection open through mount and reload.
    {
        let mut held = listen_test(445, 10).unwrap();
        let mut old = selection();
        let alpha = call!("profile.get","name":"Alpha");
        let added = mount(&project_root(&alpha, "Alpha"), "Gamma", old.clone());
        old["sessions"][strval(&added["profile_id"])] = added["session_id"].clone();
        until(90, || report()["sessions"] == old["sessions"]);
        assert_eq!(selection(), old);
        still_open(&mut held);
    }
    println!("Existing TCP connection retained while adding the second volume");
    let owner = call!("share.credentials","profile_id":"");
    let (ok, out) = smb::request(
        &owner,
        &[
            &format!("//{SERVER}/Volumes"),
            "-c",
            "ls; get Alpha/project.txt /tmp/read; get Gamma/project.txt /tmp/added",
        ],
    );
    assert!(
        ok && out.contains("Alpha") && out.contains("Gamma"),
        "{out}"
    );
    read_alpha();
    let access = call!("share.credentials","profile_id":call!("profile.get","name":"Alpha")["id"]);
    let (ok, out) = smb::request(&access, &[&format!("//{SERVER}/Gamma"), "-c", "ls"]);
    assert!(!ok && out.contains("ACCESS_DENIED"), "{out}");
    println!("Encrypted LAN overview, volume-specific read and account separation OK");
    assert_eq!(read_json(choice()), selection());
    {
        let mut held = listen_test(445, 10).unwrap();
        assert_eq!(held.local_addr().unwrap().ip(), PEER);
        still_open(&mut held);
        held.set_read_timeout(Some(seconds(10))).unwrap();
        disable();
        assert_eq!(held.read(&mut [0]).unwrap(), 0);
    }
    until(90, || report()["state"] == "local");
    assert!(listen_test(445, 5).is_err());
    assert_eq!(list(&call!("session.list")).len(), 2);
    println!("LAN off closes existing and new connections, local sessions retained");
}

fn stop() {
    if choice().exists() {
        assert_eq!(read_json(choice()), selection());
        disable();
    }
    let rows = call!("profile.list");
    assert_eq!(list(&rows).len(), 2);
    for row in list(&rows) {
        let name = strval(&row["name"]);
        assert!(matches!(name, "Alpha" | "Gamma"));
        project_root(&call!("profile.get","profile_id":row["id"]), name);
    }
    let count = list(&call!("session.list")).len();
    assert_eq!(count, 2);
    let stop_shares = || {
        json_ctl(&["revoke-shares", "--json"])["revoked"]
            .as_u64()
            .unwrap()
    };
    assert_eq!(stop_shares(), count as u64);
    until(90, || list(&call!("session.list")).is_empty());
    assert_eq!(stop_shares(), 0);
    println!("Desktop shortcut command stopped both shares, repeated call OK");
    for row in list(&rows) {
        call!("profile.delete","profile_id":row["id"],"expected_revision":1);
    }
    println!("LAN test sessions stopped");
}

pub fn exercise(stage: &str) {
    assert!(flag("SCOPEFS_TEST_LAN"));
    match stage {
        "start" => start(),
        "client" => client(),
        "stop" => stop(),
        _ => panic!("Unknown LAN stage"),
    }
}
