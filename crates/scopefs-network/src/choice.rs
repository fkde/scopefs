use std::collections::BTreeMap;
use std::fs::OpenOptions;
use std::io::{self, ErrorKind, Read};
use std::net::Ipv4Addr;
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
use std::path::Path;

use serde::{Deserialize, Serialize};

pub type Sessions = BTreeMap<String, String>;

#[derive(Debug, Deserialize, Serialize, PartialEq, Eq, Clone)]
pub(crate) struct Choice {
    pub interface: String,
    pub address: Ipv4Addr,
    pub prefix: u8,
    pub sessions: Sessions,
}

impl Choice {
    pub fn read(path: &Path) -> io::Result<Option<Self>> {
        // Check the opened file, not a path that might already have been replaced.
        let file = match OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
            .open(path)
        {
            Ok(f) => f,
            Err(e) if e.kind() == ErrorKind::NotFound => return Ok(None),
            Err(e) => return Err(e),
        };
        let invalid = || io::Error::new(ErrorKind::InvalidData, "Ungültige Netzwerkauswahl");
        let meta = file.metadata()?;
        if !meta.is_file()
            || meta.uid() != unsafe { libc::getuid() }
            || meta.mode() & 0o077 != 0
            || meta.len() > 65536
        {
            return Err(invalid());
        }
        let mut data = Vec::new();
        file.take(65537).read_to_end(&mut data)?;
        if data.len() > 65536 {
            return Err(invalid());
        }
        let choice: Self = serde_json::from_slice(&data)?;
        let min = match choice.address.octets() {
            [10, ..] => 8,
            [172, 16..=31, ..] => 12,
            [192, 168, ..] => 16,
            _ => return Err(invalid()),
        };
        let valid =
            |id: &str| id.len() == 32 && id.bytes().all(|c| matches!(c, b'0'..=b'9' | b'a'..=b'f'));
        if !(min..=30).contains(&choice.prefix)
            || choice.interface.is_empty()
            || choice.interface.len() >= libc::IFNAMSIZ
            || choice.interface.chars().any(|c| c.is_control() || c == '/')
            || choice.sessions.is_empty()
            || !choice.sessions.iter().all(|(k, v)| valid(k) && valid(v))
        {
            return Err(invalid());
        }
        Ok(Some(choice))
    }

    pub fn contains(&self, ip: Ipv4Addr) -> bool {
        let mask = u32::MAX << (32 - self.prefix);
        (self.address.to_bits() & mask) == (ip.to_bits() & mask)
    }

    pub fn connected(&self) -> io::Result<bool> {
        Ok(if_addrs::get_if_addrs()?.iter().any(|nic| {
            nic.is_oper_up()
                && nic.name == self.interface
                && matches!(&nic.addr, if_addrs::IfAddr::V4(v4)
                    if v4.ip == self.address && v4.prefixlen == self.prefix)
        }))
    }

    // Existing connections may survive additions, never a changed identity,
    // removed session, or extension beyond the exact consent on this network.
    pub fn permits(&self, active: &Self, target: &Sessions) -> bool {
        self.interface == active.interface
            && self.address == active.address
            && self.prefix == active.prefix
            && !target.is_empty()
            && active
                .sessions
                .iter()
                .all(|(k, v)| target.get(k) == Some(v))
            && target.iter().all(|(k, v)| self.sessions.get(k) == Some(v))
    }
}
