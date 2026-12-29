# ScopeFS entwickeln

Alle Befehle im Wurzelverzeichnis eines Quell-Checkouts ausführen. Die folgenden Beispiele sind für Wegwerfdaten bestimmt. Die [Pakete](../README.md) richten keine Beispielprojekte ein.

## CLI und isolierte Demo

Vorausgesetzt sind der laufende Benutzerdienst und ein mit `scripts/test-image` gebautes lokales Image. Die Bauanleitung folgt unten.

```bash
umask 077
demo=$(mktemp -d)
scripts/fixture "$demo/project"
jq --arg root "$demo/project" '.source=$root' tests/demo-profile.json > "$demo/profile.json"
scopefsctl profile import "$demo/profile.json"
scopefsctl profile list --json
scopefsctl profile export "PHP Coding" > "$demo/export.json"
scopefsctl explain "PHP Coding" /src/Protected.php --operation write # Exitcode 3
m=$(scopefsctl mount "PHP Coding" --confirm-direct --print-path)
scopefsctl status --json
export SCOPEFS_TEST_IMAGE=localhost/scopefs-test:1
scripts/agent "$m" sh -ec 'ls -A; cat composer.json; echo probe >src/probe; test ! -e .env'
scopefsctl revoke "PHP Coding"
scopefsctl cleanup "PHP Coding"
scopefsctl audit "PHP Coding" --limit 20
```

Der Containerstarter benötigt jq und Podman sowie einen aktiven Mount der installierten Dienstversion. Ein Import mit bestehendem Namen scheitert. Exportdateien enthalten den privaten Quellpfad. `profile delete NAME` löscht Konfiguration und zugehörige Ereignisse. `audit NAME --clear` löscht nur das Protokoll. Erfolgreiche Befehle liefern 0, ungültige Eingaben 2, verweigerte Erklärungen 3, ein nicht erreichbarer Dienst 4 und Konflikte 5. Sonstige Fehler liefern 1. `--json` schreibt kompakte Ergebnisse auf stdout. [IPC und Datenmodell](ipc.md) beschreiben weitere Verwaltungsfunktionen.

## Build und Tests

Auf Ubuntu 24.04 amd64 mit aktivierten Updates und Universe installieren.

```sh
sudo apt install build-essential debhelper dpkg-dev cmake ninja-build pkg-config qt6-base-dev qt6-l10n-tools libxcb1-dev libsqlite3-dev rustc-1.91 cargo-1.91 lintian desktop-file-utils systemd jq fuse3 fonts-dejavu-core
make bootstrap
make build
make test
make package
make verify-package
QT_QPA_PLATFORM=offscreen QT_SCALE_FACTOR=1.5 build/desktop-test
```

Rust 1.91.1, Cargo.lock und die native Linux-Anbindung von fuser 0.16 werden verwendet. Das Makefile bevorzugt /usr/lib/rust-1.91/bin. Nur bootstrap benötigt das Netz für Cargo. Der Paketbau erfolgt mit --frozen. Ein separater Builder benötigt den vorbereiteten Cache. Die Qt-Tests laufen offscreen. `make run` trennt Entwicklungsdaten per XDG. `make clean` entfernt generierte Builddateien. Fremdlizenzen stehen im Paket unter /usr/share/doc/scopefs/THIRD-PARTY.txt.gz.

`scopefs-qa` führt die Integrationstests aus. `scopefs-tools` erzeugt das Manjaro-Quellarchiv und die Lizenzübersicht und prüft Datenbankmigrationen. Beide Programme bleiben auf dem Build- oder Testsystem. Für die Standardeinrichtung und die Freigaben nutzt ScopeFS Rust. Die Qt-Oberfläche und der kleine Porthelfer verwenden C++.

