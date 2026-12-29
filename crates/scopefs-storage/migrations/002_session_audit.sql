CREATE INDEX events_by_session ON audit_events(session_id,id) WHERE session_id IS NOT NULL;
INSERT INTO schema_migrations(version,step) VALUES(2,'session_audit');
PRAGMA user_version=2;
