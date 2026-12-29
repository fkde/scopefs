use rusqlite::{params, Connection, OptionalExtension};
use scopefs_core::*;
use serde_json::{json, Value};
use std::path::Path;
pub struct Store(Connection);
fn db(e: rusqlite::Error) -> Error {
    err("DATABASE", e)
}
fn field(t: &Value) -> &str {
    t.as_str().unwrap_or("")
}
fn check(current: u64, expected: u64) -> Result<()> {
    if current != expected {
        let mut e = err("REVISION_CONFLICT", "Das Profil wurde inzwischen geändert.");
        e.current_revision = Some(current);
        return Err(e);
    }
    Ok(())
}
impl Store {
    pub fn open(path: &Path) -> Result<Self> {
        let existing = path.try_exists()?;
        let mut conn = Connection::open(path).map_err(db)?;
        conn.execute_batch("PRAGMA foreign_keys=ON;").map_err(db)?;
        let version: u64 = conn
            .query_row("PRAGMA user_version", [], |r| r.get(0))
            .map_err(db)?;
        if version > 5 {
            return Err(err("DATABASE", "Neuere Datenbankversion"));
        }
        if version < 5 {
            if existing {
                conn.execute(
                    "VACUUM INTO ?1",
                    [path
                        .with_extension(format!("{}.bak", id()?))
                        .to_str()
                        .ok_or(invalid("Ungültiger Datenpfad"))?],
                )
                .map_err(db)?;
            }
            let tx = conn.transaction().map_err(db)?;
            if version == 0 {
                tx.execute_batch(include_str!("../migrations/001_initial.sql"))
                    .map_err(db)?;
            }
            if version < 2 {
                tx.execute_batch(include_str!("../migrations/002_session_audit.sql"))
                    .map_err(db)?;
            }
            if version < 3 {
                tx.execute_batch(include_str!("../migrations/003_volumes.sql"))
                    .map_err(db)?;
            }
            if version < 4 {
                tx.execute_batch(include_str!("../migrations/004_recovery.sql"))
                    .map_err(db)?;
            }
            tx.execute_batch(include_str!("../migrations/005_accounts.sql"))
                .map_err(db)?;
            tx.commit().map_err(db)?;
        }
        conn.query_row(
            "SELECT version FROM schema_migrations WHERE version=5",
            [],
            |_| Ok(()),
        )
        .map_err(db)?;
        Ok(Self(conn))
    }
    // Called exactly once by the daemon while it holds the exclusive store lock.
    // On crash we cannot know which revocations reached disk. Drop all grants
    // to resume, retaining account identities and profile configuration.
    pub fn begin_run(&mut self) -> Result<bool> {
        let tx = self.0.transaction().map_err(db)?;
        let dirty: bool = tx
            .query_row("SELECT dirty FROM daemon_run WHERE singleton=1", [], |r| {
                r.get(0)
            })
            .map_err(db)?;
        if dirty {
            tx.execute("UPDATE volume_exports SET revision=NULL", [])
                .map_err(db)?;
        }
        tx.execute("UPDATE daemon_run SET dirty=1 WHERE singleton=1", [])
            .map_err(db)?;
        tx.commit().map_err(db)?;
        Ok(dirty)
    }
    pub fn finish_run(&self) -> Result<()> {
        self.0
            .execute("UPDATE daemon_run SET dirty=0 WHERE singleton=1", [])
            .map_err(db)?;
        Ok(())
    }
    pub fn account(&self, key: &str) -> Result<Option<(u64, Option<u16>)>> {
        self.0
            .query_row(
                "SELECT account_number,port FROM volume_exports WHERE profile_id=?",
                [key],
                |r| Ok((r.get(0)?, r.get(1)?)),
            )
            .optional()
            .map_err(db)
    }

