use scopefs_core::*;
use serde::Deserialize;
use serde_json::{json, Value};
pub const MAX: usize = 1024 * 1024;
#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Request {
    pub v: u32,
    pub id: String,
    pub method: String,
    #[serde(default)]
    pub params: Value,
}
pub fn parse(b: &[u8]) -> Result<Request> {
    if b.len() > MAX {
        return Err(err("TOO_LARGE", "Nachricht über 1 MiB"));
    }
    let r: Request = serde_json::from_slice(b)?;
    if r.v != 1
        || r.id.is_empty()
        || r.id.len() > 128
        || !(r.params.is_object() || r.params.is_null())
    {
        return Err(invalid("Version, ID oder Parameter ungültig"));
    }
    Ok(r)
}
pub fn response(id: &str, r: Result<Value>) -> Vec<u8> {
    let v = match r {
        Ok(v) => json!({"v":1,"id":id,"result":v}),
        Err(e) => json!({"v":1,"id":id,"error":e}),
    };
    let mut b = v.to_string().into_bytes();
    if b.len() >= MAX {
        return response(id, Err(err("TOO_LARGE", "Antwort zu groß")));
    }
    b.push(b'\n');
    b
}
#[test]
fn bounds() {
    assert!(parse(&vec![0; MAX + 1]).is_err());
    assert!(parse(br#"{"v":2,"id":"x","method":"system.info"}"#).is_err());
    assert_eq!(response("a", Ok(json!(true))).last(), Some(&10));
}
