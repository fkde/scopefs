mod language;

use scopefs_core::*;
use scopefs_ipc::MAX;
use serde_json::{json, Value};
use std::{
    io::{BufRead, BufReader, Read, Write},
    os::unix::net::UnixStream,
    time::Duration,
};
fn call(method: &str, params: Value) -> Result<Value> {
    let mut s = UnixStream::connect(runtime()?.join("control.sock")).map_err(|_| {
        err(
            "OFFLINE",
            "Dienst nicht erreichbar. systemctl --user start scopefsd.service",
        )
    })?;
    s.set_read_timeout(Some(Duration::from_secs(60)))?;
    let req = json!({"v":1,"id":"cli","method":method,"params":params}).to_string();
    if req.len() >= MAX {
        return Err(invalid("Anfrage zu groß"));
    }
    writeln!(s, "{req}")?;
    let mut line = String::new();
    BufReader::new(s.take(MAX as u64)).read_line(&mut line)?;
    if !line.ends_with('\n') {
        return Err(err("OFFLINE", "Verbindung unterbrochen"));
    }
    let mut v: Value = serde_json::from_str(&line)?;
    if !v["error"].is_null() {
        return Err(serde_json::from_value(v["error"].take())?);
    }
    if v["id"] != "cli" || v["v"] != 1 {
        return Err(err("PROTOCOL", "Antwort ungültig"));
    }
    Ok(v["result"].take())
}
fn pages(method: &str) -> Result<Value> {
    let mut out = vec![];
    loop {
        let v = call(method, json!({"offset":out.len()}))?;
        let page = v.as_array().ok_or(err("PROTOCOL", "Liste fehlt"))?;
        out.extend_from_slice(page);
        if page.len() < 200 {
            return Ok(Value::Array(out));
        }
    }
}
fn profile(name: &str) -> Result<Value> {
    call("profile.get", json!({"name":name}))
}
// A desktop shortcut can run even when the GUI is closed. Work from a
// snapshot so a replacement session or a CLI-only mount is never revoked.
fn revoke_shares() -> Result<Value> {
    let rows = pages("session.list")?;
    let mut projects = Vec::new();
    for row in rows.as_array().unwrap() {
        if row["status"] != "active" || !row["samba"].is_object() {
            continue;
        }
        let (Some(key), Some(sid)) = (row["profile_id"].as_str(), row["session_id"].as_str())
        else {
            return Err(err("PROTOCOL", "Unvollständige Freigabe"));
        };
        projects.push(json!({"profile_id":key,"session_id":sid}));
    }
    let count = projects.len();
    if count > 0 {
        call("share.stop", json!({"projects":projects}))?;
    }
    Ok(json!({"revoked":count}))
}
fn run() -> Result<i32> {
    let mut args = std::env::args().skip(1).collect::<Vec<_>>();
    let mut flag = |name: &str| {
        if let Some(i) = args.iter().position(|a| a == name) {
            args.remove(i);
            true
        } else {
            false
        }
    };
    let json_output = flag("--json");
    let confirm = flag("--confirm-direct");
    let path_only = flag("--print-path");
    let a = args.iter().map(|x| x.as_str()).collect::<Vec<_>>();
    let mut exit = 0;
    if (path_only || confirm) && a.first() != Some(&"mount") {
        return Err(invalid("Option nur für mount"));
    }
    let v = match &a[..] {
        ["doctor"] => call("system.doctor", json!({}))?,
        ["doctor", path] => {
            // Normalize trailing separators without following symlinks or
            // folding away ".." before the daemon validates the path.
            let source: std::path::PathBuf = std::path::absolute(path)?.components().collect();
            let report = call("system.doctor", json!({"source": source}))?;
            if report["source_ok"] != true {
                return Err(err("VERSION","Bitte nach dem Update den Benutzerdienst scopefsd neu starten."));
            }
            report
        }
        ["profile", "list"] => pages("profile.list")?,
        ["profile", "import", file] => {
            let input = std::fs::File::open(file)?;
            if input.metadata()?.len() > MAX as u64 {
                return Err(invalid("Importdatei zu groß"));
            }
            let p: Profile = serde_json::from_reader(input.take(MAX as u64))?;
            call("profile.save", json!({"profile":p,"import":true}))?
        }
        ["profile", "export", name] => profile(name)?["profile"].take(),
        ["profile", "delete", name] => {
            let p = profile(name)?;
            call("profile.delete", json!({"profile_id":p["id"],"expected_revision":p["revision"]}))?
        }
        ["explain", name, path, "--operation", op] => {
            let p = profile(name)?;
            let v = call("policy.explain", json!({"profile_id":p["id"],"path":path,"operation":op}))?;
            if v["allowed"] == false {exit=3}
            v
        }
        ["mount", name] => {
            let p=profile(name)?;
            let v=call("session.mount", json!({
                "profile_id":p["id"],"expected_revision":p["revision"],"confirm_direct":confirm
            }))?;
            if path_only {
                println!("{}", v["path"].as_str().ok_or(err("MOUNT","Keine aktive Sitzung"))?);
                return Ok(0)
            }
            v
        }
        ["status"] => pages("session.list")?,
        ["revoke-shares"] => revoke_shares()?,
        [cmd @ ("cleanup"|"revoke"), name] => call(&format!("session.{cmd}"), json!({"profile_id":profile(name)?["id"]}))?,
        ["audit", name] | ["audit", name, "--limit", _] => {
            let limit=a.get(3).unwrap_or(&"20").parse::<u32>().map_err(invalid)?;
            call("audit.list",json!({"profile_id":profile(name)?["id"],"limit":limit}))?
        }
        ["audit", name, "--clear"] => call("audit.clear",json!({"profile_id":profile(name)?["id"]}))?,
        _ => return Err(invalid("scopefsctl doctor [ORDNER] | profile list/import DATEI/export NAME/delete NAME | explain NAME PFAD --operation RECHT | mount NAME [--confirm-direct] [--print-path] | status | revoke NAME | revoke-shares | cleanup NAME | audit NAME [--limit N|--clear] [--json]")),
    };
    if json_output {
        println!("{v}")
    } else {
        println!("{}", serde_json::to_string_pretty(&v)?)
    }
    Ok(exit)
}
fn main() {
    std::process::exit(match run() {
        Ok(exit) => exit,
        Err(e) => {
            eprintln!("{}: {}", e.code, language::message(&e.message));
            match e.code.as_str() {
                "INVALID" | "TOO_LARGE" => 2,
                "OFFLINE" => 4,
                "CONFLICT" | "BUSY" | "REVISION_CONFLICT" => 5,
                _ => 1,
            }
        }
    })
}