    pub fn enable_volume(&self, key: &str, rev: u64, separate: bool) -> Result<(u64, Option<u16>)> {
        check(self.get(key, false)?.revision, rev)?;
        let port = if !separate {
            None
        } else if let Some((_, Some(port))) = self.account(key)? {
            Some(port)
        } else {
            Some(self.0.query_row("WITH RECURSIVE ports(p) AS (VALUES(24450) UNION ALL SELECT p+1 FROM ports WHERE p<24481)
                SELECT p FROM ports WHERE p NOT IN (SELECT port FROM volume_exports WHERE port IS NOT NULL) ORDER BY p LIMIT 1",
                [],|r|r.get(0)).optional().map_err(db)?.ok_or(invalid("Alle 32 lokalen SMB-Ports sind belegt"))?)
        };
        self.0
            .query_row(
                "INSERT INTO volume_exports(profile_id,port,revision) VALUES(?,?,?)
            ON CONFLICT(profile_id) DO UPDATE SET revision=excluded.revision,port=excluded.port
            RETURNING account_number,port",
                params![key, port, rev],
                |r| Ok((r.get(0)?, r.get(1)?)),
            )
            .map_err(db)
    }
    pub fn disable_volume(&self, key: &str) -> Result<()> {
        self.0
            .execute(
                "UPDATE volume_exports SET revision=NULL WHERE profile_id=?",
                [key],
            )
            .map_err(db)?;
        Ok(())
    }
    pub fn volumes(&self) -> Result<Vec<(String, u64, bool)>> {
        let mut st=self.0.prepare("SELECT v.profile_id,v.revision,v.port IS NOT NULL FROM volume_exports v JOIN profiles p ON p.id=v.profile_id WHERE p.revision=v.revision").map_err(db)?;
        let rows = st
            .query_map([], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)))
            .map_err(db)?;
        rows.collect::<rusqlite::Result<_>>().map_err(db)
    }
    pub fn list(&self, offset: u64, limit: u64) -> Result<Vec<Value>> {
        let mut s = self
            .0
            .prepare("SELECT id,name,mode,revision FROM profiles ORDER BY name LIMIT ? OFFSET ?")
            .map_err(db)?;
        let rows=s.query_map((limit.min(200),offset),|r|Ok(json!({"id":r.get::<_,String>(0)?,"name":r.get::<_,String>(1)?,"mode":r.get::<_,String>(2)?,"revision":r.get::<_,u64>(3)?}))).map_err(db)?;
        rows.collect::<rusqlite::Result<_>>().map_err(db)
    }
    pub fn get(&self, key: &str, by_name: bool) -> Result<Saved> {
        let (id, revision, name, source, mode): (String, u64, String, String, String) = self
            .0
            .query_row(
                if by_name {
                    "SELECT id,revision,name,source,mode FROM profiles WHERE name=?"
                } else {
                    "SELECT id,revision,name,source,mode FROM profiles WHERE id=?"
                },
                [key],
                |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?, r.get(4)?)),
            )
            .optional()
            .map_err(db)?
            .ok_or(invalid("Profil nicht gefunden"))?;
        let mut s = self
            .0
            .prepare("SELECT * FROM rules WHERE profile_id=? ORDER BY rowid")
            .map_err(db)?;
        let rs = s
            .query_map([&id], |r| {
                let mut v = json!({});
                for (i, k) in [
                    "path", "scope", "visible", "read", "write", "create", "delete",
                ]
                .iter()
                .enumerate()
                {
                    v[*k] = Value::String(r.get(i + 1)?)
                }
                Ok(v)
            })
            .map_err(db)?;
        let mut rules = vec![];
        for v in rs {
            rules.push(serde_json::from_value(v.map_err(db)?)?)
        }
        let exclude = self
            .0
            .prepare("SELECT pattern FROM exclusions WHERE profile_id=? ORDER BY rowid")
            .map_err(db)?
            .query_map([&id], |r| r.get(0))
            .map_err(db)?
            .collect::<rusqlite::Result<_>>()
            .map_err(db)?;
        Ok(Saved {
            id,
            revision,
            profile: Profile {
                schema: 1,
                name,
                source,
                mode: serde_json::from_value(json!(mode))?,
                rules,
                exclude,
            },
        })
    }
    pub fn save(&mut self, p: &Profile, key: Option<&str>, expected: u64) -> Result<Saved> {
        let (id, rev) = if let Some(k) = key {
            let old = self.get(k, false)?;
            check(old.revision, expected)?;
            (old.id, expected + 1)
        } else {
            check(0, expected)?;
            (id()?, 1)
        };
        let t = self.0.transaction().map_err(db)?;
        let mode = serde_json::to_value(p.mode)?;
        t.execute("INSERT INTO profiles(id,name,source,mode,revision) VALUES(?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET name=excluded.name,source=excluded.source,mode=excluded.mode,revision=excluded.revision,updated_at=strftime('%FT%TZ','now')",params![id,p.name,p.source,field(&mode),rev]).map_err(|e|if e.sqlite_error_code()==Some(rusqlite::ErrorCode::ConstraintViolation){err("CONFLICT","Profilname bereits vorhanden")}else{db(e)})?;
        t.execute("DELETE FROM rules WHERE profile_id=?", [&id])
            .map_err(db)?;
        t.execute("DELETE FROM exclusions WHERE profile_id=?", [&id])
            .map_err(db)?;
        for rule in &p.rules {
            let r = serde_json::to_value(rule)?;
            t.execute(
                "INSERT INTO rules VALUES(?,?,?,?,?,?,?,?)",
                params![
                    id,
                    rule.path,
                    field(&r["scope"]),
                    field(&r["visible"]),
                    field(&r["read"]),
                    field(&r["write"]),
                    field(&r["create"]),
                    field(&r["delete"])
                ],
            )
            .map_err(db)?;
        }
        for ex in &p.exclude {
            t.execute("INSERT INTO exclusions VALUES(?,?)", (&id, ex))
                .map_err(db)?;
        }
        t.execute("INSERT INTO audit_events(profile_id,revision,operation,result) VALUES(?,?,'profile.save','ok')",(&id,rev)).map_err(db)?;
        t.commit().map_err(db)?;
        self.get(&id, false)
    }
    pub fn delete(&mut self, key: &str, rev: u64) -> Result<()> {
        check(self.get(key, false)?.revision, rev)?;
        let t = self.0.transaction().map_err(db)?;
        t.execute("DELETE FROM profiles WHERE id=?", [key])
            .map_err(db)?;
        t.execute("DELETE FROM audit_events WHERE profile_id=?", [key])
            .map_err(db)?;
        t.commit().map_err(db)
    }
    pub fn event(
        &self,
        key: &str,
        sid: &str,
        rev: u64,
        op: &str,
        result: &str,
        reason: &str,
    ) -> Result<()> {
        self.0.execute("INSERT INTO audit_events(profile_id,session_id,revision,operation,result,reason) VALUES(?,?,?,?,?,?)",params![key,sid,rev,op,result,reason]).map_err(db)?;
        Ok(())
    }
    pub fn audit(&self, key: &str, offset: u64, limit: u64) -> Result<Vec<Value>> {
        let mut s=self.0.prepare("SELECT time,session_id,revision,operation,result,reason FROM audit_events WHERE profile_id=? ORDER BY id DESC LIMIT ? OFFSET ?").map_err(db)?;
        let rows=s.query_map((key,limit.min(200),offset),|r|Ok(json!({"time":r.get::<_,String>(0)?,"session_id":r.get::<_,Option<String>>(1)?,"revision":r.get::<_,u64>(2)?,"operation":r.get::<_,String>(3)?,"result":r.get::<_,String>(4)?,"reason":r.get::<_,Option<String>>(5)?}))).map_err(db)?;
        rows.collect::<rusqlite::Result<_>>().map_err(db)
    }
    pub fn clear(&self, key: &str) -> Result<usize> {
        self.0
            .execute("DELETE FROM audit_events WHERE profile_id=?", [key])
            .map_err(db)
    }
}
#[test]
fn interrupted_run_never_resumes_a_failed_revocation() {
    let d = tempfile::tempdir().unwrap();
    let path = d.path().join("db");
    let mut store = Store::open(&path).unwrap();
    assert!(!store.begin_run().unwrap());
    let p: Profile =
        serde_json::from_str(include_str!("../../../tests/demo-profile.json")).unwrap();
    let a = store.save(&p, None, 0).unwrap();
    let port = store.enable_volume(&a.id, 1, true).unwrap();
    store.finish_run().unwrap();
    drop(store);
    let mut store = Store::open(&path).unwrap();
    assert!(!store.begin_run().unwrap());
    assert_eq!(store.volumes().unwrap().len(), 1);
    store.0.execute_batch("PRAGMA query_only=ON").unwrap();
    assert!(store.disable_volume(&a.id).is_err());
    drop(store);
    let mut store = Store::open(&path).unwrap();
    assert!(store.begin_run().unwrap());
    assert!(store.volumes().unwrap().is_empty());
    assert_eq!(store.account(&a.id).unwrap(), Some(port));
    store.finish_run().unwrap();
    assert!(!store.begin_run().unwrap());
    assert!(store.volumes().unwrap().is_empty());
}
#[test]
fn persistent_volumes_are_bound_to_approved_revisions() {
    let d = tempfile::tempdir().unwrap();
    let path = d.path().join("db");
    let mut store = Store::open(&path).unwrap();
    let mut p: Profile =
        serde_json::from_str(include_str!("../../../tests/demo-profile.json")).unwrap();
    let a = store.save(&p, None, 0).unwrap();
    p.name = "Other".into();
    let b = store.save(&p, None, 0).unwrap();
    assert!(store.volumes().unwrap().is_empty());
    let port = store.enable_volume(&a.id, 1, true).unwrap();
    assert_ne!(port, store.enable_volume(&b.id, 1, true).unwrap());
    drop(store);
    let mut store = Store::open(&path).unwrap();
    assert_eq!(store.volumes().unwrap().len(), 2);
    store.disable_volume(&b.id).unwrap();
    store.save(&a.profile, Some(&a.id), 1).unwrap();
    assert!(store.volumes().unwrap().is_empty());
    assert!(store.enable_volume(&a.id, 1, true).is_err());
    assert_eq!(store.enable_volume(&a.id, 2, true).unwrap(), port);
    store.delete(&a.id, 2).unwrap();
    assert!(store.volumes().unwrap().is_empty());
}
#[test]
fn roundtrip() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("db");
    Connection::open(&path).unwrap();
    let mut db = Store::open(&path).unwrap();
    let mut p: Profile =
        serde_json::from_str(include_str!("../../../tests/demo-profile.json")).unwrap();
    let a = db.save(&p, None, 0).unwrap();
    assert_eq!(
        serde_json::to_value(&p).unwrap(),
        serde_json::to_value(&a.profile).unwrap()
    );
    assert_eq!(db.save(&p, None, 0).unwrap_err().code, "CONFLICT");
    assert_eq!(
        db.save(&p, Some(&a.id), 0).unwrap_err().current_revision,
        Some(1)
    );
    p.rules.push(p.rules[0].clone());
    assert!(db.save(&p, Some(&a.id), 1).is_err());
    drop(db);
    assert_eq!(
        Store::open(&path)
            .unwrap()
            .get(&a.id, false)
            .unwrap()
            .revision,
        1
    );
    assert_eq!(std::fs::read_dir(dir.path()).unwrap().count(), 2)
}

