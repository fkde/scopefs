# ScopeFS on Manjaro

ScopeFS 0.1.0-34 targets Manjaro x86_64. It requires a systemd user session, FUSE 3 and rootless Podman. ScopeFS leaves the host's Samba configuration and firewall unchanged.

## Install

Follow the [signature and checksum instructions](../README.md#download-and-verify) with `pkg=scopefs-0.1.0-34-x86_64.pkg.tar.zst`. Before an upgrade, stop all shares, revoke local mounts, quit ScopeFS and stop both user services.

```sh
sudo pacman -U ./scopefs-0.1.0-34-x86_64.pkg.tar.zst
```

Pacman installs dependencies from your configured repositories and has its own keyring. If it requires a trusted key, independently confirm the fingerprint in the README first. Only then import and locally certify the project key in Pacman's keyring.

```sh
sudo pacman-key --add scopefs-signing-key.asc
sudo pacman-key --lsign-key 88D8411A2C910E504DEB59C7B7475A3EA7CB8913
```

Retry the installation. Keep signature checks enabled. If verification fails, stop and investigate the cause.

## First launch

Open **ScopeFS** from your application menu. It prepares sharing automatically. The first launch needs an internet connection and can take several minutes. A new user account starts with an empty project list. Follow the [first project guide](../README.md#share-your-first-project) with a disposable copy.

If your GNOME panel lacks a system tray, install the optional `gnome-shell-extension-appindicator` package, enable **AppIndicator and KStatusNotifierItem Support** in the extensions manager and restart ScopeFS. See [tray controls](volumes.md#tray-icon-and-keyboard-shortcuts).

## Troubleshooting

The desktop waits for the service and retries the diagnostic check when a component fails. Check the user journal and Podman setup in a terminal as the desktop user.

```sh
podman info
scopefsctl doctor
journalctl --user -u scopefsd -u scopefs-platform -n 40
getcap /usr/lib/scopefs/bind445
```

The port helper should have `cap_net_bind_service=ep`. Rootless Podman needs valid ranges in `/etc/subuid` and `/etc/subgid`. If they are missing, have the administrator assign them, then log out and back in. Run ScopeFS and Podman as your normal user.

To check a project without sharing or changing files, run `scopefsctl doctor "$HOME/Projects/My Project"`. Look for `"source_ok": true`. ScopeFS accepts a path inside a separately mounted Btrfs subvolume such as `@home`. For a nested bind mount, use the original path. Inspect the filesystem and mount root with `findmnt -T "$HOME/Projects/My Project" -o FSTYPE,TARGET,FSROOT`. If the project is accessible through two Btrfs mounts, the error lists both. Keep your entire home directory and the ScopeFS data directory out of shares.

## Removal

Close SMB clients and revoke shares and mounts before quitting ScopeFS. [Check for remaining mounts](../README.md#troubleshooting-and-removal), then run the following commands.

```sh
systemctl --user disable --now scopefs-platform.service scopefsd.service
sudo pacman -R scopefs
systemctl --user daemon-reload
```

User settings, projects and the local container image remain on disk.

## Build from source

On macOS or Linux with Rust 1.91 or later and the SQLite development files, use a clean checkout. Compare the first command's output with the SHA-256 value in the [PKGBUILD](../packaging/arch/PKGBUILD).

```sh
cargo run --locked -p scopefs-tools -- source --checksum
out=$(mktemp -d)
cargo run --locked -p scopefs-tools -- source "$out"
cp packaging/arch/PKGBUILD packaging/arch/scopefs.install "$out/"
echo "$out"
```

On Manjaro with `base-devel` installed, run `makepkg -s` in the output directory as a regular user. The recipe verifies the source archive, compiles Rust and Qt and runs the tests. The Samba image is built locally on first launch. See [setup and updates](volumes.md#setup-and-updates) for image maintenance.
