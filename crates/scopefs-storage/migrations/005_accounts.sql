-- The account survives changes of transport. Never give a new shared
-- project an old default login, even after the profile has been deleted.
ALTER TABLE volume_exports RENAME TO old_exports;
CREATE TABLE volume_exports(
  account_number INTEGER PRIMARY KEY AUTOINCREMENT,
  profile_id TEXT NOT NULL UNIQUE REFERENCES profiles(id) ON DELETE CASCADE,
  port INTEGER UNIQUE CHECK(port BETWEEN 24450 AND 24481),
  revision INTEGER
);
INSERT INTO volume_exports(account_number,profile_id,port,revision)
  SELECT port,profile_id,port,revision FROM old_exports;
DROP TABLE old_exports;
DELETE FROM sqlite_sequence WHERE name='volume_exports';
INSERT INTO sqlite_sequence(name,seq) VALUES('volume_exports',24481);
INSERT INTO schema_migrations(version,step) VALUES(5,'shared_accounts');
PRAGMA user_version=5;
