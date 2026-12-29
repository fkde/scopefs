# ScopeFS

ScopeFS gibt einem **separat isolierten Coding-Agenten** eine gefilterte Ansicht eines lokalen Linux-Projekts. Du kannst zum Beispiel `src/` zur Bearbeitung freigeben, `docs/` nur lesbar machen und Zugangsdaten ausblenden. Die Agentenansicht zeigt vor dem Einschalten, welche Dateien sichtbar sind.

**v0.1.0 · Vorabversion · Paketstand 0.1.0-34** für Manjaro x86_64 und Ubuntu 24.04 LTS amd64. [Download](https://github.com/fkde/scopefs/releases/tag/v0.1.0) · [Schutzgrenzen](docs/security.md) · [Sicherheitsmeldungen](SECURITY.md) · [MIT-Lizenz](LICENSE)

![Dateibaum mit Rechten und ausgeschlossenen Dateien](docs/screenshots/files.png)

> **English** — ScopeFS exposes a filtered FUSE view of a Linux project to an independently isolated agent. Set permissions per path, preview what the agent can see and optionally share the view over encrypted SMB 3. Shares start locally. LAN access requires explicit confirmation. The UI supports English and German. Direct writes change original files. This pre-release has not had an independent security audit. [English installation and limitations](docs/release-v0.1.0.md#english).

## Vor dem ersten Start

- **Isolation separat einrichten.** Ein Agent mit Zugriff auf das ursprüngliche Projekt, dein Benutzerkonto oder den Steuer-Socket kann den Filter umgehen. Gib ihm nur die gefilterte Ansicht oder sein eigenes Projektkonto.
- **Mit einer Kopie beginnen.** Schreibzugriffe ändern die Originaldateien sofort. Ein Widerruf entzieht bereits gelesene Daten nicht. Es gab kein unabhängiges Sicherheitsaudit.
- **Linux-Desktop vorbereiten.** Du brauchst eine systemd-Benutzersitzung, FUSE 3, einen Kernel mit `openat2` und für SMB rootless Podman mit zugewiesenen Sub-UIDs und Sub-GIDs. Der erste Imagebau braucht Internet. Der lokale TCP-Port 445 muss für den gemeinsamen SMB-Server frei sein.

## Download und Prüfung

Lade unter [GitHub Releases](https://github.com/fkde/scopefs/releases/tag/v0.1.0) das Paket für dein System, die gleichnamigen Dateien mit den Endungen `.sig` und `.sha256` sowie `scopefs-signing-key.asc` in einen eigenen Ordner. Öffne dort ein Terminal. Du benötigst GnuPG und die GNU-Prüfsummenwerkzeuge.

| System | Paket |
| --- | --- |
| Ubuntu 24.04 LTS amd64 | `scopefs_0.1.0-34_amd64.deb` |
| Manjaro x86_64 | `scopefs-0.1.0-34-x86_64.pkg.tar.zst` |

Vergleiche den Fingerabdruck des Projektschlüssels mit einem unabhängig bestätigten Wert. Ein Schlüssel aus demselben Download allein belegt die Identität des Herausgebers nicht.

```text
88D8 411A 2C91 0E50 4DEB  59C7 B747 5A3E A7CB 8913
```

Wähle die passende Zeile für `pkg`. Die Prüfung verwendet einen leeren, temporären Schlüsselbund und akzeptiert genau einen Primärschlüssel. Nur bei **Prüfung erfolgreich** fortfahren.

```bash
pkg=scopefs_0.1.0-34_amd64.deb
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
  echo "Prüfung erfolgreich"
)
```

Bei einer Abweichung die Installation abbrechen. Vor einem Update laufende Arbeiten beenden, alle Freigaben deaktivieren, lokale Mounts widerrufen und ScopeFS über das Statusmenü beenden. Beide Benutzerdienste stoppen.

### Ubuntu 24.04 LTS

```bash
sudo apt install ./scopefs_0.1.0-34_amd64.deb podman uidmap slirp4netns fuse-overlayfs python3-zeroconf python3-ifaddr
systemctl --user daemon-reload
podman build --pull=always --no-cache -t localhost/scopefs-samba:1 /usr/share/scopefs/samba
systemctl --user enable --now scopefsd.service scopefs-platform.service
scopefsctl doctor
scopefs
```

Führe Podman und ScopeFS als angemeldeter Benutzer aus. Für lokale CLI-Ansichten ohne SMB genügt der Dienst `scopefsd.service`.

### Manjaro

```bash
sudo pacman -U ./scopefs-0.1.0-34-x86_64.pkg.tar.zst
```

Öffne **ScopeFS** im Anwendungsmenü. Die Ersteinrichtung baut Samba im persönlichen Podman-Speicher und aktiviert die Benutzerdienste. [Manjaro-Anleitung und Pacman-Schlüsselbund](docs/manjaro.md).

## Erstes Projekt

1. Klicke neben **Ordner** auf **Plus**, wähle einen Projektordner und prüfe das [Ignorefile](docs/volumes.md#ignorefile). Bei einem neuen Konto ist die Projektliste leer.
2. Vergib unter **Dateien** die Rechte pro Zeile. **Löschen und Verschieben** wird separat vergeben. Für mehrere Einträge nutze die Kästchen und **Rechte ändern**.
3. Kontrolliere die **Agentenansicht** und schalte das Projekt links ein. Kopiere die SMB-Adresse oben rechts. Das zugehörige Konto findest du unter **Einstellungen → Zugangsdaten**. Das Konto **Alle Projekte** ist ausschließlich für den Eigentümer bestimmt.
4. Wähle nur bei Bedarf unter **Netzwerk …** ein vertrauenswürdiges [privates IPv4-Netz](docs/volumes.md#lan). Die Auswahl gilt für alle aktiven Projekte.
5. Schalte einzelne Projekte wieder aus oder beende mit **Strg+Umschalt+D** alle SMB-Freigaben. Lokale CLI-Ansichten bleiben erhalten.

Ausschlüsse ignorieren Groß- und Kleinschreibung. `.env*` sperrt auch `.ENV.local`. Explizite Pfadrechte bleiben exakt. Neue Projekte und Importe erhalten zusätzlich `id_rsa`, `*.p12` und `.npmrc`. Ergänze diese drei Muster bei bestehenden Projekten bei Bedarf manuell.

Unter **Einstellungen → Darstellung** wählst du die Sprache, das Farbschema und die Ansicht. Die Minimalansicht schaltet Freigaben ohne Dateibaum.

![Minimalansicht mit einer lokalen Freigabe](docs/screenshots/minimal.png)

[Bedienung](docs/volumes.md) · [CLI und IPC](docs/ipc.md) · [Build und Tests](docs/build.md) · [Release Notes](docs/release-v0.1.0.md)

## Diagnose und Entfernung

`scopefsctl doctor` und `journalctl --user -u scopefsd -u scopefs-platform` zeigen Startprobleme. Bei Mountfehlern niemals ersatzweise den Quellordner einbinden. Für Sicherheitsupdates des lokalen Samba-Images siehe [Betrieb](docs/volumes.md#betrieb).

Schließe Clients und ScopeFS, widerrufe Freigaben und beende Container, die eine Ansicht nutzen. Prüfe mit `scopefsctl status --json` und `findmnt -t fuse.scopefs`, dass keine Mounts mehr aktiv sind.

```bash
systemctl --user disable --now scopefs-platform.service scopefsd.service
sudo apt purge scopefs  # Ubuntu
# sudo pacman -R scopefs  # Manjaro
systemctl --user daemon-reload
```

Projekte, Profile, persönliche Einstellungen und lokale Containerimages bleiben erhalten.

## Lizenzen

ScopeFS steht unter der [MIT-Lizenz](LICENSE). Die Oberfläche bindet die Qt-6-Systembibliotheken dynamisch unter LGPLv3 ein. Die [Schriften](desktop/fonts/README.md) stehen unter SIL OFL 1.1. Das Paket enthält die Hinweise und Lizenztexte für Qt, Rust-Abhängigkeiten und Schriften in `/usr/share/doc/scopefs/THIRD-PARTY.txt` oder der komprimierten Datei `THIRD-PARTY.txt.gz`. Das Ubuntu-Image mit Samba wird lokal gebaut und separat gepflegt.