Für eine paketfreie Prüfung auf einem frischen Linux-System mit FUSE 3 und vorbereitetem Cargo-Cache `SCOPEFS_TEST_VM=1 scripts/test-source` aufrufen. Der Test verwendet private XDG-Verzeichnisse, echte FUSE-Ansichten und beim Qt-Gruppentest simulierte Servermeldungen. Die [CI](../.github/workflows/linux.yml) führt diese Prüfung in einem Wegwerfsystem aus. Der vollständige SMB-Lauf prüft zusätzlich echte verschlüsselte Verbindungen und die Trennung der Konten. Die Standardlast beträgt zweimal 3.000 Dateien. Mit `SCOPEFS_STRESS_FILES=10000` oder `50000` lässt sie sich erhöhen.

Die vollständige Abnahme läuft als gewöhnlicher Benutzer in einer leeren Wegwerf-VM. Dort Podman, uidmap, slirp4netns, fuse-overlayfs, busybox-static, jq, smbclient, libqt6test6 und eine laufende grafische Sitzung bereitstellen. Auf dem Builder `c++ -O2 -static tests/hold.cpp -o build/hold` ausführen und `build/hold`, `build/desktop-test`, `build/scopefs-qa`, `build/scopefs-tools`, `scripts/`, `tests/`, `samba/` und das geprüfte DEB in die VM übertragen. Das kleine Image entsteht lokal aus BusyBox und dem Testprogramm, ohne Registry.

```sh
scripts/test-image build/hold
export SCOPEFS_TEST_IMAGE=localhost/scopefs-test:1
SCOPEFS_TEST_VM=1 scripts/vm-test ./dist/scopefs_0.1.0-34_amd64.deb
```

Für den ergänzenden LAN-Test in einer leeren Wegwerf-VM mit dem installierten Paket, laufendem Server, `iproute2` und freiem Testnetz `SCOPEFS_TEST_VM=1 scripts/test-lan` ausführen. Er verwendet ein temporäres veth-Paar und einen eigenen Netzwerk-Namensraum. Der Test prüft Auswahl, Konflikte auf Port 445, mDNS, Kontentrennung und das Schließen bestehender Verbindungen.

Das Skript `scripts/vm-test` prüft den Paketstand, stoppt absichtlich den Dienst, testet einen Absturz und verwendet temporär ein tmpfs für F04. Es benötigt ein frisches Benutzerkonto ohne ScopeFS-Daten oder vorgebautes Samba-Image. `scripts/test-first-launch` prüft die automatische Einrichtung durch die installierte Oberfläche sowie die Wiederverwendung des Images. Für die isolierte Demo mit bestehendem Dienst `make test-integration` oder `scripts/demo` ausführen. Ohne SCOPEFS_VM_FIXTURE=1 wird der privilegierte Teil der Unter-Mount-Fixture ausgelassen. Die Demo verwendet eindeutige Profilnamen. Das Image muss die in scripts/test-image definierten Programme enthalten. Für die lokale QEMU-VM siehe [VM-Anleitung](vm.md).

## Übersetzungen pflegen

Die Oberfläche verwendet Qt Linguist. Neue Texte im C++-Code mit `tr()` markieren und `scripts/update-translations` ausführen. Qt 6 stellt das Werkzeug auf Ubuntu über `qt6-l10n-tools` und auf Manjaro über `qt6-tools` bereit. Über `LUPDATE` lässt sich ein anderer Pfad zu `lupdate` angeben.

- [scopefs_en.ts](../i18n/scopefs_en.ts) enthält die englischen Übersetzungen. Deutsch ist die Quellsprache. [scopefs_de.ts](../i18n/scopefs_de.ts) enthält dafür die deutschen Einzahl- und Mehrzahlformen. CMake kompiliert beide Kataloge und bettet sie in die Oberfläche ein.
- [messages.en.json](../i18n/messages.en.json) enthält die englischen Entsprechungen der deutschen Dienstmeldungen für die Oberfläche und `scopefsctl`. Platzhalter `{}` markieren variable Angaben wie Pfade. Ihre Reihenfolge muss erhalten bleiben.
- Die CLI folgt `LC_ALL`, `LC_MESSAGES` und `LANG` in dieser Reihenfolge. Zum Beispiel schaltet `LC_ALL=en_US.UTF-8 scopefsctl status` die CLI-Diagnosen auf Englisch. Befehle, Fehlercodes und die JSON-Daten bleiben unverändert.
