# Building and testing ScopeFS

Run commands from the root of a source checkout. Use disposable data for all examples. For a regular installation, follow the [README](../README.md). Installed packages start with an empty project list.

## Build the Ubuntu package

Use Ubuntu 24.04 LTS amd64 with updates and the Universe repository enabled. Leave `SCOPEFS_TEST_VM` unset on the build machine so package verification stops before the installation tests.

```sh
sudo apt install build-essential debhelper dpkg-dev cmake ninja-build pkg-config qt6-base-dev qt6-l10n-tools libxcb1-dev libsqlite3-dev rustc-1.91 cargo-1.91 lintian desktop-file-utils systemd jq fuse3 fonts-dejavu-core
make bootstrap
make build
make test
make package
make verify-package
QT_QPA_PLATFORM=offscreen QT_SCALE_FACTOR=1.5 build/desktop-test
```

The build uses Rust 1.91.1, the versions pinned in `Cargo.lock` and the native Linux backend of `fuser` 0.16. The Makefile prefers `/usr/lib/rust-1.91/bin`. Only `make bootstrap` needs network access for Cargo. Package builds use `--frozen`, so a separate builder needs a populated Cargo cache.

`make package` writes the DEB and its SHA-256 checksum to `dist/`. The package includes third-party notices in `/usr/share/doc/scopefs/THIRD-PARTY.txt.gz`. Qt tests run offscreen. Use `make run` to try the development build with separate XDG directories and `make clean` to remove generated files.

ScopeFS uses Rust for setup and sharing, and C++ for the Qt desktop app and the port helper. Two developer tools stay on the build or test machine.

- `scopefs-qa` runs integration tests.
- `scopefs-tools` creates the Manjaro source archive, generates third-party notices and checks database migrations.

## Build the Debian 13 package

Use Debian 13 (Trixie) amd64 and the source commit linked in the Debian section of the release notes. The original v0.1.0 tag predates this build. Debian and Ubuntu use different Qt package names, so build on the target distribution. Debian supplies a sufficiently recent Rust toolchain through `rustc-web` and `cargo-web`.

Run these commands from a checkout of the desired commit. They prepare a separate source tree, leaving Ubuntu's packaging metadata in the checkout unchanged.

```bash
set -euo pipefail
sudo apt install git build-essential debhelper dpkg-dev cmake ninja-build pkg-config qt6-base-dev qt6-l10n-tools libxcb1-dev libxkbcommon-dev libsqlite3-dev rustc-web cargo-web lintian desktop-file-utils systemd jq fuse3 fonts-dejavu-core ca-certificates xvfb xauth x11-utils openbox dbus-daemon
out=$(mktemp -d)
mkdir "$out/scopefs"
git archive HEAD | tar -xf - -C "$out/scopefs"
cd "$out/scopefs"
bash debian/prepare-trixie
make bootstrap
make package
make verify-package
ls -l "$out/scopefs/dist/"
```

Debian builds test window geometry under Xvfb with Openbox at 100% and 150% scaling. The clipboard test runs separately with Qt's offscreen backend. For a first-launch check in a fresh Debian desktop VM, install the resulting DEB with APT, then run `SCOPEFS_TEST_VM=1 scripts/test-first-launch` as the desktop user. The check starts the installed app, waits for both user services, validates the Samba configuration and checks image reuse.

## Test from source

On a fresh, disposable Linux system with FUSE 3 and a populated Cargo cache, run the following command as a regular user with read and write access to `/dev/fuse`.

```sh
SCOPEFS_TEST_VM=1 scripts/test-source
```

The [CI workflow](../.github/workflows/linux.yml) runs these checks without installing the package. They use private XDG directories and real FUSE mounts. The Qt test for multiple projects uses simulated server responses. The package tests below also exercise encrypted SMB connections and verify that project accounts stay separate.

## Test the installed package

**Use a fresh account in a disposable desktop VM.** Start with no ScopeFS data and no prebuilt Samba image. The test installs the package with sudo, stops the service, simulates a crash and temporarily mounts a tmpfs inside the test project. The first launch needs internet access to build the local Samba image. For QEMU on a Mac, follow the [VM guide](vm.md).

1. On the Ubuntu builder, run `c++ -O2 -static tests/hold.cpp -o build/hold` after packaging.
2. Copy `build/hold`, `build/desktop-test`, `build/scopefs-qa`, `build/scopefs-tools`, `scripts/`, `tests/`, `samba/` and the verified DEB to the VM. Keep their relative paths.
3. In the VM, install Podman, `uidmap`, `slirp4netns`, `fuse-overlayfs`, `busybox-static`, `jq`, `smbclient` and `libqt6test6`. Sign in to a graphical session as a regular user with sudo access.

Run these commands in the VM. The first command builds a small local test image from BusyBox and the test program without contacting a registry.

