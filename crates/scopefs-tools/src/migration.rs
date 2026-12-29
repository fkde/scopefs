//! D02 fixture and read-only checks for the package upgrade test.
use rusqlite::{Connection, OpenFlags};
use std::error::Error;
use std::fs;
use std::os::unix::fs::OpenOptionsExt;
use std::path::Path;

const INITIAL: &str = include_str!("../../scopefs-storage/migrations/001_initial.sql");

fn version(schema: &str) -> Result<u32, Box<dyn Error>> {
    match schema {
        "1" | "fixture-v1" => Ok(1),
        "2" => Ok(2),
        _ => Err("expected 1, 2 or fixture-v1".into()),
    }
}

fn check_version(db: &Connection, expected: u32) -> Result<(), Box<dyn Error>> {
    let actual: u32 = db.query_row("PRAGMA user_version", [], |row| row.get(0))?;
    if actual != expected {
        return Err(format!("expected schema {expected}, found {actual}").into());
    }
    Ok(())
}

fn seed(db: &mut Connection, project: &str, schema: &str) -> Result<(), Box<dyn Error>> {
    let tx = db.transaction()?;
    if schema == "fixture-v1" {
        tx.execute_batch(INITIAL)?;
    }
    check_version(&tx, version(schema)?)?;
    tx.execute(
        "INSERT INTO profiles(id,name,source,mode,revision)
         VALUES ('d02','Migration',?,'read_only',4)",
        [project],
    )?;
    tx.execute_batch(
        "INSERT INTO rules VALUES ('d02','/','self','allow','allow','inherit','inherit','inherit');
         INSERT INTO exclusions VALUES ('d02','**/.env*');",
    )?;
    tx.commit()?;
    Ok(())
}

fn verify(db: &Connection, expected: u32) -> Result<(), Box<dyn Error>> {
    check_version(db, expected)?;
    let integrity: String = db.query_row("PRAGMA integrity_check", [], |row| row.get(0))?;
    if integrity != "ok" {
        return Err(format!("schema {expected} integrity check failed: {integrity}").into());
    }
    let count: u64 = db.query_row("SELECT count(*) FROM profiles", [], |row| row.get(0))?;
    if count != 1 {
        return Err(format!("expected one profile in schema {expected}, found {count}").into());
    }
    println!("Schema {expected} OK");
    Ok(())
}

pub fn run(args: &[String]) -> Result<(), Box<dyn Error>> {
    match args {
        [mode, path, project, schema] if mode == "seed" => {
            // A missing installation must fail. Only the explicit SQL fixture
            // may create a file, and it must never replace a real database.
            if schema == "fixture-v1" {
                fs::File::options()
                    .create_new(true)
                    .write(true)
                    .mode(0o600)
                    .open(path)?;
            }
            let mut db = Connection::open_with_flags(path, OpenFlags::SQLITE_OPEN_READ_WRITE)?;
            seed(&mut db, project, schema)
        }
        [mode, path, schema] if mode == "verify" => {
            let old = version(schema)?;
            let dir = Path::new(path)
                .parent()
                .ok_or("missing database directory")?;
            let mut backups = Vec::new();
            for entry in fs::read_dir(dir)? {
                let path = entry?.path();
                if path.extension().is_some_and(|ext| ext == "bak") {
                    backups.push(path);
                }
            }
            let [backup] = backups.as_slice() else {
                return Err("expected exactly one migration backup".into());
            };
            let mode = OpenFlags::SQLITE_OPEN_READ_ONLY;
            verify(&Connection::open_with_flags(path, mode)?, 5)?;
            verify(&Connection::open_with_flags(backup, mode)?, old)
        }
        _ => Err("migration seed DB PROJECT SCHEMA | migration verify DB SCHEMA".into()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn check_both_historical_schemas() {
        const SECOND: &str = include_str!("../../scopefs-storage/migrations/002_session_audit.sql");
        for schema in ["1", "2", "fixture-v1"] {
            let mut db = Connection::open_in_memory().unwrap();
            let expected = version(schema).unwrap();
            let wrong = if expected == 1 { "2" } else { "1" };
            if schema != "fixture-v1" {
                db.execute_batch(INITIAL).unwrap();
                if schema == "2" {
                    db.execute_batch(SECOND).unwrap();
                }
                assert!(seed(&mut db, "/project", wrong).is_err());
            }
            assert!(verify(&db, expected).is_err());
            seed(&mut db, "/project", schema).unwrap();
            verify(&db, expected).unwrap();
            assert!(verify(&db, version(wrong).unwrap()).is_err());
            if expected == 1 {
                db.execute_batch(SECOND).unwrap();
            }
            db.execute_batch(include_str!(
                "../../scopefs-storage/migrations/003_volumes.sql"
            ))
            .unwrap();
            db.execute_batch(include_str!(
                "../../scopefs-storage/migrations/004_recovery.sql"
            ))
            .unwrap();
            db.execute_batch(include_str!(
                "../../scopefs-storage/migrations/005_accounts.sql"
            ))
            .unwrap();
            verify(&db, 5).unwrap();
        }
    }
}
