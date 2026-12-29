//! Coordinate desktop actions independently of the lifetime of the IPC client.
use super::*;
use std::io::Write;
use std::net::Ipv4Addr;

fn selection(sessions: &[Live]) -> Value {
    Value::Object(
        sessions
            .iter()
            .filter(|s| s.status == "active" && s.share.is_some())
            .map(|s| (s.key.clone(), json!(s.sid)))
            .collect(),
    )
}

fn validate_network(choice: &Value) -> Result<()> {
    let bad = || invalid("Bitte ein privates IPv4-Netz auswählen.");
    let ip: Ipv4Addr = string(choice, "address")?.parse().map_err(|_| bad())?;
    let name = string(choice, "interface")?;
    let prefix = choice["prefix"].as_u64().ok_or_else(bad)?;
    let min = match ip.octets() {
        [10, ..] => 8,
        [172, 16..=31, ..] => 12,
        [192, 168, ..] => 16,
        _ => return Err(bad()),
    };
    if name.is_empty()
        || name.len() >= libc::IFNAMSIZ
        || name.chars().any(|c| c.is_control() || c == '/')
        || !(min..=30).contains(&prefix)
    {
        return Err(bad());
    }
    Ok(())
}

pub fn local(rt: &Path) -> Result<()> {
    match fs::remove_file(rt.join("lan.json")) {
        Err(e) if e.kind() != io::ErrorKind::NotFound => Err(e.into()),
        _ => Ok(()),
    }
}

impl State {
    fn runtime_json(&self, name: &str, fresh: bool) -> Value {
        let path = self.runtime.join(name);
        let Ok(m) = fs::symlink_metadata(&path) else {
            return Value::Null;
        };
        if !m.is_file()
            || m.uid() != unsafe { libc::getuid() }
            || m.mode() & 0o077 != 0
            || m.len() > 524288
            || (fresh
                && m.modified()
                    .ok()
                    .and_then(|t| t.elapsed().ok())
                    .is_none_or(|age| age > Duration::from_secs(7)))
        {
            return Value::Null;
        }
        fs::read(path)
            .ok()
            .and_then(|s| serde_json::from_slice(&s).ok())
            .unwrap_or_default()
    }

    pub fn status(&self, sessions: &[Live], page: Value) -> Value {
        let ids = selection(sessions);
        let demo = Path::new("/etc/scopefs/mac-demo").is_file();
        let mut out = json!({"sessions":page,"demo":demo});
        if demo {
            let path = self.runtime.join("orb-network");
            if fs::symlink_metadata(&path).is_ok_and(|m| m.is_file() && m.len() <= 16) {
                if let Ok(value) = fs::read_to_string(path) {
                    if let Ok(ip) = value.trim().parse::<Ipv4Addr>() {
                        if ip.is_private() {
                            out["external_ip"] = json!(ip.to_string());
                        }
                    }
                }
            }
        }
        if ids == json!({}) {
            return out;
        }
        let endpoint = self.runtime_json("platform.json", true);
        if endpoint["sessions"] == ids {
            out["server"] = endpoint
        }
        let choice = self.runtime_json("lan.json", false);
        if choice["sessions"] == ids {
            out["choice"] = choice
        }
        let network = self.runtime_json("lan-state.json", true);
        if network["sessions"].is_null() || network["sessions"] == ids {
            out["network"] = network
        }
        out
    }

    // Serialized by the session lock. The proxy also checks the actual
    // interface and the complete session map before accepting a connection.
    fn publish(&self, choice: &Value, ids: Value) -> Result<()> {
        if choice.is_null() || ids == json!({}) {
            return local(&self.runtime);
        }
        validate_network(choice)?;
        let value = json!({"address":choice["address"],"prefix":choice["prefix"],
            "interface":choice["interface"],"sessions":ids});
        let data = serde_json::to_vec(&value)?;
        if data.len() > 65536 {
            return Err(invalid("Zu viele Sitzungen für dieses Netzwerk"));
        }
        let mut tmp = tempfile::NamedTempFile::new_in(&self.runtime)?;
        tmp.write_all(&data)?;
        tmp.persist(self.runtime.join("lan.json"))
            .map_err(|e| e.error)?;
        Ok(())
    }

