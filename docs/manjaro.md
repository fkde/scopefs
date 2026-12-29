# ScopeFS auf Manjaro

ScopeFS 0.1.0-34 für Manjaro x86_64 benötigt eine systemd-Benutzersitzung, FUSE 3 und rootless Podman. ScopeFS ändert weder die Samba-Konfiguration des Rechners noch seine Firewall.

## Übertragen und installieren

Lade das Paket, Prüfsumme, Signatur und Projektschlüssel aus dem [Release](https://github.com/fkde/scopefs/releases/tag/v0.1.0) herunter. Folge der [Prüfanleitung](../README.md#download-und-prüfung) mit `pkg=scopefs-0.1.0-34-x86_64.pkg.tar.zst`. Vor einem Update alle Freigaben schließen, ScopeFS beenden und beide Benutzerdienste stoppen.

```sh
sudo pacman -U ./scopefs-0.1.0-34-x86_64.pkg.tar.zst
```

Pacman installiert die Abhängigkeiten über die eingerichteten Repositories. Pacman verwendet einen eigenen Schlüsselbund. Falls erforderlich, den geprüften Schlüssel auch dort mit `sudo pacman-key --add scopefs-signing-key.asc` importieren und mit `sudo pacman-key --lsign-key 88D8411A2C910E504DEB59C7B7475A3EA7CB8913` lokal bestätigen. Bei Fehlern die Ursache prüfen und keine Signaturprüfung deaktivieren.

Das Paket richtet die Berechtigung für TCP 445 automatisch ein. Mit `getcap /usr/lib/scopefs/bind445` lässt sie sich prüfen. Die Ausgabe sollte `cap_net_bind_service=ep` enthalten.

## Erster Start

ScopeFS im Anwendungsmenü öffnen. Beim ersten Start baut rootless Podman aus dem installierten Containerfile ein lokales Samba-Image. Dazu braucht es Internetzugriff auf Docker Hub und die Ubuntu-Paketquellen. Die Einrichtung kann einige Minuten dauern. Sie läuft als angemeldeter Benutzer und aktiviert die beiden systemd-Benutzerdienste für künftige Anmeldungen. Das Image wird wiederverwendet, solange das Baurezept gleich bleibt. [Sicherheitsupdates für Samba](volumes.md#betrieb).

Zunächst über das **Plus** neben **Ordner** einen Testordner einrichten und für eine Beispieldatei rechts **Lesen** auswählen. Mit dem Schalter links neben dem Projektnamen die lokale Freigabe einschalten. Mit dem Kopiersymbol rechts neben dem Status die SMB-Adresse übernehmen. Das Zahnrad öffnet die **Einstellungen**. Unter **Zugangsdaten** stehen die persönlichen und die projektspezifischen Konten.

Unter **Netzwerk …** kannst du ein privates Netz für alle Freigaben wählen. Erst dann ist etwa `smb://192.168.1.42/Example` über TCP 445 vom selben Subnetz aus erreichbar. Nach einem Neustart von scopefsd die Netzfreigabe bei Bedarf erneut bestätigen. Vor einem Kontowechsel bestehende Verbindungen zum Server schließen. Details stehen in der [LAN-Anleitung](volumes.md#lan).

## Statussymbol unter GNOME

Wenn die obere Leiste keine Statussymbole unterstützt, das optionale Paket `gnome-shell-extension-appindicator` installieren. Die Erweiterung **AppIndicator and KStatusNotifierItem Support** in der Erweiterungsverwaltung aktivieren und ScopeFS neu starten. Ein Klick auf das Symbol zeigt die [Freigaben und Schnellaktionen](volumes.md#statussymbol-und-tastenkürzel).

## Darstellung

ScopeFS bringt Manrope für die Oberfläche und Space Grotesk für den Schriftzug mit. Beide Schriften werden nur in ScopeFS geladen. Sie müssen auf dem PC nicht installiert werden.

Das Zahnrad öffnet **Darstellung**. In der vollständigen Ansicht sitzt es unten links, in der Minimalansicht direkt links neben dem **Plus**. Links kannst du zwischen **Darstellung** und **Zugangsdaten** wechseln. Rechts wählst du unter **Sprache** zwischen **Deutsch**, **English** und **Systemeinstellung**. Der Wechsel gilt sofort und laufende Freigaben bleiben aktiv.

Unter **Ansicht** wählst du zwischen **Vollständig** und **Minimal**. Mit **Zurück** oder **Esc** öffnest du die gewählte Ansicht. Auch in der [Minimalansicht](volumes.md#ansicht-wechseln) kannst du Freigaben schalten. Bewege die Maus über ein Projekt und klicke auf das **Dateisymbol mit Minuszeichen**, um sein [Ignorefile](volumes.md#ignorefile) zu öffnen.

Ein Klick auf die Vorschau wählt das Farbschema. **Hell** und **Dunkel** bleiben fest eingestellt. **Systemeinstellung** folgt den Farbwechseln, die der Desktop an Qt meldet. Meldet der Desktop kein Farbschema, verwendet ScopeFS die beim Start erkannte Systempalette.

Mit **Animationen reduzieren** erscheinen Seiten und Dialoge direkt. Auch das Zahnrad in der Seitenleiste bleibt ruhig.

Die Auswahl wird pro Benutzer gespeichert. Die bisherige Hell- oder Dunkelwahl bleibt beim Update erhalten. Ohne gespeicherte Wahl startet ScopeFS wie bisher im dunklen Design.

## Fehlerdiagnose

Die Oberfläche wartet beim Start auf die Diagnose des Dienstes. Bei einer Störung zeigt sie die betroffene Komponente und prüft erneut. Mit einem Ordner als Argument kann die CLI die gleiche Quellprüfung wie beim Anlegen eines Projekts ausführen. Dabei werden keine Freigaben erstellt und keine Dateien verändert.

```sh
scopefsctl doctor "$HOME/Projekte/Mein Projekt"
```

Bei Erfolg steht im Ergebnis `"source_ok": true`. Ein Pfad auf einem separat eingebundenen Btrfs-Untervolume wie `@home` ist zulässig. Bei einem zusätzlich eingebundenen Unterordner den ursprünglichen Pfad wählen. Die Einbindung zeigt `findmnt -T "$HOME/Projekte/Mein Projekt" -o FSTYPE,TARGET,FSROOT`. Bei einem mehrfach erreichbaren Btrfs-Projekt nennt die Fehlermeldung beide Einhängepunkte. Den gesamten persönlichen Ordner und die ScopeFS-Daten weiterhin von der Freigabe ausnehmen.

Bei Startfehlern zuerst `podman info`, `scopefsctl doctor` und `journalctl --user -u scopefsd -u scopefs-platform -n 40` prüfen. Rootless Podman benötigt passende Benutzer- und Gruppenzuordnungen in `/etc/subuid` und `/etc/subgid`. Die Anwendung vergibt keine systemweiten ID-Bereiche. Bei fehlenden Zuordnungen diese durch die Systemverwaltung einrichten lassen und danach erneut anmelden. ScopeFS und Podman immer ohne sudo starten.

## Deinstallation

Vor dem Entfernen ScopeFS schließen und offene SMB-Verbindungen beenden.

```sh
systemctl --user disable --now scopefs-platform.service scopefsd.service
sudo pacman -R scopefs
```

Persönliche Einstellungen und das lokale Containerimage bleiben erhalten.

## Paketbau

Auf dem Mac oder Linux im Projektverzeichnis `python3 packaging/arch/source.py --checksum` ausführen und mit dem SHA-256-Wert im [PKGBUILD](../packaging/arch/PKGBUILD) vergleichen. Das Archiv mit `python3 packaging/arch/source.py /pfad/zum/buildordner` erzeugen. Das PKGBUILD und [scopefs.install](../packaging/arch/scopefs.install) in denselben Ordner kopieren. Auf Manjaro mit installiertem `base-devel` im Buildordner als normaler Benutzer `makepkg -s` ausführen. Das Rezept prüft das Quellarchiv, kompiliert Rust und Qt und führt die automatisierten Tests aus. Ein vorgebautes Samba-Image ist nicht erforderlich.
