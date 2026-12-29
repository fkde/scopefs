# ScopeFS v0.1.0 · Vorabversion / Pre-release

## Deutsch

ScopeFS stellt einem separat isolierten Coding-Agenten eine gefilterte Ansicht eines Linux-Projekts bereit. Lege pro Datei oder Ordner fest, was sichtbar, lesbar, beschreibbar, neu anlegbar oder löschbar ist. Prüfe das Ergebnis in der Agentenansicht, bevor du die Freigabe einschaltest.

- Deutsche und englische Qt-Oberfläche mit Voll- und Minimalansicht, CLI und lokalem Benutzerdienst.
- Lokale FUSE-Ansichten und optional verschlüsseltes SMB 3 mit getrennten Projektkonten. Neue Freigaben starten lokal. LAN erfordert die ausdrückliche Auswahl eines privaten IPv4-Netzes.
- Ausschlüsse gelten unabhängig von der Groß- und Kleinschreibung. Exakte Pfadrechte bleiben getrennt. Bestehende Profile behalten ihre Muster. Bei Bedarf `**/id_rsa`, `**/*.p12` und `**/.npmrc` ergänzen. Neue Projekte und Importe erhalten diese Muster automatisch.

### Installation

Paketstand **0.1.0-34** für Manjaro x86_64 und Ubuntu 24.04 LTS amd64. Benötigt werden eine systemd-Benutzersitzung, FUSE 3, `openat2` und für SMB rootless Podman mit Sub-UIDs und Sub-GIDs, Internet beim ersten Imagebau und ein freier TCP-Port 445.

Lade das passende Paket, `.sig`, `.sha256` und `scopefs-signing-key.asc` aus den Anhängen. [Signatur und Prüfsumme kontrollieren](https://github.com/fkde/scopefs/blob/v0.1.0/README.md#download-und-prüfung). Den Fingerabdruck über einen unabhängigen Kanal bestätigen.

```text
88D8 411A 2C91 0E50 4DEB  59C7 B747 5A3E A7CB 8913
```

- **Manjaro** – `sudo pacman -U ./scopefs-0.1.0-34-x86_64.pkg.tar.zst` ausführen und ScopeFS über das Anwendungsmenü öffnen. Die Ersteinrichtung baut Samba lokal und aktiviert die Benutzerdienste.
- **Ubuntu** – `sudo apt install ./scopefs_0.1.0-34_amd64.deb podman uidmap slirp4netns fuse-overlayfs python3-zeroconf python3-ifaddr` ausführen. Anschließend die [Schritte für Image und Dienste](https://github.com/fkde/scopefs/blob/v0.1.0/README.md#ubuntu-2404-lts) als Desktop-Benutzer ausführen.

### Grenzen

Kein unabhängiges Sicherheitsaudit. Zuerst eine entbehrliche Kopie verwenden. Direkte Schreibrechte verändern Originale. ScopeFS isoliert keine Prozesse und kann bereits gelesene Daten nicht zurückholen. Keine Symlinks, mehrfach verlinkten Dateien, Unter-Mounts oder Ordnerumbenennungen. Die Projektkonten nutzen einen gemeinsamen Samba-Server. Das persönliche Gesamtkonto bleibt beim Eigentümer. Sicherheitsupdates des lokalen Images erfordern einen Neubau. [Schutzgrenzen](https://github.com/fkde/scopefs/blob/v0.1.0/docs/security.md).

## English

ScopeFS gives an independently isolated coding agent a filtered Linux project view. Set visibility, read, write, create and delete permissions per path. Preview the result before enabling a share.

- German and English Qt desktop with full and minimal views, CLI and per-user service.
- Local FUSE mounts and optional encrypted SMB 3 with project accounts. Sharing starts locally. LAN access requires explicit selection of a private IPv4 network.
- Exclusions ignore case. Path grants remain exact. Existing lists are preserved. Add `**/id_rsa`, `**/*.p12` and `**/.npmrc` to older profiles as needed. New projects and imports include them by default.

### Installation on Linux

Package revision **0.1.0-34** requires a systemd user session, FUSE 3 and `openat2`. SMB needs rootless Podman with subordinate UID/GID ranges, internet access for the first image build and an available TCP port 445.

Download the package, its `.sig` and `.sha256` files and `scopefs-signing-key.asc`. Independently confirm the fingerprint above. Select your package in the [verification commands](https://github.com/fkde/scopefs/blob/v0.1.0/README.md#download-und-prüfung). Only proceed after the signature and checksum both pass.

**Manjaro x86_64** – Run `sudo pacman -U ./scopefs-0.1.0-34-x86_64.pkg.tar.zst` and open ScopeFS from the application menu. First launch builds Samba locally and enables both user services.

**Ubuntu 24.04 LTS amd64** – Run the following in a desktop terminal.

```sh
sudo apt install ./scopefs_0.1.0-34_amd64.deb podman uidmap slirp4netns fuse-overlayfs python3-zeroconf python3-ifaddr
systemctl --user daemon-reload
podman build --pull=always --no-cache -t localhost/scopefs-samba:1 /usr/share/scopefs/samba
systemctl --user enable --now scopefsd.service scopefs-platform.service
scopefsctl doctor
scopefs
```

### Limitations

This pre-release has not had an independent security audit. Start with a disposable copy. Direct writes modify originals. ScopeFS does not isolate processes or retract data already read. Symlinks, multiply linked files, nested mounts and directory renames are unsupported. Project accounts share a Samba server. Keep the all-projects account private. Rebuild the local image for security updates.
