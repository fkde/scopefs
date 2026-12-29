# Ubuntu 24.04 in einer separaten VM auf dem Mac

Dieses Kapitel richtet sich an Entwickler, die den Paketstand 0.1.0-34 in einem leeren QEMU-Gast testen. Für die normale Linux-Installation gilt die [README](../README.md). Eine neue Installation hat keine vorbereiteten Projekte. Die Hilfsskripte für synthetische Projekte werden nur auf ausdrücklichen Aufruf im Testgast ausgeführt.

## Einrichtung

Verwende einen eigenen Checkout ohne vorhandene `.vm/`. Auf dem Mac benötigst du QEMU, hdiutil, OpenSSH, Expect und die Xcode Command Line Tools mit C++20. Die Starter kompilieren die Objective-C++-Helfer beim ersten Aufruf mit Clang und AppKit. Mit `macos/run self-test` kannst du sie vorab ohne VM und ohne Zugriff auf die Zwischenablage prüfen.

`scripts/vm-prepare` lädt ein Ubuntu-Cloud-Image und prüft dessen Prüfsumme über HTTPS. Der lokale Schlüssel unter `.vm/` und die virtuelle Platte dürfen nie veröffentlicht werden. Der Benutzer `demo` hat im Gast passwortloses sudo.

```bash
scripts/vm-prepare
scripts/vm-start window
```

In einem zweiten Terminal nach der Initialisierung `scripts/vm-ssh sudo bash -s < scripts/vm-desktop` ausführen. Dies richtet Openbox, GTK 3 und die automatische Anmeldung im Gast ein.

Die Testprogramme und das geprüfte DEB wie in [Build und Tests](build.md) auf Ubuntu 24.04 amd64 vorbereiten. Dort zusätzlich mit `build-essential`, `pkg-config`, `qt6-base-dev` und `libgtk-3-dev` die Demo-Helfer bauen.

```bash
scripts/vm-build-tools
build/vm-network --test
```

Die gebauten Dateien unter denselben Pfaden auf den Mac kopieren. Die folgenden Befehle auf dem Mac übertragen die benötigten Dateien in den Gast und starten die Tests.

```bash
COPYFILE_DISABLE=1 tar --no-xattrs -cf - scripts tests samba build/desktop-test build/hold \
  build/scopefs-qa build/vm-guest build/vm-clipboard dist/scopefs_0.1.0-34_amd64.deb |
  scripts/vm-ssh 'mkdir -p scopefs && cd scopefs && tar xf -'
scripts/vm-ssh 'cd scopefs && scripts/test-image build/hold'
scripts/vm-ssh 'cd scopefs && DISPLAY=:0 XAUTHORITY=$HOME/.Xauthority SCOPEFS_TEST_VM=1 SCOPEFS_TEST_IMAGE=localhost/scopefs-test:1 scripts/vm-test dist/scopefs_0.1.0-34_amd64.deb'
```

Der vollständige LAN-Test braucht eine separate Linux-VM ohne die Markierung `/etc/scopefs/mac-demo`. Der Upgrade-Test läuft ebenfalls getrennt. Er entfernt am Ende das Paket.

## Optionale Beispielprojekte

Nur für eine eigene Demo mit leerem Profilbestand ausführen. Diese Befehle legen zwei synthetische Projekte an und aktivieren deren Freigaben.

```bash
scripts/vm-ssh 'cd scopefs && scripts/vm-demo && scripts/vm-volumes && systemctl --user enable scopefsd && systemctl --user enable --now scopefs-platform'
scripts/vm-ssh sudo poweroff
```