    pub fn network(&self, v: &Value) -> Result<Value> {
        if Path::new("/etc/scopefs/mac-demo").is_file() {
            return Err(invalid("Netzwerk in der isolierten Demo fest vorgegeben"));
        }
        let sessions = self.sessions.lock().unwrap();
        let ids = selection(&sessions);
        if v["sessions"] != ids || ids == json!({}) {
            return Err(busy());
        }
        let choice = v.get("network").ok_or(invalid("Netzwerk fehlt"))?;
        self.publish(choice, ids)?;
        Ok(json!({"requested":choice}))
    }

    pub fn narrow(&self, sessions: &[Live]) {
        let choice = self.runtime_json("lan.json", false);
        if choice.is_null() {
            return;
        }
        let ids = selection(sessions);
        if ids == choice["sessions"] {
            return;
        }
        let subset = ids
            .as_object()
            .unwrap()
            .iter()
            .all(|(k, sid)| choice["sessions"][k] == *sid);
        if !subset || self.publish(&choice, ids).is_err() {
            let _ = local(&self.runtime);
        }
    }

    fn request(&self, method: &str, params: Value) -> Result<Value> {
        self.handle(Request {
            v: 1,
            id: "internal".into(),
            method: method.into(),
            params,
        })
    }

    pub fn start_shares(&self, v: &Value) -> Result<Value> {
        // The platform cannot observe a partial batch via session.list.
        // Individual revocations remain possible while FUSE starts.
        let _batch = self.batch.lock().unwrap();
        let items = v["projects"]
            .as_array()
            .filter(|items| !items.is_empty() && items.len() <= 200)
            .ok_or(invalid("1 bis 200 Projekte auswählen"))?;
        let extend = &v["extend_network"];
        if !extend.is_null() {
            let ids = selection(&self.sessions.lock().unwrap());
            if ids == json!({})
                || extend["sessions"] != ids
                || *extend != self.runtime_json("lan.json", false)
            {
                return Err(busy());
            }
        }
        let mut started = Vec::new();
        let result = (|| -> Result<()> {
            for item in items {
                let key = string(item, "profile_id")?;
                let row = self.request(
                    "session.mount",
                    json!({
                        "profile_id":key,"expected_revision":expected(item)?,
                        "samba":true,"shared":true,"require_configured":true,
                        "confirm_direct":item["confirm_direct"]==true
                    }),
                )?;
                started.push(row);
            }
            let sessions = self.sessions.lock().unwrap();
            let ids = selection(&sessions);
            if started
                .iter()
                .any(|row| ids[row["profile_id"].as_str().unwrap()] != row["session_id"])
            {
                return Err(busy());
            }
            // An explicitly confirmed extension may keep the existing listener.
            // Never include a concurrent CLI mount or a replacement session.
            if !extend.is_null() {
                let mut approved = extend["sessions"].clone();
                for row in &started {
                    approved[row["profile_id"].as_str().unwrap()] = row["session_id"].clone();
                }
                if approved != ids || *extend != self.runtime_json("lan.json", false) {
                    return Err(busy());
                }
                self.publish(extend, ids)
            } else {
                local(&self.runtime)
            }
        })();
        if let Err(cause) = result {
            self.stop_shares(&started)?;
            return Err(cause);
        }
        Ok(Value::Array(started))
    }

    pub fn stop_shares(&self, items: &[Value]) -> Result<Value> {
        let mut targets = Vec::new();
        for row in items {
            targets.push((string(row, "profile_id")?, string(row, "session_id")?));
        }
        {
            let mut sessions = self.sessions.lock().unwrap();
            for s in sessions.iter_mut() {
                if targets.contains(&(s.key.as_str(), s.sid.as_str())) && s.live() {
                    s.block()
                }
            }
        }
        let mut failure = None;
        let mut results = Vec::new();
        for (key, sid) in targets {
            match self.request("session.revoke", json!({"profile_id":key,"session_id":sid})) {
                Ok(row) => results.push(row),
                Err(e) => {
                    failure.get_or_insert(e);
                }
            }
        }
        if let Some(e) = failure {
            return Err(e);
        }
        Ok(Value::Array(results))
    }
}

#[test]
fn rejects_public_or_overbroad_networks() {
    for (ip, prefix, allowed) in [
        ("172.16.0.4", 12, true),
        ("10.2.0.2", 7, false),
        ("192.168.3.8", 24, true),
        ("172.32.0.2", 24, false),
        ("0.0.0.0", 0, false),
        ("127.0.0.1", 24, false),
        ("10.0.0.1", 31, false),
    ] {
        assert_eq!(
            validate_network(&json!({"interface":"eth0","prefix":prefix,"address":ip})).is_ok(),
            allowed
        );
    }
}