```sh
scripts/test-image build/hold
export SCOPEFS_TEST_IMAGE=localhost/scopefs-test:1
SCOPEFS_TEST_VM=1 scripts/vm-test ./dist/scopefs_0.1.0-34_amd64.deb
```

The suite runs `scripts/test-first-launch` to check automatic setup from the installed desktop app and verify that the next launch reuses the Samba image. The SMB stress test uses two concurrent readers with 3,000 files each. To increase the load, export `SCOPEFS_STRESS_FILES=10000` or `SCOPEFS_STRESS_FILES=50000` before running the suite.

### Additional VM tests

For the LAN test, use a disposable Linux VM without the `/etc/scopefs/mac-demo` marker. It needs the installed package, the running platform service, the local Samba image, `iproute2` and empty profile and session lists. The interface names `testlan` and `peer` and the test addresses in `192.168.77.0/24` and `192.168.78.2/32` must be available.

```sh
SCOPEFS_TEST_VM=1 scripts/test-lan
```

The test uses sudo to create a temporary virtual Ethernet pair and network namespace. It checks network selection, port 445 conflicts, mDNS, account isolation and termination of existing connections.

Run `SCOPEFS_TEST_VM=1 scripts/upgrade-test OLD.deb NEW.deb` in a separate disposable Ubuntu VM. The script installs an older package, verifies migration and the backup, then removes and purges ScopeFS. The default expects schema 1. For the historical package `0.1.0-1`, pass `--schema-2`. To test the original schema from SQL in a fresh data directory, pass `--fixture-v1` instead.

## Try the CLI with an isolated agent

Use a running installed user service, `jq`, rootless Podman and the local test image created with `scripts/test-image build/hold`. Use a test account without a profile named `PHP Coding`. Importing a duplicate name fails. Keep exported profiles private because they contain absolute source paths.

The example creates a temporary project and mounts it in direct mode. Writes change the files in that project immediately. The container launcher requires an active ScopeFS mount belonging to the current user. Never substitute the original source directory if mounting fails.

```bash
(
  set -euo pipefail
  umask 077
  demo=$(mktemp -d)
  scripts/fixture "$demo/project"
  jq --arg root "$demo/project" '.source=$root' tests/demo-profile.json > "$demo/profile.json"
  scopefsctl profile import "$demo/profile.json"
  scopefsctl profile list --json
  scopefsctl profile export "PHP Coding" > "$demo/export.json"
  scopefsctl explain "PHP Coding" /src/Protected.php --operation write || test "$?" -eq 3
  m=$(scopefsctl mount "PHP Coding" --confirm-direct --print-path)
  scopefsctl status --json
  export SCOPEFS_TEST_IMAGE=localhost/scopefs-test:1
  scripts/agent "$m" sh -ec 'ls -A; cat composer.json; echo probe >src/probe; test ! -e .env'
  scopefsctl revoke "PHP Coding"
  scopefsctl cleanup "PHP Coding"
  scopefsctl audit "PHP Coding" --limit 20
)
```

The write check for `/src/Protected.php` should return 3. The example leaves the profile and audit events available for inspection. `scopefsctl profile delete NAME` deletes the configuration and its events. `scopefsctl audit NAME --clear` clears only the log.

| Exit code | Meaning |
| --- | --- |
| 0 | Success |
| 1 | Other error |
| 2 | Invalid input |
| 3 | The operation checked by `explain` is denied |
| 4 | Service unavailable |
| 5 | Conflict |

`--json` writes compact JSON to standard output. See [IPC and the data model](ipc.md) for additional management operations.

For the automated demo against an existing service, set `SCOPEFS_TEST_IMAGE=localhost/scopefs-test:1` in the environment and run `make test-integration` or `scripts/demo`. The demo uses unique profile names and expects the programs supplied by `scripts/test-image`. It skips the privileged nested mount test unless `SCOPEFS_VM_FIXTURE=1` is set in a disposable VM.

## Maintain translations

Mark new C++ interface strings with `tr()` and run `scripts/update-translations`. Qt provides `lupdate` in `qt6-l10n-tools` on Ubuntu and `qt6-tools` on Manjaro. Set `LUPDATE` to use another path.

- German is the source language. [scopefs_en.ts](../i18n/scopefs_en.ts) contains English translations and [scopefs_de.ts](../i18n/scopefs_de.ts) supplies German singular and plural forms. CMake compiles both Qt Linguist catalogs and embeds them in the desktop app.
- [messages.en.json](../i18n/messages.en.json) maps German service messages to English for the app and `scopefsctl`. Keep `{}` placeholders in their original order so paths and other values appear in the right places.
- The CLI checks `LC_ALL`, `LC_MESSAGES` and `LANG` in that order. Run `LC_ALL=en_US.UTF-8 scopefsctl status` for English diagnostics. Commands, error codes and JSON output stay the same.
