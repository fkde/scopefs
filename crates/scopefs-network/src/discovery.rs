use std::net::IpAddr;
use std::time::Duration;

use mdns_sd::{DaemonEvent, IfKind, IfPredicate, Receiver, ServiceDaemon, ServiceInfo};

use crate::{choice::Choice, proxy::SMB_PORT};

pub(super) struct Discovery {
    daemon: ServiceDaemon,
    events: Receiver<DaemonEvent>,
    fullname: String,
}

impl Discovery {
    pub fn register(choice: &Choice) -> mdns_sd::Result<Self> {
        let ip = IpAddr::V4(choice.address);
        let mut service = ServiceInfo::new(
            "_smb._tcp.local.",
            "ScopeFS",
            "scopefs.local.",
            ip,
            SMB_PORT,
            None,
        )?;
        let name = choice.interface.clone();
        let approved = IfKind::Predicate(IfPredicate::new(move |nic| {
            nic.name == name && nic.ip() == ip
        }));
        service.set_interfaces(vec![approved.clone()]);
        let daemon = ServiceDaemon::new()?;
        let events = match daemon.monitor() {
            Ok(events) => events,
            Err(error) => {
                let _ = daemon.shutdown();
                return Err(error);
            }
        };
        let this = Self {
            daemon,
            events,
            fullname: service.get_fullname().into(),
        };
        this.daemon.disable_interface(IfKind::All)?;
        this.daemon.enable_interface(approved)?;
        this.daemon.register(service)?;
        Ok(this)
    }

    pub fn failed(&self) -> bool {
        // Keep the IP address usable when discovery fails or the fixed
        // service name is already in use. Do not silently adopt a new name.
        self.events.is_disconnected()
            || self
                .events
                .try_iter()
                .any(|e| matches!(e, DaemonEvent::Error(_) | DaemonEvent::NameChange(_)))
    }
}

impl Drop for Discovery {
    fn drop(&mut self) {
        let _ = self.daemon.unregister(&self.fullname);
        if let Ok(done) = self.daemon.shutdown() {
            let _ = done.recv_timeout(Duration::from_secs(1));
        }
    }
}
