use std::collections::HashMap;
use std::io::{self, IoSliceMut};
use std::net::{Ipv4Addr, SocketAddr};
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd, RawFd};
use std::os::unix::net::UnixStream;
use std::process::{Command, Stdio};
use std::time::Duration;

use nix::sys::socket::{recvmsg, ControlMessageOwned, MsgFlags};
use socket2::{SockRef, Socket, TcpKeepalive, Type};
use tokio::io::BufReader;
use tokio::net::{TcpListener, TcpStream};
use tokio::task::{Id, JoinSet};
use tokio::time::timeout;

pub(crate) const SMB_PORT: u16 = 445;
pub(crate) const CLIENTS: usize = 64;
pub(crate) const PER_DEVICE: usize = 16;

pub(crate) fn listener(address: Ipv4Addr) -> io::Result<TcpListener> {
    // The tiny helper alone can bind privileged ports. Never grant that
    // capability to the proxy, the container runtime, or a user service.
    let (parent, child) = UnixStream::pair()?;
    let status = Command::new("/usr/bin/timeout")
        .args(["--kill-after=1", "5", "/usr/lib/scopefs/bind445"])
        .arg(address.to_string())
        .stdin(Stdio::null())
        .stdout(OwnedFd::from(child))
        .status()?;
    if !status.success() {
        return Err(io::Error::other("TCP 445 ist belegt oder nicht verfügbar"));
    }
    let socket = receive(&parent, address, SMB_PORT)?;
    socket.set_nonblocking(true)?;
    TcpListener::from_std(socket.into())
}

pub(super) fn receive(channel: &UnixStream, address: Ipv4Addr, port: u16) -> io::Result<Socket> {
    let bad = || io::Error::other("Unerwarteter TCP-Listener für ScopeFS");
    let mut marker = [0u8];
    let mut data = [IoSliceMut::new(&mut marker)];
    // Linux permits up to SCM_MAX_FD descriptors. Always close surplus FDs.
    let mut control = nix::cmsg_space!([RawFd; 253]);
    let msg = recvmsg::<()>(
        channel.as_raw_fd(),
        &mut data,
        Some(&mut control),
        MsgFlags::MSG_CMSG_CLOEXEC | MsgFlags::MSG_DONTWAIT,
    )?;
    let mut descriptors = Vec::new();
    for message in msg.cmsgs()? {
        if let ControlMessageOwned::ScmRights(fds) = message {
            for fd in fds {
                // SAFETY: SCM_RIGHTS delivered a new descriptor owned by us.
                descriptors.push(unsafe { OwnedFd::from_raw_fd(fd) });
            }
        }
    }
    if msg.bytes != 1 || marker != [b'S'] || descriptors.len() != 1 {
        return Err(bad());
    }
    let socket = Socket::from(descriptors.pop().ok_or_else(bad)?);
    if socket.r#type()? != Type::STREAM
        || !socket.is_listener()?
        || socket.local_addr()?.as_socket() != Some(SocketAddr::from((address, port)))
    {
        return Err(bad());
    }
    Ok(socket)
}

pub(super) fn keep_alive(client: &TcpStream) -> io::Result<()> {
    // Samba only sees the proxy. Reclaim a disconnected device's slot even
    // when it vanished with neither a FIN nor a pending transfer.
    SockRef::from(client).set_tcp_keepalive(
        &TcpKeepalive::new()
            .with_time(Duration::from_secs(60))
            .with_interval(Duration::from_secs(15))
            .with_retries(4),
    )
}

async fn relay(mut client: TcpStream, port: u16) -> io::Result<()> {
    let mut upstream = timeout(
        Duration::from_secs(3),
        TcpStream::connect((Ipv4Addr::LOCALHOST, port)),
    )
    .await??;
    // End both halves on either EOF, error or cancellation. In particular
    // never wait for a stalled reader to drain a revoked file transfer.
    let (input, mut output) = client.split();
    let (reply, mut request) = upstream.split();
    let mut input = BufReader::with_capacity(65536, input);
    let mut reply = BufReader::with_capacity(65536, reply);
    tokio::select! {
        result = tokio::io::copy_buf(&mut input, &mut request) => result?,
        result = tokio::io::copy_buf(&mut reply, &mut output) => result?,
    };
    Ok(())
}

pub(super) struct Proxy {
    pub listener: TcpListener,
    tasks: JoinSet<()>,
    peers: HashMap<Id, Ipv4Addr>,
}

impl Proxy {
    pub fn new(listener: TcpListener) -> Self {
        Self {
            listener,
            tasks: JoinSet::new(),
            peers: HashMap::new(),
        }
    }

    pub fn reap(&mut self) {
        while let Some(done) = self.tasks.try_join_next_with_id() {
            let id = match done {
                Ok((id, ())) => id,
                Err(error) => error.id(),
            };
            self.peers.remove(&id);
        }
    }

    pub fn full(&self, ip: Ipv4Addr, limit: usize) -> bool {
        self.peers.len() >= CLIENTS
            || self.peers.values().filter(|peer| **peer == ip).count() >= limit
    }

    pub fn forward(&mut self, stream: TcpStream, ip: Ipv4Addr, port: u16) -> io::Result<()> {
        keep_alive(&stream)?;
        let task = self.tasks.spawn(async move {
            let _ = relay(stream, port).await;
        });
        self.peers.insert(task.id(), ip);
        Ok(())
    }

    pub async fn close(mut self) {
        drop(self.listener);
        self.tasks.shutdown().await;
    }

    #[cfg(test)]
    pub fn count(&mut self) -> usize {
        self.reap();
        self.peers.len()
    }
}
