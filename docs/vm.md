# Test ScopeFS in an Ubuntu VM on a Mac

This guide uses a fresh Ubuntu 24.04 LTS amd64 guest in QEMU to test package `0.1.0-34`. For a regular Linux installation, follow the [README](../README.md). A new installation starts with no projects. Only the optional demo scripts create sample projects.

## Prepare the Mac and start QEMU

Use a separate checkout with no existing `.vm/` directory. Install QEMU and the Xcode Command Line Tools with C++20 support. You also need `hdiutil`, OpenSSH and Expect. On first use, the launchers compile the Objective-C++ helpers with Clang and AppKit. Run `macos/run self-test` to check the helpers without starting a VM or accessing the clipboard.

**Never publish the SSH key or virtual disk stored in `.vm/`.** The guest account `demo` has passwordless sudo access. The preparation script downloads an Ubuntu cloud image and verifies it against the checksum downloaded over HTTPS.

```bash
scripts/vm-prepare
scripts/vm-start window
```

Wait for the guest to finish initializing. In a second terminal on the Mac, run the following command to install Openbox and GTK 3 and enable automatic login in the guest.

```bash
scripts/vm-ssh sudo bash -s < scripts/vm-desktop
```

## Build and run the package tests

On an Ubuntu 24.04 amd64 builder, follow [Building and testing ScopeFS](build.md) to prepare the verified DEB, the test binaries and `build/hold`. Use `build-essential`, `pkg-config`, `qt6-base-dev` and `libgtk-3-dev` to build the additional demo helpers on the same machine.

```bash
scripts/vm-build-tools
build/vm-network --test
```

Copy the binaries and package to the Mac, preserving their paths under `build/` and `dist/`. Keep the guest online for the first launch so ScopeFS can build its Samba image. The test deliberately stops the service, simulates a crash and temporarily mounts a tmpfs. Use a fresh guest without existing ScopeFS data or a prebuilt Samba image.

Run these commands on the Mac to transfer the test files and start the suite.

```bash
COPYFILE_DISABLE=1 tar --no-xattrs -cf - scripts tests samba build/desktop-test build/hold \
  build/scopefs-qa build/scopefs-tools build/vm-guest build/vm-clipboard dist/scopefs_0.1.0-34_amd64.deb |
  scripts/vm-ssh 'mkdir -p scopefs && cd scopefs && tar xf -'
scripts/vm-ssh 'cd scopefs && scripts/test-image build/hold'
scripts/vm-ssh 'cd scopefs && DISPLAY=:0 XAUTHORITY=$HOME/.Xauthority SCOPEFS_TEST_VM=1 SCOPEFS_TEST_IMAGE=localhost/scopefs-test:1 scripts/vm-test dist/scopefs_0.1.0-34_amd64.deb'
```

The [LAN test](build.md#additional-vm-tests) needs a separate Linux VM without the `/etc/scopefs/mac-demo` marker. Run the upgrade test separately as well. It removes the package when finished.

## Optional sample projects

Use these commands only in a dedicated demo guest with no existing profiles. They create two sample projects, enable their shares and shut down the guest.

```bash
scripts/vm-ssh 'cd scopefs && scripts/vm-demo && scripts/vm-volumes && systemctl --user enable scopefsd && systemctl --user enable --now scopefs-platform'
scripts/vm-ssh sudo poweroff
```

Wait for QEMU to exit. On the Mac, run `touch .vm/offline .vm/shares` to restrict the guest’s network access and enable port forwarding to the Mac. For Finder access, set up the [private demo network](#private-demo-network) before restarting. Run `scripts/vm-start window` for a graphical session or `scripts/vm-start none` for a headless session.

### Private demo network

Use the active Docker context `orbstack` with direct access to [OrbStack container addresses](https://docs.orbstack.dev/docker/network) and support for Linux amd64. The container name `scopefs` must be available.

On the Mac, import the statically linked `build/vm-network` from the Ubuntu builder as the only program in a local image. Enable the forwarder for this demo.

```bash
scripts/vm-build-orb
touch .vm/orb
```

The image `localhost/scopefs-demo-forwarder:1` is specific to the Mac demo. Repeat the import after rebuilding the forwarder. With all three markers in place (`.vm/orb`, `.vm/offline` and `.vm/shares`), both graphical and headless launches create a private Docker network.

An unprivileged process listens on TCP port 445 inside this network and forwards encrypted SMB traffic to QEMU. It has no access to project directories or account files and exposes no Mac port to the LAN. The launcher removes the container and network on exit.

At startup, `scripts/vm-ip` finds the forwarder’s current IPv4 address and checks TCP port 445. The launcher sends the address to the marked guest. Regular Linux installations ignore it. If the private network is unavailable, ScopeFS displays a warning and hides the Finder address. Check OrbStack and `.vm/orb.log`. Use the address shown in ScopeFS. Port 1445 is for internal forwarding only. A custom port can cause Finder’s server view to lose track of an existing mount.

### Connect from Finder

1. In ScopeFS, turn on the project in the left pane. Copy its SMB address from the top right when it becomes available.
2. Select the project account under **Settings → Credentials**. Reserve the **All projects** account for the owner. See [Change credentials](volumes.md#change-credentials) for separate agent accounts.
3. In Finder, press **⌘K**, paste the address and sign in with the project account.

## Optional clipboard transfer from Ubuntu to the Mac

**Other Mac apps can read passwords you copy.** The helper forwards newly copied text of up to 1 MiB from any app in the demo over the local SSH connection. It ignores the existing Mac clipboard and the previous Ubuntu selection, as well as images, files and text selected without a copy action.

The password **Copy** button marks its content as confidential. The helper also recognizes legacy 32-character hexadecimal passwords. It clears these entries after 30 seconds if the clipboard is still unchanged.

- **Start manually.** With the VM running, double-click [VM-Zwischenablage.command](../macos/VM-Zwischenablage.command) in Finder. Wait for **Aktiv**, then click **Copy** in Ubuntu or press **Ctrl+C**. Paste on the Mac with **⌘V**. Copy again in Ubuntu if the text was already on the clipboard at startup.
- **Start automatically.** From the checkout root on the Mac, run `macos/VM-Zwischenablage.command --autostart on`. The helper starts with each graphical launch of `scripts/vm-start` and reconnects after a guest reboot. It stays off for `scripts/vm-start none`.
- **Stop the current transfer.** Shut down the VM, press **Ctrl+C** in the helper’s terminal or run `macos/VM-Zwischenablage.command --stop`. Use `macos/VM-Zwischenablage.command --autostart off` to stop the transfer and disable automatic startup.
- **Test the connection.** The launcher runs the GTK helper copied to `~/scopefs/build/vm-clipboard` in the guest. With the guest desktop running, `macos/VM-Zwischenablage.command --test` uses separate test clipboards on both systems.
