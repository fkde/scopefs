CREATE TABLE schema_migrations(version INTEGER PRIMARY KEY, applied_at TEXT NOT NULL DEFAULT (strftime('%FT%TZ','now')), step TEXT NOT NULL);
CREATE TABLE profiles(id TEXT PRIMARY KEY, name TEXT UNIQUE NOT NULL, source TEXT NOT NULL, mode TEXT NOT NULL CHECK(mode IN ('read_only','direct')), revision INTEGER NOT NULL, created_at TEXT NOT NULL DEFAULT (strftime('%FT%TZ','now')), updated_at TEXT NOT NULL DEFAULT (strftime('%FT%TZ','now')));
CREATE TABLE rules(profile_id TEXT REFERENCES profiles(id) ON DELETE CASCADE, path TEXT NOT NULL, scope TEXT NOT NULL, visible TEXT NOT NULL, read TEXT NOT NULL, write TEXT NOT NULL, "create" TEXT NOT NULL, "delete" TEXT NOT NULL, PRIMARY KEY(profile_id,path,scope));
CREATE TABLE exclusions(profile_id TEXT REFERENCES profiles(id) ON DELETE CASCADE, pattern TEXT NOT NULL, PRIMARY KEY(profile_id,pattern));
CREATE TABLE audit_events(id INTEGER PRIMARY KEY, time TEXT DEFAULT (strftime('%FT%TZ','now')), profile_id TEXT NOT NULL, session_id TEXT, revision INTEGER, operation TEXT NOT NULL, result TEXT NOT NULL, reason TEXT, path TEXT);
CREATE INDEX events_by_profile ON audit_events(profile_id,id);
INSERT INTO schema_migrations(version,step) VALUES(1,'initial');
PRAGMA user_version=1;
