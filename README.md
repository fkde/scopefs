# ScopeFS

Give a coding agent access to the files it needs in a Linux project. For example, let it edit `src/`, read `docs/` and leave credentials out of view. **Agent view** shows which files the agent will see before you share anything.

ScopeFS creates a filtered filesystem with FUSE. Use it locally or share it over encrypted SMB 3. The desktop supports English and German. The optional CLI uses the same per-user service.

**v0.1.0 pre-release** · [Releases](https://github.com/fkde/scopefs/releases) · [Security model](docs/security.md) · [Report a vulnerability](SECURITY.md) · [MIT license](LICENSE)

![Files view for Website with edit access to src, read access to docs and three excluded entries](docs/screenshots/files.png)

<details>
<summary>See the same project in Agent view</summary>

The agent can see 12 of the 20 files. The ignore file hides `.env.local`, `.git/` and `node_modules/` along with their contents.

![Agent view for Website showing the visible files and their permissions](docs/screenshots/agent-view.png)

</details>

## Before you start

- **Isolate the agent separately.** An agent that can reach the original directory, your user account or the control socket can bypass the filter. Give it only the filtered mount or its own project account.
- **Start with a disposable copy.** Direct writes change the original files immediately. Revoking access cannot take back data already read. This pre-release has had no independent security audit.
- Use a Linux desktop with a systemd user session, FUSE 3 and `openat2`. Local sharing needs rootless Podman with subordinate user and group IDs, internet access for the first setup and a free TCP port 445. [Setup and updates](docs/volumes.md#setup-and-updates)

## Download and verify

Use the files in your field test bundle or get them from [GitHub Releases](https://github.com/fkde/scopefs/releases). Keep the package, its `.sig` and `.sha256` files and `scopefs-signing-key.asc` together.

| Linux distribution | Package |
| --- | --- |
| Ubuntu 24.04 LTS amd64 | `scopefs_0.1.0-34_amd64.deb` |
| Debian 13 (Trixie) amd64 | `scopefs_0.1.0-34+deb13u1_amd64.deb` |
| Manjaro x86_64 | `scopefs-0.1.0-34-x86_64.pkg.tar.zst` |

Choose the DEB built for your distribution. Ubuntu and Debian use different Qt package names. Debian 12 is unsupported.

Confirm the signing key fingerprint through an independent channel. The key in the download alone cannot establish the publisher's identity.

```text
88D8 411A 2C91 0E50 4DEB  59C7 B747 5A3E A7CB 8913
```

Open a terminal in the download folder. Choose the `pkg` line for your system. The check uses a temporary GnuPG keyring and the GNU checksum tools. Stop if it does not print **Verification passed**.

```bash
pkg=scopefs_0.1.0-34_amd64.deb  # Ubuntu 24.04
# pkg=scopefs_0.1.0-34+deb13u1_amd64.deb  # Debian 13
# pkg=scopefs-0.1.0-34-x86_64.pkg.tar.zst

(
  set -euo pipefail
  GNUPGHOME=$(mktemp -d)
  export GNUPGHOME
  trap 'rm -rf -- "$GNUPGHOME"' EXIT
  gpg --batch --import scopefs-signing-key.asc
  key=$(gpg --batch --with-colons --list-keys | awk -F: '$1=="pub"{p=1} $1=="fpr" && p{print $10; p=0}')
  test "$key" = 88D8411A2C910E504DEB59C7B7475A3EA7CB8913
  gpg --batch --verify "$pkg.sig" "$pkg"
  sha256sum "$pkg" | cmp - "$pkg.sha256"
  echo "Verification passed"
)
```

## Install and open ScopeFS

If you are upgrading, finish any work in progress, revoke shares and local mounts, quit ScopeFS from the tray and stop both services with `systemctl --user stop scopefs-platform scopefsd`.

### Ubuntu 24.04 LTS

```bash
sudo apt install ./scopefs_0.1.0-34_amd64.deb
```

### Debian 13 (Trixie)

```bash
sudo apt install ./scopefs_0.1.0-34+deb13u1_amd64.deb
```

### Manjaro

```bash
sudo pacman -U ./scopefs-0.1.0-34-x86_64.pkg.tar.zst
```

If Pacman asks for a trusted key, follow the [Manjaro instructions](docs/manjaro.md).

### First launch

Open **ScopeFS** from your application menu. The package manager installs the dependencies. ScopeFS builds its local Samba image and enables both user services automatically. The first launch can take several minutes. Subsequent launches reuse the image. A fresh account starts with an empty project list. You can close the terminal after installation.

## Share your first project

1. Click **+** beside **Folders** and select a copy of a project. Review the [Ignore file](docs/volumes.md#ignore-file).
2. In **Files**, set permissions for each path. **Delete and move** is a separate permission. To edit several entries, select their checkboxes and choose **Change permissions**.
3. Check **Agent view**, then turn on the project in the sidebar. Copy its SMB address from the top right. Under **Settings → Credentials**, choose the matching project account. Keep **All projects** for yourself.
4. Sharing starts locally. To allow other devices, select a trusted [private IPv4 network](docs/volumes.md#lan) under **Network …**. This applies to all active shares.
5. Turn off individual projects or press **Ctrl+Shift+D** to stop all SMB shares. Local CLI mounts stay active.

Exclusions ignore case, so `.env*` also blocks `.ENV.local`. Explicit path permissions remain case-sensitive. New projects and imports include `**/id_rsa`, `**/*.p12` and `**/.npmrc`. Add these patterns manually to existing profiles if needed.

## Manage shares in Minimal view

<img align="left" width="36%" src="docs/screenshots/minimal.png" alt="Minimal view with Website shared locally, actions for Mobile app and Design kit selected for setup">

Open [**Settings → Appearance**](docs/volumes.md#switch-views), set **View** to **Minimal** and select **Back**. Use the gear beside **+** to change the view, language or theme.

Use the switch beside a project to start or stop sharing. **Local only** means other computers cannot connect.

Hover over an inactive project to edit its ignore file, rename it or remove it from ScopeFS.

For a project marked **New**, select **Set permissions** to open the file tree in Full view. Sharing stays off until you turn it on.

<br clear="left">

## Troubleshooting and removal

Run `scopefsctl doctor` and check `journalctl --user -u scopefsd -u scopefs-platform` for startup errors. If a mount fails, never substitute the original project directory. See [Setup and updates](docs/volumes.md#setup-and-updates) for Samba security updates.

Before removal, close clients, stop containers using the views, revoke shares and mounts, then quit ScopeFS. Confirm that `scopefsctl status --json` returns `[]` and `findmnt -rn -t fuse.scopefs` lists no mounts. Uncomment the removal command for your distribution.

```bash
systemctl --user disable --now scopefs-platform.service scopefsd.service
# sudo apt purge scopefs  # Ubuntu or Debian
# sudo pacman -R scopefs  # Manjaro
systemctl --user daemon-reload
```

Projects, profiles, preferences and local container images remain on your system.

## Documentation and licenses

[Desktop guide](docs/volumes.md) · [CLI and IPC](docs/ipc.md) · [Build and test](docs/build.md) · [Manjaro](docs/manjaro.md)

ScopeFS uses the [MIT license](LICENSE). The desktop dynamically links to the system Qt 6 libraries under LGPLv3. The bundled [fonts](desktop/fonts/README.md) use the SIL Open Font License 1.1. See `/usr/share/doc/scopefs/THIRD-PARTY.txt` or its compressed `.gz` version for notices covering Qt, Rust dependencies and fonts. The Ubuntu-based Samba image is built and maintained locally.