#[test]
fn legacy_logins_survive_migration_and_transport_changes() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("db");
    let mut store = Store::open(&path).unwrap();
    let mut p: Profile =
        serde_json::from_str(include_str!("../../../tests/demo-profile.json")).unwrap();
    let a = store.save(&p, None, 0).unwrap();
    store
        .0
        .execute_batch(
            "DROP TABLE volume_exports; DELETE FROM schema_migrations WHERE version IN (3,5);",
        )
        .unwrap();
    store
        .0
        .execute_batch(include_str!("../migrations/003_volumes.sql"))
        .unwrap();
    store.0.execute_batch("PRAGMA user_version=4").unwrap();
    store
        .0
        .execute("INSERT INTO volume_exports VALUES(?,24451,1)", [&a.id])
        .unwrap();
    drop(store);
    let mut store = Store::open(&path).unwrap();
    assert_eq!(store.account(&a.id).unwrap(), Some((24451, Some(24451))));
    assert_eq!(store.enable_volume(&a.id, 1, false).unwrap(), (24451, None));
    for n in 0..40 {
        p.name = format!("Shared {n}");
        let b = store.save(&p, None, 0).unwrap();
        let (num, port) = store.enable_volume(&b.id, 1, false).unwrap();
        assert!(num > 24481 && port.is_none());
    }
    assert_eq!(store.volumes().unwrap().len(), 41);
    assert_eq!(store.enable_volume(&a.id, 1, true).unwrap().0, 24451);
}
