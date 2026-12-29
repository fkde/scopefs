//! Recover only our own abandoned auto-remove container, under platform.lock.
use scopefs_platform::{id, run, HELPER, IMAGE, PODMAN};
use serde_json::Value;
use std::io;

pub const NAME: &str = "scopefs-platform";

fn abandoned(data: &Value) -> Option<&str> {
    let state = &data["State"];
    let config = &data["Config"];
    let cid = data["Id"].as_str()?;
    let launcher = data["Mounts"].as_array()?.iter().any(|m| {
        m["Type"] == "bind"
            && m["Destination"] == "/platform-init"
            && m["Source"] == HELPER
            && m["RW"] == false
    });
    let entry = &config["Entrypoint"];
    let cmd = &config["Cmd"];
    (data["Name"] == NAME
        && id(cid, 64)
        && data["ImageName"] == IMAGE
        && (cmd.is_null() || cmd.as_array().is_some_and(Vec::is_empty))
        && (entry == "/platform-init" || entry == &serde_json::json!(["/platform-init"]))
        && data["HostConfig"]["AutoRemove"] == true
        && matches!(
            state["Status"].as_str(),
            Some("created" | "configured" | "exited" | "stopped")
        )
        && state["Running"] == false
        && state["Pid"] == 0
        && launcher)
        .then_some(cid)
}

fn recover(output: Option<&[u8]>, remove: impl FnOnce(&str) -> io::Result<()>) -> io::Result<()> {
    let Some(bytes) = output else {
        return Ok(());
    };
    let [record]: [Value; 1] = serde_json::from_slice(bytes)
        .map_err(|_| io::Error::other("Containerstatus konnte nicht geprüft werden"))?;
    let cid = abandoned(&record).ok_or_else(|| {
        io::Error::other(
            "Containername belegt. Laufender oder fremder Container bleibt unverändert.",
        )
    })?;
    remove(cid)
}
pub fn prepare() -> io::Result<()> {
    let output = run(PODMAN, &["container", "inspect", NAME], None, 20)?;
    recover(output.status.success().then_some(&output.stdout), |cid| {
        // Never use --replace or --force on a name that another process might take.
        if run(PODMAN, &["rm", cid], None, 30)?.status.success() {
            Ok(())
        } else {
            Err(io::Error::other(
                "Alter Samba-Container konnte nicht freigegeben werden",
            ))
        }
    })
}
#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    fn old() -> Value {
        json!([{"Name":NAME,"Id":"a".repeat(64),"ImageName":IMAGE,
        "State":{"Running":false,"Pid":0,"Status":"created"},"HostConfig":{"AutoRemove":true},
        "Config":{"Cmd":[],"Entrypoint":"/platform-init"},
        "Mounts":[{"Type":"bind","Source":HELPER,"Destination":"/platform-init","RW":false}]}])
    }
    #[test]
    fn free() {
        recover(None, |_| panic!()).unwrap();
    }
    #[test]
    fn orphan_after_reboot() {
        let mut removed = String::new();
        recover(Some(old().to_string().as_bytes()), |cid| {
            removed = cid.into();
            Ok(())
        })
        .unwrap();
        assert_eq!(removed, "a".repeat(64));
    }
    #[test]
    fn refuse_unrelated_or_active() {
        for (path, value) in [
            ("/Name", json!("other")),
            ("/Id", json!("short")),
            ("/ImageName", json!("different")),
            ("/State/Status", json!("running")),
            ("/State/Pid", json!(99)),
            ("/State/Running", json!(true)),
            ("/HostConfig/AutoRemove", json!(false)),
            ("/Mounts", json!([])),
            ("/Mounts/0/RW", json!(true)),
            ("/Config/Cmd", json!(["other"])),
            ("/Config/Entrypoint", json!("/bin/sh")),
        ] {
            let mut item = old();
            *item[0].pointer_mut(path).unwrap() = value;
            assert!(recover(Some(item.to_string().as_bytes()), |_| panic!()).is_err());
        }
    }
}
