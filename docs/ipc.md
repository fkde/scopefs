# Local control API v1

The daemon listens on `$XDG_RUNTIME_DIR/scopefs/control.sock` (mode `0600`) and accepts connections only from its own UID. Send one compact UTF-8 JSON message per line. Each message can be up to 1 MiB including the terminating LF. IDs are strings and timestamps use UTC.

The daemon processes requests on the same connection in order. If a connection drops during a write, query the current state before retrying. Use the error `code` for program logic. The human-readable `message` may be in German.

```json
{"v":1,"id":"41","method":"policy.explain","params":{"profile_id":"p-demo","path":"/src/Protected.php","operation":"write"}}
{"v":1,"id":"41","result":{"allowed":false,"reason":"EXPLICIT_DENY","rule_path":"/src/Protected.php","scope":"self","revision":4}}
{"v":1,"id":"42","error":{"code":"REVISION_CONFLICT","message":"Das Profil wurde inzwischen geändert.","current_revision":5}}
```

## Methods

| Method | Parameters and results |
| --- | --- |
| `system.info`, `system.doctor` | Reports the version, IPC version, FUSE, `openat2`, runtime and database status, orphaned mounts and default exclusions. `recovered` indicates an unclean shutdown. `mount_error` explains missing prerequisites. Pass an absolute project path as `source` to get `source_ok=true` or an error. |
| `profile.list`, `session.list` | Use `offset` and `limit` to page through arrays of up to 200 entries. |
| `profile.get` | Pass `profile_id` or `name` to get `id`, `revision` and `profile`. |
| `profile.save` | Supply a `profile` in the format of [tests/demo-profile.json](../tests/demo-profile.json). Updates also require `profile_id` and `expected_revision`. Set `import=true` to create a profile with default exclusions. Confirm removal of exclusions with `confirm_exclusions=true`. |
| `profile.delete` | Pass `profile_id` and `expected_revision`. |
| `policy.validate` | Pass `profile` to validate it without saving. |
| `policy.selection` | Pass `profile_id`, `expected_revision` and a `selection` with `path`, `dir` and `checked` at each selection boundary. Optional `change` values include `{"read":true}`, `{"write":false}`, `{"delete":true}`, `"hide"`, `"view"` and `"edit"`. Returns configured permissions. A change also returns a proposed profile for `profile.save` and any required parent rules. |
| `policy.explain` | Pass `profile_id` or `draft`, plus `path` and an `operation` of `visible`, `read`, `write`, `create` or `delete`. |
| `tree.list` | Pass `profile_id` or `draft`, plus `path`, `preview`, `offset` and `limit`. The response gives the next offset or `null` in `next`. The `rights` array uses the five operations in the order shown above. Host permissions are unchecked. |
| `session.mount` | Pass `profile_id` and `expected_revision`. Direct access requires `confirm_direct=true`. Set `samba=true` to register a persistent SMB share for this revision. Without `shared=true`, this starts a dedicated server for the project. The response field `samba` includes `backend`, `account_number`, `state` and an optional `port`. Only a dedicated server has its own `url`. The `mode` is `read_only` or `direct`. Only an `active` session includes `path`. |
| `session.revoke`, `session.cleanup` | Pass `profile_id` and optionally `session_id`. The status `blocked_busy` means access is blocked but the mount is still in use. If you receive `BUSY`, check the status again. |
| `share.credentials` | Pass `profile_id`, using an empty string for **All projects**. Returns `user`, `password`, `revision`, `locked`, `account_number` and the optional project `port`. The first request may generate a password. It leaves sharing off. |
| `share.credentials.save` | Pass `profile_id`, the revision from `share.credentials` as `expected_revision`, `user` and `password`. An empty `user` selects the default. Projects can share a custom username if their passwords match. **All projects** needs a separate name. An active share returns `BUSY`. Concurrent changes return `REVISION_CONFLICT`. Success returns the saved credentials. Keep requests and responses confidential. |
| `volume.credentials` | Pass `profile_id` to get the `url`, `port`, `user` and `password` of an active dedicated server. Keep this response private and out of logs. |
| `share.start` | Supply 1 to 200 objects in `projects`. Each needs `profile_id`, `expected_revision` and, for direct access, `confirm_direct=true`. Starts configured projects on the shared server. Pass `extend_network` only for an explicitly approved extension. |
| `share.stop` | Supply pairs of `profile_id` and `session_id` in `projects`. Blocks all matching sessions before cleanup. Stale IDs cannot stop replacement sessions. |
| `share.status` | The `sessions` array supports `offset` and `limit` as in `session.list`. The `server`, `network` and `choice` fields describe the whole shared server without passwords. The `demo` flag and optional `external_ip` identify the isolated test environment. |
| `network.set` | Supply the complete mapping of project IDs to active SMB session IDs in `sessions`. Set `network` to `null` for local access or supply `interface`, `address` and `prefix` in a private IPv4 network object. The reply acknowledges the request. Check actual availability with `share.status`. |
| `access.stats` | Pass `profile_id`, `session_id` and optionally a Boolean `enabled`. Returns in-memory FUSE call counts by operation, failures and missed counts. Turning counting off clears the values. |
| `audit.list`, `audit.clear` | Both require `profile_id`. For `audit.list`, also pass `offset` and `limit`. |

## Starting shares

Pass `"with_access": true` to `profile.list`, `profile.get` or `profile.save` to include the Boolean `configured`. It indicates whether the profile grants effective access beyond the rule for the root itself. The daemon enforces this check on `share.start`.

If a mount fails, the daemon revokes the newly created sessions by ID. Open handles may delay cleanup. A successful group start confirms the mounts. The platform then prepares SMB asynchronously. Show an address only after matching the sessions against the published server and network status.

New groups start locally. To keep an approved network when adding projects, pass the last confirmed `choice` as `extend_network`, including all previous session IDs. The daemon checks the state before and after mounting and adds only the newly started IDs. Without confirmation, the existing network share closes. Revoking one session can shrink the approved set.

## Storage and recovery

The daemon stores configuration in `$XDG_DATA_HOME/scopefs/scopefs.sqlite3`, defaulting to `~/.local/share/scopefs/scopefs.sqlite3`. Migrations back up existing databases with `VACUUM INTO`. Neither the Qt app nor the CLI accesses SQLite directly. The implementation uses [QLocalSocket](https://doc.qt.io/qt-6/qlocalsocket.html), [QAbstractItemModel](https://doc.qt.io/qt-6/qabstractitemmodel.html) and [fuser 0.16](https://docs.rs/fuser/0.16.0/fuser/trait.Filesystem.html).

Schema 4 introduced a flag for a running daemon. Schema 5 preserves each former dedicated port as a stable account number and stores the optional `port` separately. New account numbers start above 24481. Switching server modes preserves the account number, custom username and password.

Only enabled, unchanged revisions can restart after a clean shutdown. After an interrupted run, the daemon clears all restart permissions before starting. The error `REVOKE_PERSIST` means access is already blocked but the daemon could not save the revocation.
