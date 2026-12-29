-- Persist the dirty bit before serving IPC or exporting the first mount.
CREATE TABLE daemon_run(
  singleton INTEGER PRIMARY KEY CHECK(singleton=1),
  dirty INTEGER NOT NULL CHECK(dirty IN (0,1))
);
INSERT INTO daemon_run VALUES(1,0);
INSERT INTO schema_migrations(version,step) VALUES(4,'recovery');
PRAGMA user_version=4;
