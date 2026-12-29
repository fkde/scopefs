CREATE TABLE volume_exports(
  profile_id TEXT PRIMARY KEY REFERENCES profiles(id) ON DELETE CASCADE,
  port INTEGER NOT NULL UNIQUE CHECK(port BETWEEN 24450 AND 24481),
  revision INTEGER
);
INSERT INTO schema_migrations(version,step) VALUES(3,'volume_exports');
PRAGMA user_version=3;
