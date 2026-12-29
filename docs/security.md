# Security boundaries in ScopeFS 0.1

**Isolate the agent separately.** ScopeFS trusts the desktop user and local filesystem. It treats the agent as untrusted. Any host process running under your UID can bypass the filter by accessing the source, database or control socket directly.

Revoking access cannot take back copied data or metadata a client has already read. Visibility reveals names, sizes and modification times. Filename patterns cannot detect secrets inside shared files.

[Exclusions](volumes.md#ignore-file) take precedence over permissions. They match case variants and block all descendants of an excluded folder. Permissions for exact Linux paths are case-sensitive. Check the patterns in existing profiles, especially `id_rsa`, `*.p12` and `.npmrc`. The defaults cannot cover every credential.

## Agent demo

Use the demo image only with disposable projects. Never put host credentials in the image.

`scripts/agent` requires an active session whose ID and path match the daemon's records. The daemon and script check the mount type, source, owner, `nosuid`, `nodev`, `noexec` and actual write mode. A revoked mount with open handles is already inactive. The reservation made during mounting and the resulting session share a lock. Read-only profiles also use a read-only bind mount (`ro`).

Rootless Podman runs the local image without networking, the host home directory, SSH or Podman sockets, host PIDs, additional devices, proxy forwarding or capabilities. The only host mount is the FUSE view at `/workspace`. The rest of the image is read-only. The container can have its own temporary files.

In the Ubuntu VM, `crun` could not access the owner-only FUSE mount with `keep-id`. The demo uses [Podman 4.9's default rootless mapping](https://docs.podman.io/en/v4.9.3/markdown/podman-run.1.html#userns-mode) with `--user=0:0`. The test checks that container UID 0 maps to the unprivileged host UID and that the effective capability set is empty. Never enable `allow_other` or run the demo in privileged mode.

## Filesystem

Each profile has one local source. The daemon checks for overlap with XDG directories and rejects virtual system sources, symlinks, ambiguous mount roots and overlapping active projects. Even if you move `XDG_DATA_HOME`, ScopeFS rejects `~/.local/share/scopefs` and all its ancestors as sources, including your entire home directory. You can still select a project folder such as `~/Projects/Demo`.

The kernel resolves paths relative to an open root file descriptor using [openat2](https://man7.org/linux/man-pages/man2/openat2.2.html) with `RESOLVE_BENEATH`, `RESOLVE_NO_SYMLINKS`, `RESOLVE_NO_MAGICLINKS` and `RESOLVE_NO_XDEV`. ScopeFS uses `statfs` to restrict access to supported filesystem types. Overlay filesystems require trusted local layers.

For a [mount root](https://man7.org/linux/man-pages/man5/proc_pid_mountinfo.5.html) other than `/`, the daemon checks that the mount point belongs to the same mount and is the root of a [Btrfs subvolume](https://btrfs.readthedocs.io/en/latest/Subvolumes.html) with inode 256. Separate subvolumes such as `@` and `@home` are supported. ScopeFS rejects additional mounts of ordinary subfolders as sources, duplicate mount roots and overlapping Btrfs paths on the same source. Mounting the Btrfs top level at the same time can therefore make an otherwise valid project unavailable.

## File operations

ScopeFS checks paths with `O_PATH`. It reopens regular files with a single hard link through the verified descriptor and compares their identities. It changes directory entries through verified parent descriptors. Names must be valid UTF-8. ScopeFS blocks links, special files, ownership changes, general mode changes and changes to extended attributes.

### Timestamps and transfers

On writable regular files, `touch` can set access and modification times to the current system time. ScopeFS rejects other timestamps, changes to directory times and combined changes to size and time. Use plain `cp` or `tar --no-same-owner --no-same-permissions -xm -f ARCHIVE` for transfers. Commands such as `cp -p` and attempts to restore archive metadata can fail after file contents have changed.

### Moving and replacing files

Moving a regular file within a view requires the following permissions.

| Location | Required permissions |
| --- | --- |
| Source file | Read, write and delete |
| Source folder | Delete |
| Destination file | Create and write, plus delete when replacing an existing file |
| Destination folder | Create, plus delete when replacing an existing file |

[RENAME_NOREPLACE](https://man7.org/linux/man-pages/man2/rename.2.html) protects a destination that was free when checked. New files start with mode `0600`. If a file created in this view replaces an existing file, it inherits the old file's read, write and execute bits. This also applies if a client deleted or renamed the old file up to 30 seconds earlier, as macOS and many editors do. The owner and group must match and neither file may have an ACL. Otherwise the new file keeps mode `0600`. Other files retain their own mode when moved.

ScopeFS blocks folder renames and does not simulate crossing filesystem boundaries. Each SMB client decides how to present errors and whether to try copying instead.

### Saving without delete permission

An editor can replace an existing file without general delete permission only under these conditions.

- The replacement was created in this view, remains uniquely identifiable and is in the same folder as the target.
- Both files have read, write and create permissions in the view. Both are regular files owned by the desktop user, have the same group and have no extended attributes.
- The replacement has mode `0600`. The target is readable and writable by the user and has no execute or special bits.

After replacement, the daemon restores the verified target mode. If that step fails, the new content remains with mode `0600`. GNU `sed` may warn about a denied `chmod` even after a successful save.

The daemon tracks up to 16 replacement candidates per view by descriptor and file identity, independently of the filename. A candidate loses eligibility on eviction, replacement, recreation under the same name or session end. An interrupted save can leave a temporary file. Ordinary removal still requires delete permission.

### Handles, caching and revocation

A FUSE loop serializes operations within each session. Virtual inodes and handles belong to that session. A lookup alone needs no persistent descriptor. The daemon resolves paths again and compares the device, inode and, where available, creation time.

- Each session can have up to 4,096 open handles. All sessions together can use at most half the process limit and no more than 65,536 handles.
- Cached directory listings share a separate 128 MiB budget. One session can use at most half, leaving room for other projects.
- [Direct I/O](https://docs.kernel.org/filesystems/fuse/fuse-io.html) bypasses the data cache. Attribute and entry validity periods are zero.

Revocation blocks new requests before database access and cleanup. Copies of the view in other namespaces stay blocked. During cleanup, ScopeFS checks private session names, mount type, source and UID. **Never recursively delete files inside a mount point.**

After a failure, systemd waits five seconds between starts and allows at most three starts per minute. An interrupted run or failure to save a revocation leaves all projects off. After a clean shutdown, only explicitly registered, unchanged SMB revisions can restart locally with new session IDs. Ordinary FUSE sessions and LAN approval expire.

## Limitations

During direct access, keep untrusted host processes from modifying the tree concurrently. Descriptors and identity checks cannot prevent every external change between a check and an operation on a name. If you see unexpected changes, revoke the session and create a new one.

ScopeFS 0.1 provides no restore function, versioning, quotas or resource isolation. Directory listings keep the names in a folder in memory even when displayed in pages. ScopeFS adds restrictions to local Unix permissions. Write permission allows truncation. Delete permission applies to the directory entry. Review agent changes before running anything on the host, especially dependencies, tests and build scripts.

The SQLite database and backups are private to the XDG data directory. The control socket is under `$XDG_RUNTIME_DIR/scopefs`. The daemon checks [SO_PEERCRED](https://man7.org/linux/man-pages/man7/unix.7.html). The persistent activity log records administrative events without file contents. Local users with access to the data can alter the log.

Optional file operation counting starts off in each session. It keeps seven totals plus a count of missed operations in memory. An operation may go uncounted if the display reads the counters at the same time. Even with counting enabled, the FUSE path performs no SQLite writes. Counters contain no identities, filenames or contents. Totals can reveal activity and are incomplete as an access record.

This build has no remote administration or staging area. Testing has used synthetic data only. **ScopeFS has not had an independent security audit.**

## SMB shares

The desktop app uses one shared rootless Podman container. An optional dedicated server can run an additional Samba process for a project on a loopback port. Samba requires authentication and encrypted SMB 3. Guest access is disabled. See the [Samba configuration](../samba/smb.conf) and [smb.conf reference](https://www.samba.org/samba/docs/current/man-html/smb.conf.5.html). The host's existing Samba installation stays unchanged.

In the local Mac demo, QEMU forwards the shared SMB port to the Mac's loopback address. In the demo's private test network, the service is available at the forwarder's IP address. That TCP forwarder accepts the network's bridge and gateway addresses. Other local processes and services with host access can also reach the port. Use separate project accounts. The local demo publishes no LAN ports.

Container root maps to the unprivileged owner of the FUSE mount. A dedicated container receives only its filtered mount and password file. Samba containers need networking for SMB. The local agent demo runs separately without networking. Keep the Samba image trusted. Never give the agent access to project administration, the private data directory or other passwords. Using a single client identity for every share defeats separation on the client.

### Accounts and passwords

The shared **ScopeFS** server receives all active, filtered SMB mounts. Samba separates accounts within this container. The personal **All projects** account (default `owner`) can use every view. Projects with the same username and password share a Samba identity. It can access all active shares assigned to it, each with its own file permissions. The personal overview and unrelated project accounts stay separate.

Use distinct usernames and passwords for separate agents. Passwords enter the container through standard input. For separate server processes, use dedicated ports and disable the shared service. Binding explicitly to a LAN address makes the shared service available to clients that can reach it. A private IP address offers no firewall protection.

ScopeFS stores one credentials file per project and one for the overview in its private data directory. Files have mode `0600` and contain plaintext passwords for display and transfer to Samba. The first save converts the old password format to JSON. Earlier versions cannot read changed accounts. Keep these files private and outside accessible project folders. The runtime file `platform.json`, activity log and exported rules contain no passwords.

Automatic restart applies only to the explicitly shared revision. **Stop sharing** or `scopefsctl revoke NAME` disables it. Revocation blocks the old filesystem view before stopping the container. A rule change creates a new view. SMB clients may need to reconnect.

Stopping a share preserves its password file for the same project ID. Edit the inactive account under **Settings → Credentials** and select **Save**. The daemon checks the session state and revision before saving. A new project password also replaces the password for the dedicated local `agent` account on the next start.

### Mounts and storage information

A copy of a mount can remain in a private network namespace even after revocation, completion of pending file operations and a successful unmount. For SMB sessions, the daemon keeps the [FUSE control interface](https://docs.kernel.org/filesystems/fuse/fuse.html) open for its own connection so cleanup can terminate the revoked connection. If that interface is unavailable, the view stays blocked until all copies are released.

Only filtered SMB views appear in the private `exports` runtime directory. Mounts propagate one way into the container. Project shares reference the exact session ID and never follow symlinks. The read-only personal overview uses internal relative links and blocks references outside its share. Its hidden `.views` directory provides no access control. Only the owner should use the overview and its credentials.

For disk space checks, the FUSE view reports the source volume's total capacity and the blocks available to the user. Clients can infer changes in disk usage outside the project. The view omits the volume's file count.

### LAN access

New shares start locally. To share on the LAN, select a specific private IPv4 address, interface and prefix for the shared server. Extending an existing LAN share also requires approval. The marked Mac demo uses an isolated forwarding mode.

The daemon compares the complete mapping of project IDs to session IDs in the private runtime directory with the ready server. When adding projects on the same interface, approved connections can stay open if all existing session IDs remain and the new ones are approved. New connections require a fully confirmed selection. Revocation or a network change closes affected connections. ScopeFS ignores older versions' data-directory files for this decision. A local CLI session alone cannot enable LAN access.

The TCP forwarder accepts up to 64 connections from the directly connected subnet, with a limit of 16 per device. A device that disappears without disconnecting frees its slot after about two minutes. There is no lockout after repeated incorrect passwords. Use the generated passwords or similarly long ones for LAN shares. Samba requires authentication and encrypted SMB 3 and sees the forwarder's local address.

mDNS advertises the service name, address and port. ScopeFS identifies a network only by interface name, address and prefix. A private IP address cannot establish that the network is trustworthy. **Stop sharing before changing networks.** Stop any manually launched servers with custom bind addresses separately.

The package sets `CAP_NET_BIND_SERVICE` only on `/usr/lib/scopefs/bind445`. Local users can use this helper to bind an available TCP port 445 on `127.0.0.1` or a specific private IPv4 address. Take particular care to verify server identity on machines with untrusted local accounts. The Linux helper returns the bound socket and exits. Neither Samba nor the Rust network service receives additional capabilities. ScopeFS leaves occupied ports alone.
