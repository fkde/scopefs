# Sharing projects in ScopeFS

A project consists of a source folder, exclusions and access rules. Active projects must have distinct, non-overlapping source folders. The CLI calls a project record a `profile`.

**Write access changes the original files immediately.** Start with a copy. Give an independently isolated agent only the filtered view or its own project account. Review the [security boundaries](security.md) before sharing.

[Share a project](#share-a-project) · [Change credentials](#change-credentials) · [Setup and updates](#setup-and-updates) · [LAN access](#lan) · [Connection checks](#check-the-connection)

## Switch views

Select the gear icon, then **Settings → Appearance → View**. In Minimal view the gear sits just left of the plus button. In Full view it is in the lower left. Choose a view and select **Back** or press **Esc**. ScopeFS remembers your choice across launches. Switching views keeps permissions and active shares intact.

- **Full** is the default. Set permissions, preview what the agent can see and review activity.
- **Minimal** shows shares in a narrow window. Use the switches to start and stop sharing. ScopeFS skips loading the file tree and counting files in this view.

New projects start with access blocked. Select **Set permissions** to open the project in Full view. You can switch back to Minimal after setup.

![Appearance settings with English, Minimal view and the dark color scheme selected](screenshots/appearance.png)

### Window controls

Use **Minimize**, **Maximize** or **Restore**, and **Close** in the upper right of the main window and dialogs. Double-click empty space at the top to toggle maximization or drag there to move the window. Drag edges or corners to resize. Minimizing a dialog also minimizes its main window.

At launch and when leaving Minimal view, Full view and Settings start at the smallest size that fits their controls. The minimum size depends on the content, font and available screen space. You can scroll on small screens.

ScopeFS remembers resizing and maximization for the session. Minimal and Full views keep separate sizes. Opening Settings from Full view keeps the current size. From Minimal view, the contents fade out, the window expands in one step and Settings fades in. **Back** or **Esc** reverses the transition and restores the previous size. To disable fading, select **Appearance → Reduce motion**.

## Share a project

1. Select the plus button next to **Folders** and add a project folder. Check the name and [ignore file](#ignore-file). Sharing stays off.
2. In **Files**, use the arrow on the right of a row to choose **No access**, **Read** or **Edit**. Grant **Delete and move** separately. To change several items, check their boxes and open **Change permissions**. Checking boxes alone leaves the rules unchanged.
3. Check **Agent view**. Turn on the switch to the left of the project name. You can turn on several switches in succession, even while Samba starts. In **Folders**, **Space** toggles the selected share.
4. Select a shared folder. Check the connection status in the upper right. Once the SMB address is ready, select the copy icon beside it to copy the full address. A check mark confirms the copy. For LAN access, choose a trusted private IPv4 network under **Network …** for all active projects. Select the appropriate account under **Settings → Credentials**. Keep the personal **All projects** account for yourself.
5. Turn off a project's switch to block access to that project. **Stop all shares** or **Ctrl+Shift+D** stops all SMB shares and leaves local CLI views open.

Hover over a project in either view to show its actions. Each icon acts on its own row even when another project is selected. Tooltips show the action above the project name. The switch shows status and whether clicking it will start or stop sharing. Select a project in the list before using keyboard shortcuts.

| Action | Shortcut | Effect |
| --- | --- | --- |
| Document with a minus sign | **Ctrl+I** | Open the ignore file. It is read-only while sharing. |
| Pencil | **F2** | Rename an inactive project. |
| Trash | **Delete** | Remove an inactive project from ScopeFS. After confirmation, ScopeFS deletes the project's rules, credentials and activity log. All project files stay in place. |

A local CLI view leaves the switch off. Select **Close local view** to close it. If mounting an additional folder fails, existing shares stay active. A successful mount alone does not confirm SMB availability. If the server fails to start, stop the affected shares or [restart Samba](#startup-and-availability) in **Credentials**.

### Check visibility and file counts

Hover over an item in **Files** or **Agent view** to see each permission, whether it is allowed and the rule that determines it. For excluded items, **Files** shows the matching pattern.

- **Total files** includes all files ScopeFS counted, even in collapsed and excluded folders. Folders themselves do not count.
- **In agent view** counts files the agent can list before you start sharing. Once the share is ready, the label changes to **Shared**. Visible filenames count even without read permission. Files under hidden or unlistable parent folders count only toward the total.
- **Incomplete** means ScopeFS had to skip items such as unsupported links or inaccessible subfolders.

ScopeFS recounts in the background when you switch folders or save rules or exclusions. After external changes, press **F5** to refresh the list and both counts.

### Set permissions

A checkbox selects an item for a group action. Selecting a folder includes unloaded and future descendants. A dash indicates a partial selection. The arrow on the right always opens permissions for that row alone.

- **Read** removes write, create and delete permissions.
- **Edit** allows reading, writing and creating.
- Both presets retain explicit restrictions on children. Use **Individual permissions** for custom rules across the selection. Exclusions always take precedence.

The menu shows which parent folders need additional permissions and asks for approval before changing them. **Write permission allows files to be emptied.** Saving through a replacement file requires [additional checks](security.md#file-operations).

Right-click or press **Enter** to open the menu for the selection. Changing exclusions clears the selection.

### Review activity

**Activity** shows administrative events in local time. While sharing, enable **Count file operations for this session** to count FUSE calls from all clients together. One file can generate multiple calls. Turning counting off or ending the session clears the counters.

## Tray icon and keyboard shortcuts

Click the ScopeFS tray icon to see active SMB shares. A green check mark indicates a ready share, even if no client is connected. Gray means no active shares. An orange exclamation mark indicates a problem.

- Choose a project in the menu. **Show project** opens it in ScopeFS. **Stop sharing** stops that share and rebuilds the shared SMB server. Clients using other shares may need to reconnect.
- Save open files before choosing **Stop all shares** or pressing **Ctrl+Shift+D** in the main window. Local CLI mounts stay open.
- With a supported tray, closing the window hides the app. **Open ScopeFS** or launching the app again brings it back. **Quit ScopeFS** closes the desktop app and tray icon. **Shares stay active until you stop them.**

GNOME requires the [AppIndicator and KStatusNotifierItem Support](https://extensions.gnome.org/extension/615/appindicator-support/) extension to be enabled or an equivalent integration. Without a supported tray, closing the window quits the app. Active shares appear again at the next launch.

To set up a system-wide shortcut, add a custom command in your desktop's keyboard settings. Assign `scopefsctl revoke-shares` to an unused key combination. It works even when the app is closed. ScopeFS reserves no system-wide shortcut.

## Change credentials

Select the gear icon to open **Appearance**, then select a project under **Credentials** on the left. You can copy credentials marked **Read-only**. Use **Back** or **Esc** to return to the folder list.

Before editing, close open files and turn off the project's switch. Disconnecting in your file manager leaves the server share active. Inactive projects remain **Editable** while others are shared. To edit **All projects**, stop all SMB shares.

- **Save** becomes available after a change. **Cancel** discards your edits. Saved credentials take effect the next time you share. The project, permissions and exclusions stay intact.
- Leave **Username** empty to use the default. The overview uses `owner`. Projects use `vol` followed by a number assigned on first share. Custom names must start with a–z and may contain up to 31 lowercase letters, digits, hyphens and underscores in total. System names and automatically assigned account names are reserved.
- Passwords can contain up to 96 UTF-8 bytes, including spaces. Empty passwords and control characters are prohibited. Use the randomly generated passwords for LAN sharing. Give **All projects** its own password to prevent a project login from granting access through your personal account.
- The address stays the same. Update any saved password when you next sign in.

To use one account for several projects, save the same custom username and password for each. If passwords differ, the existing assignment stays in place. **All projects** requires a separate name.

A shared login opens every active share assigned to it. Each project keeps its own permissions and exclusions. Use separate accounts and passwords for separate agents. To split a project from a shared account, stop sharing it and enter a different **Username** and a new password.

## Ignore file

Each project has its own **Ignore file**. Enter one pattern per line. A PHP project might use these additional patterns.

```gitignore
.env
.gitea/deploy.yaml
*.log
**/cache/*
/local.json
```

The editor supports a subset of [gitignore patterns](https://git-scm.com/docs/gitignore).

- Names without a slash match at any depth. A leading or internal slash anchors the pattern to the project root.
- `*` and `?` work within one path segment. `**` spans folder levels.
- A match blocks all descendants. A trailing slash also blocks files with the same name as a precaution.
- The editor discards blank lines and comments. Exceptions using `!` are disabled. Explicit permissions cannot override exclusions.

**Exclusions ignore case**, including in existing profiles. For example, `.env*` matches `.ENV` and `.Env.local`, and `*.log` matches `SERVER.LOG`. For non-ASCII letters, ScopeFS uses Unicode lowercase without normalization. Sequences such as `ß` and `ss` can remain distinct. With negated character classes, earlier matches stay blocked as a precaution. Exact path permissions remain case-sensitive. A permission on `/src` does not apply to `/Src`.

**Default exclusions** apply to new projects and imports. Updates preserve existing lists. Check the last three patterns in particular and add any missing ones to older profiles before sharing.

```gitignore
**/.env*
**/.git
**/.ssh
**/*.pem
**/*.key
**/id_rsa
**/*.p12
**/.npmrc
```

ScopeFS stores exclusions in its private database. You can view them while sharing, but editing is disabled. ScopeFS leaves the project's `.gitignore` untouched and never loads rules from a folder the agent can write to. **Apply** validates the list and updates the view. The main window has no draft mode.

## Setup and updates

On Ubuntu 24.04, Debian 13 or Manjaro, install the package for your distribution and open **ScopeFS** from the application menu. First launch automatically builds the local Samba image and enables both user services under your account. The initial build needs internet access to Docker Hub and the Ubuntu package repositories. If the image is missing or the build instructions change, ScopeFS rebuilds it at the next launch.

### Requirements

ScopeFS needs a systemd user session, FUSE 3, a kernel with `openat2` and rootless Podman with assigned subordinate UIDs and GIDs. The package manager installs the required programs. The local SMB server needs TCP port 445. Setup leaves your firewall and system-wide ID ranges unchanged.

### Samba image updates

The host package manager does not update the locally built image. To rebuild it early for security updates, stop all shares and quit ScopeFS. Run these commands to stop both user services and remove the unused image, then reopen ScopeFS.

```bash
systemctl --user stop scopefs-platform scopefsd
podman image rm localhost/scopefs-samba:1
```

The package includes the Containerfile and corresponding configuration files. An existing Samba installation stays unchanged. If the local image is missing and startup fails, ScopeFS shows **Error**. Check the user journal and `podman ps`. The filtered FUSE session may still be active. Turn off the project switch, fix the cause and turn sharing back on.

### Server modes and recovery

By default, the desktop app uses one shared rootless Samba container. Samba permissions separate project accounts within the filtered views. The server requires encrypted SMB 3.

For a separate local container per project, use [session.mount with samba=true](ipc.md). Each dedicated server uses the username `agent` and one of 32 reserved loopback ports from 24450 through 24481. For strict server separation, also disable the shared service.

The port range limits dedicated servers only. Switching to the shared server preserves existing account numbers and releases the previous dedicated port. Automatic names for new projects start at `vol24482`. The account stays associated with the same project ID after revocation.

After a clean shutdown, only explicitly shared, unchanged revisions resume locally. Ordinary CLI views stay off. After a crash or a failure to save a revocation, you must share the projects again. Revocation blocks new file access. Client copies and caches remain.

## Startup and availability

ScopeFS lets you copy an SMB address once the project shares and the shared SMB server report the same active sessions. After an interrupted VM startup, ScopeFS recognizes its own stopped server container marked for automatic removal and frees its name before restarting. Running containers and containers belonging to other applications remain untouched.

If confirmation is missing after 15 seconds, ScopeFS shows **Error**. Select **Settings → Credentials → Restart Samba** to restart the shared server. Project rules and passwords stay intact. If the problem persists, check `journalctl --user -u scopefs-platform -n 30`.

## LAN

The first share starts locally on the Linux computer. To enable LAN access, open **Network …** and select a private IPv4 network by interface, address and prefix. The selection applies to all active SMB projects. Each additional project needs explicit confirmation before it becomes available on the selected network. **This computer only** ends network access while keeping the local address available.

1. In **Settings → Credentials**, choose **All projects** for your personal read-only overview or select an active project. One project account can cover multiple selected projects.
2. Copy the **SMB address**, for example `smb://192.168.1.42/Example`. The Linux computer and clients on the same private network can use the same address. ScopeFS lists the username and password separately.
3. Open the address in your file manager and sign in with the displayed account. Close existing connections to the server before switching accounts. Network discovery may also list **ScopeFS**.
4. Turn off the project switch to block the project both locally and on the network. Closing the window leaves sessions active.

Without a suitable IPv4 address, ScopeFS stays available locally. Select the network again if you lose the selected address or restart the filesystem service. **Stop sharing before switching to an unfamiliar network.** Different networks can use the same addresses.

Automatic discovery uses mDNS. If a firewall is active, check TCP 445 from the local network and UDP 5353 for mDNS on the selected interface. Guest Wi-Fi with client isolation can block connections. Never set up router port forwarding for ScopeFS.

The server uses [Samba share ACLs](https://www.samba.org/samba/docs/current/man-html/sharesec.1.html) to restrict which shares each account can list. Invalid characters in share names are replaced. Name collisions can produce a name such as `Volume-24482`.

When you add a share, Samba reloads its configuration in the running process. Open files remain usable. Revoking or replacing a session rebuilds the shared server and disconnects existing clients.

### Check the connection

Access by IP address requires no name resolution. Automatic discovery via `scopefs.local` works when the network supports mDNS.

If another service occupies TCP 445, ScopeFS reports the problem and retries automatically. If only the LAN address is affected, local access stays available. For startup problems, check the following commands.

```bash
ss -ltn 'sport = :445'
getcap /usr/lib/scopefs/bind445
findmnt -T "$XDG_RUNTIME_DIR" -o TARGET,PROPAGATION
```

Only the small Linux helper that binds TCP 445 needs the package-provided capability `cap_net_bind_service=ep`. The shared container uses loopback port 1445 internally. The kernel must propagate mounts from the private runtime directory into the container. The usual propagation mode is `shared`.

The overview's local address is `smb://127.0.0.1/Volumes`. To retrieve its password in your own terminal, run `scopefs-platform --owner-password`. Keep this password private.

For the desktop app, use the bundled `scopefs-platform.service` user service without a manual `--bind`. Check any custom startup command in a systemd drop-in before switching. Servers started with a manual bind address operate independently of automatic sharing.