Nach dem vollständigen Herunterfahren mit `touch .vm/offline .vm/shares` den Gastzugriff einschränken und die Portweiterleitung für den Mac aktivieren. Für den Finder vor dem nächsten Start das [private Netzwerk](#privates-netzwerk-der-demo) einrichten. Mit `scripts/vm-start window` wieder starten. `scripts/vm-start none` startet ohne Fenster.

Schalte das gewünschte Projekt links ein und kopiere die SMB-Adresse oben rechts, sobald sie bereitsteht. Wähle unter **Einstellungen → Zugangsdaten** das Projektkonto. Öffne im Finder **⌘K**, füge die Adresse ein und melde dich mit diesem Konto an. Das persönliche Konto **Alle Projekte** ist ausschließlich für den Eigentümer bestimmt. Für mehrere getrennte Agenten siehe [Konten](volumes.md#zugangsdaten-ändern).

### Privates Netzwerk der Demo

Du benötigst den aktiven Docker-Kontext `orbstack`, direkten Zugriff auf [OrbStack-Containeradressen](https://docs.orbstack.dev/docker/network), Unterstützung für Linux amd64 und den freien Containernamen `scopefs`. Auf dem Mac das statisch gelinkte `build/vm-network` aus dem Ubuntu-Bau als einziges Programm in ein lokales Image importieren und die Weiterleitung für diese Demo aktivieren.

```bash
scripts/vm-build-orb
touch .vm/orb
```

Das Image `localhost/scopefs-demo-forwarder:1` dient nur der Mac-Demo. Bei Änderungen am Weiterleiter den Import wiederholen. Die Datei `.vm/orb` aktiviert zusammen mit `.vm/offline` und `.vm/shares` das private Netzwerk für diese VM. Beim grafischen Start und bei `scripts/vm-start none` startet die VM ein eigenes privates Docker-Netz mit einem unprivilegierten TCP-Weiterleiter auf Port 445. Er transportiert verschlüsselte SMB-Daten zur QEMU-Weiterleitung und hat keinen Zugriff auf die Projektverzeichnisse oder Kontodateien. Er veröffentlicht keinen Mac-Port im LAN. Das Startskript räumt Container und Netz beim Beenden auf. Das Protokoll liegt in `.vm/orb.log`.

Beim Start ermittelt `scripts/vm-ip` die aktuelle IPv4-Adresse des Weiterleiters und prüft TCP 445. Der Startprozess übermittelt sie der markierten Demo. Auf einem regulären Linux-System hat diese Angabe keine Wirkung. Fehlt das private Netzwerk, zeigt ScopeFS einen Hinweis an und blendet die Finder-Adresse aus. Prüfe dann OrbStack und `.vm/orb.log`. Die interne Weiterleitung über Port 1445 ist keine Finder-Adresse. Bei einem Sonderport kann die Serveransicht den Kontakt zum bereits eingebundenen Volume verlieren.

## Text von Ubuntu auf den Mac kopieren

Im Projektordner aktiviert `macos/VM-Zwischenablage.command --autostart on` den automatischen Start für diese Demo. Der Helfer startet dann bei jedem grafischen Aufruf von `scripts/vm-start` und verbindet sich nach einem Gastneustart erneut. Bei `scripts/vm-start none` bleibt er aus. Für einen manuellen Start bei laufender VM [VM-Zwischenablage.command](../macos/VM-Zwischenablage.command) im Finder doppelklicken. Nach der Meldung **Aktiv** in Ubuntu auf **Kopieren** klicken oder Strg+C drücken. Am Mac mit ⌘V einfügen. Falls der Text schon vor dem Start kopiert wurde, in Ubuntu erneut kopieren.

Der Helfer überträgt neue Textkopien aller Programme der Demo bis 1 MiB über die lokale SSH-Verbindung. Er liest weder die vorhandene Mac-Zwischenablage noch die bisherige Auswahl in Ubuntu. Bilder, Dateien und reines Markieren mit der Maus sind ausgenommen. Kopierte Kennwörter können auf dem Mac von anderen Anwendungen gelesen werden. Der **Kopieren**-Button für Kennwörter kennzeichnet die Kopie als vertraulich. Der Helfer erkennt auch die bisherigen 32-stelligen Hex-Kennwörter. Er leert diesen Eintrag nach 30 Sekunden, sofern die Zwischenablage unverändert ist.

Die Übertragung endet beim Ausschalten der VM, mit Ctrl+C im Terminal des Helfers oder mit `macos/VM-Zwischenablage.command --stop` im Projektordner. Mit `macos/VM-Zwischenablage.command --autostart off` endet die laufende Übertragung und der automatische Start bleibt ausgeschaltet. Der Starter ruft im Gast den zuvor übertragenen GTK-Helfer `~/scopefs/build/vm-clipboard` auf. Der Selbsttest `macos/VM-Zwischenablage.command --test` verwendet auf beiden Systemen getrennte Test-Zwischenablagen.
