# Projekte in ScopeFS

Ein Projekt umfasst einen Quellordner, seine Ausschlüsse und die Zugriffsregeln. Projekte dürfen sich während einer Freigabe weder überschneiden noch dieselbe Quelle verwenden. In der CLI heißt der Datensatz weiterhin `profile`.

## Ansicht wechseln

Das Zahnrad sitzt in der Minimalansicht direkt links neben dem **Plus** und in der vollständigen Ansicht unten links. Klicke darauf und wähle unter **Einstellungen → Darstellung → Ansicht** die gewünschte Ansicht. Mit **Zurück** oder **Esc** öffnest du sie. ScopeFS merkt sich die Auswahl für den nächsten Start. Rechte und laufende Freigaben bleiben beim Wechsel unverändert.

Öffnest du die Einstellungen aus der Minimalansicht, blendet ScopeFS den Inhalt kurz aus, vergrößert das Fenster in einem Schritt und blendet die Einstellungen ein. Mit **Zurück** oder **Esc** kehrst du auf demselben Weg zur bisherigen Fenstergröße zurück. Unter **Darstellung** kannst du das Ein- und Ausblenden mit **Animationen reduzieren** ausschalten.

Die vollständige Ansicht und die Einstellungen öffnen sich zunächst in der kleinsten Fenstergröße, in der alle Bedienelemente Platz haben. Das gilt beim Programmstart und beim Wechsel aus der Minimalansicht. Die Mindestgröße richtet sich nach dem Inhalt, der Schrift und dem verfügbaren Bildschirmplatz. Auf sehr kleinen Bildschirmen kannst du bei Bedarf scrollen.

Wenn du das Fenster in einer dieser Ansichten selbst vergrößerst oder maximierst, merkt sich ScopeFS das während der Sitzung. Die Minimalansicht und die vollständige Ansicht behalten jeweils ihre eigene Fenstergröße. Öffnest du die Einstellungen aus der vollständigen Ansicht, bleibt das Fenster in seiner aktuellen Größe.

### Fenster bedienen

Oben rechts findest du im Hauptfenster und in den Dialogen **Minimieren**, **Maximieren** oder **Wiederherstellen** und **Schließen**. Ein Doppelklick oben im freien Bereich wechselt ebenfalls zwischen maximierter und normaler Größe. Ziehe dort, um das Fenster zu verschieben. An den Kanten und Ecken kannst du seine Größe ändern. Minimierst du einen Dialog, wird auch das zugehörige Hauptfenster minimiert.

### Ansichten

- **Vollständig** ist die Voreinstellung. Hier kannst du Rechte vergeben, die Agentenansicht prüfen und das Protokoll öffnen.
- **Minimal** zeigt die Freigaben in einem schmalen Fenster. Mit den Schaltern startest und beendest du Freigaben. ScopeFS lädt in dieser Ansicht keinen Dateibaum und zählt keine Dateien.

Ein neues Projekt bleibt zunächst gesperrt. **Rechte festlegen** öffnet die vollständige Ansicht für dieses Projekt. Nach der Einrichtung kannst du wieder zur Minimalansicht wechseln.

## Bedienung

1. Über das **Plus** neben **Ordner** einen Projektordner hinzufügen. Name und Ignorefile prüfen. Das Projekt bleibt zunächst aus.
2. Unter **Dateien** rechts in der Zeile **Kein Zugriff**, **Lesen** oder **Bearbeiten** wählen. **Löschen und Verschieben** wird separat vergeben. Für mehrere Einträge die Kästchen markieren und **Rechte ändern** öffnen. Erst die Wahl im Menü ändert die Regeln.
3. Die **Agentenansicht** prüfen. Den Schalter links neben dem Projektnamen einschalten. Du kannst mehrere Schalter direkt nacheinander einschalten, auch während Samba startet. In der Liste **Ordner** schaltet auch die **Leertaste** die ausgewählte Freigabe ein oder aus. Schreibrechte greifen direkt auf die Originaldateien zu.
4. Einen freigegebenen Ordner auswählen. Oben rechts steht sein Verbindungsstatus. Sobald die SMB-Adresse feststeht, erscheint daneben das Kopiersymbol für die vollständige Adresse. Ein Häkchen bestätigt den Kopiervorgang. Bei Bedarf unter **Netzwerk …** ein vertrauenswürdiges privates IPv4-Netz für alle aktiven Projekte auswählen. Unter **Einstellungen → Zugangsdaten** das zugehörige Konto wählen. Das persönliche Konto **Alle Projekte** gehört nur dem Eigentümer.
5. Den Schalter ausschalten, um nur dieses Projekt zu sperren. **Alle Freigaben beenden** oder **Strg+Umschalt+D** beendet alle SMB-Freigaben. Lokale CLI-Ansichten bleiben dabei erhalten.

In beiden Ansichten erscheinen die Aktionen, sobald du die Maus über ein Projekt bewegst. Jedes Symbol gilt für seine Zeile, auch wenn ein anderes Projekt ausgewählt ist. Im Tooltip steht die Aktion über dem Projektnamen. Am Schalter siehst du den Status und ob ein Klick die Freigabe startet oder beendet. Für die Tastenkürzel wählst du das Projekt in der Liste aus.

- Das **Dateisymbol mit Minuszeichen** öffnet das [Ignorefile](#ignorefile) (**Strg+I**). Während einer Freigabe kannst du es nur ansehen.
- Mit dem **Stift** benennst du ein inaktives Projekt um (**F2**).
- Mit dem **Papierkorb** entfernst du ein inaktives Projekt aus ScopeFS (**Entf**). Nach Bestätigung löscht ScopeFS die Regeln, Zugangsdaten und das Protokoll des Projekts. Die Dateien bleiben erhalten.

Für eine rein lokale CLI-Ansicht bleibt der Schalter aus. Diese Ansicht lässt sich mit **Lokale Ansicht beenden** schließen. Schlägt das Einbinden eines weiteren Ordners fehl, bleiben die bisherigen Freigaben aktiv. Ein gestarteter Mount ist noch keine bestätigte SMB-Verbindung. Scheitert der Serverstart, die betroffenen Freigaben beenden oder Samba über die Zugangsdaten neu starten.

Bewege die Maus unter **Dateien** oder in der **Agentenansicht** über einen Eintrag. Der Tooltip zeigt für jedes Recht, ob es erlaubt ist und welche Regel dafür gilt. Bei ausgeschlossenen Einträgen siehst du unter **Dateien** das passende Muster aus dem Ignorefile.

Unter der Dateiliste zeigt **Dateien gesamt** alle von ScopeFS erfassten Dateien an, auch in zugeklappten und ausgeschlossenen Ordnern. Ordner selbst zählen nicht mit. **In der Agentenansicht** zeigt vor dem Freigeben, wie viele Dateien ein Agent auflisten kann. Bei bereitgestellter Freigabe heißt diese Zahl **Freigegeben**. Auch ein sichtbarer Dateiname ohne Leserecht zählt. Ist ein übergeordneter Ordner verborgen oder nicht auflistbar, zählen die Dateien darin nur zur Gesamtzahl.

Beim Ordnerwechsel und nach dem Speichern von Regeln oder Ausschlüssen zählt ScopeFS im Hintergrund neu. Nach externen Dateiänderungen aktualisiert **F5** die Liste und beide Zahlen. **Unvollständig** bedeutet, dass ScopeFS Einträge überspringen musste, etwa bei nicht unterstützten Links oder unzugänglichen Unterordnern.

Das Kästchen im Baum markiert einen Eintrag für eine gemeinsame Aktion. Bei Ordnern umfasst das auch noch ungeladene und künftige Kinder. Ein Strich steht für eine Teilauswahl. Der Pfeil rechts öffnet die Rechte für genau diese Zeile, unabhängig von anderen Markierungen. **Lesen** nimmt Schreib-, Erstell- und Löschrechte zurück. **Bearbeiten** erlaubt Lesen, Schreiben und Erstellen. Explizite Einschränkungen an Kindern bleiben bei diesen beiden Vorlagen erhalten. Unter **Einzelne Rechte** lassen sich auch benutzerdefinierte Regeln für die gesamte Auswahl setzen. Ausschlüsse haben immer Vorrang.

Das Menü zeigt zusätzlich benötigte Elternordner an und bittet vor Änderungen um Zustimmung. Schreiben kann Dateien leeren. Für das Speichern über eine neue Datei gelten [zusätzliche Prüfungen](security.md#dateioperationen). Ein Rechtsklick oder die Eingabetaste öffnet das Menü für die Markierung. Bei geänderten Ausschlüssen wird die Markierung zurückgesetzt.

Unter **Protokoll** stehen Verwaltungsereignisse in Ortszeit. Während der Freigabe kannst du **Dateizugriffe für diese Sitzung zählen** einschalten. Die Zahlen beziehen sich auf FUSE-Aufrufe aller Clients und keine bestimmten Benutzer. Mehrere Aufrufe können zu einer Datei gehören. Beim Ausschalten oder Sitzungsende verschwinden die Zähler.

## Statussymbol und Tastenkürzel

Ein Klick auf das ScopeFS-Symbol in der Leiste zeigt die aktiven SMB-Freigaben. Der grüne Haken steht für eine bereitgestellte Freigabe, auch wenn gerade kein Client verbunden ist. Ein graues Symbol bedeutet, dass keine Freigabe aktiv ist. Ein orangefarbenes Ausrufezeichen weist auf ein Problem hin.

- Im Menü den Projektnamen wählen. **Projekt anzeigen** öffnet das Projekt in ScopeFS. **Freigabe deaktivieren** beendet nur diese Freigabe. Der gemeinsame SMB-Server wird dabei neu aufgebaut. Bei den übrigen Freigaben kann eine erneute Verbindung erforderlich sein.
- **Alle Freigaben deaktivieren** oder **Strg+Umschalt+D** im Hauptfenster beendet alle SMB-Freigaben. Die lokalen CLI-Einbindungen bleiben bestehen. Offene Dateien vorher speichern.
- Bei verfügbarer Leiste blendet das Schließen des Fensters die Oberfläche aus. **ScopeFS öffnen** oder ein erneuter Start bringt sie zurück. **ScopeFS beenden** schließt die Oberfläche einschließlich des Statussymbols. Die Freigaben laufen weiter, bis du sie deaktivierst.

GNOME benötigt die aktive Erweiterung [AppIndicator and KStatusNotifierItem Support](https://extensions.gnome.org/extension/615/appindicator-support/) oder eine gleichwertige Integration. Ohne unterstützte Leiste schließt das Fenster die Anwendung. Die Freigaben sind beim nächsten Start wieder sichtbar.

Für ein systemweites Tastenkürzel in den Tastatureinstellungen des Desktops einen eigenen Kurzbefehl anlegen. Als Befehl `scopefsctl revoke-shares` und eine freie Tastenkombination wählen. Das funktioniert auch bei geschlossener Oberfläche. ScopeFS belegt selbst keine systemweite Kombination.

## Zugangsdaten ändern

Das Zahnrad öffnet **Darstellung**. Links unter **Zugangsdaten** das gewünschte Projekt auswählen. Bei **Schreibgeschützt** lässt sich der Zugang kopieren. Mit **Zurück** oder **Esc** kehrst du zur Ordnerliste zurück. Zum Ändern offene Dateien schließen und den Schalter neben dem Projekt ausschalten. Das Trennen im Dateimanager allein beendet die Freigabe auf dem Server nicht.

- Inaktive Projekte bleiben **Bearbeitbar**, auch wenn andere freigegeben sind. Das Konto **Alle Projekte** lässt sich nur ändern, wenn keine SMB-Freigabe aktiv ist.
- **Speichern** wird nach einer Änderung aktiv. **Abbrechen** verwirft den Entwurf. Die Änderung gilt beim nächsten Einschalten der Freigabe. Projekt, Dateirechte und Ausschlüsse bleiben erhalten.
- Ein leerer Benutzername verwendet den Standard (`owner` für die Übersicht, `vol` plus Nummer für ein Projekt). Die Nummer steht erst nach der ersten Freigabe fest. Eigene Namen beginnen mit a–z und dürfen bis zu 31 Kleinbuchstaben, Ziffern, Bindestriche und Unterstriche enthalten. Systemnamen und automatische Kontonamen sind reserviert.
- **Ein Konto für mehrere Projekte** lässt sich einrichten, indem du bei jedem gewünschten Projekt denselben eigenen Benutzernamen und dasselbe Kennwort speicherst. Bei unterschiedlichen Kennwörtern bleibt die bisherige Zuordnung bestehen. Für **Alle Projekte** ist ein separater Name erforderlich.
- Ein gemeinsamer Login öffnet alle zugeordneten aktiven Freigaben. Jedes Projekt behält seine eigenen Rechte und Ausschlüsse. Für getrennte Agenten verwende unterschiedliche Konten mit eigenen Kennwörtern. Um ein Projekt wieder zu trennen, gib ihm im inaktiven Zustand einen anderen Namen im Feld **Benutzername** und ein neues Kennwort.
- Das Kennwort darf bis zu 96 UTF-8-Bytes lang sein. Leere Kennwörter und Steuerzeichen sind ausgeschlossen. Leerzeichen zählen mit.
- Für Freigaben im LAN empfehlen wir die zufällig erzeugten Kennwörter. Verwende besonders für **Alle Projekte** ein eigenes Kennwort, damit ein Projektzugang keinen Zugriff über das persönliche Konto ermöglicht.
- Die Adresse bleibt gleich. Bei der nächsten Anmeldung ein eventuell gespeichertes Kennwort aktualisieren.

## Ignorefile

Jedes Projekt hat ein eigenes **Ignorefile**. Trage ein Muster pro Zeile ein. Für ein PHP-Projekt eignen sich zum Beispiel folgende Ergänzungen.

```gitignore
.env
.gitea/deploy.yaml
*.log
**/cache/*
/local.json
```

Der Editor verwendet eine Teilmenge der [Muster aus gitignore](https://git-scm.com/docs/gitignore). Namen ohne Schrägstrich gelten auf jeder Ebene. Ein führender oder innerer Schrägstrich verankert das Muster am Projektanfang. `*` und `?` wirken innerhalb eines Segments, `**` über Verzeichnisebenen hinweg. Treffer sperren auch alle Kinder. Ein abschließender Schrägstrich sperrt vorsichtshalber auch gleichnamige Dateien. Leerzeilen und Kommentarzeilen werden im Editor verworfen. Ausnahmen mit `!` sind deaktiviert. Explizite Freigaben können Ausschlüsse nicht überschreiben.

**Groß- und Kleinschreibung.** Für Ausschlüsse spielt die Schreibweise auch bei bestehenden Profilen keine Rolle. `.env*` erfasst `.ENV` und `.Env.local`, `*.log` auch `SERVER.LOG`. Der Vergleich verwendet für Nicht-ASCII-Buchstaben die Unicode-Kleinschreibung ohne Normalisierung. Unterschiedliche Zeichenfolgen wie `ß` und `ss` können verschieden bleiben. Bei negierten Zeichenklassen bleiben bisherige Treffer vorsorglich gesperrt. Exakte Rechte auf `/src` gelten nur dort, nicht für `/Src`.

**Standardliste.** Neue Projekte und Importe erhalten die folgenden Muster. Vorhandene Listen bleiben beim Update unverändert. Prüfe bei älteren Profilen insbesondere die letzten drei Zeilen und ergänze fehlende Muster, bevor du die Freigabe einschaltest.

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

Die Ausschlüsse stehen in der privaten ScopeFS-Datenbank. Während der Freigabe bleiben sie einsehbar und schreibgeschützt. ScopeFS ändert keine `.gitignore` im Projekt und lädt keine Regeln aus einem vom Agenten beschreibbaren Ordner. **Übernehmen** im Dialog prüft die Liste und aktualisiert die Ansicht. Das Hauptfenster hat keinen Entwurfsmodus.

## Betrieb

Auf Ubuntu 24.04 und Manjaro genügt es, das Paket zu installieren und **ScopeFS** im Anwendungsmenü zu öffnen. Die Ersteinrichtung baut das lokale Samba-Image automatisch und aktiviert die beiden Benutzerdienste. Sie läuft unter dem angemeldeten Konto. Sie benötigt beim ersten Start Internetzugriff auf Docker Hub und die Ubuntu-Paketquellen. Fehlt das Image oder ändert sich das Baurezept, erstellt ScopeFS es beim nächsten Start neu.

**Voraussetzungen.** Eine systemd-Benutzersitzung, FUSE 3, ein Kernel mit `openat2` und rootless Podman mit zugewiesenen Sub-UIDs und Sub-GIDs sind erforderlich. Der Paketmanager installiert die benötigten Programme. Für den lokalen SMB-Server muss TCP-Port 445 frei sein. Die Einrichtung ändert weder die Firewall noch die systemweiten ID-Bereiche.

**Sicherheitsupdates.** Der Paketmanager des Hosts aktualisiert das lokal gebaute Image nicht. Für einen vorzeitigen Neubau alle Freigaben schließen, ScopeFS beenden und die Benutzerdienste stoppen. Das unbenutzte Image mit `podman image rm localhost/scopefs-samba:1` entfernen und ScopeFS erneut öffnen.

Im Paket sind das Containerfile und die zugehörigen Konfigurationsdateien enthalten. Eine vorhandene Samba-Installation wird nicht geändert. Ohne lokales Image zeigt **Fehler** einen fehlgeschlagenen Start an. Das Benutzerjournal und `podman ps` helfen bei der Diagnose. Die gefilterte FUSE-Sitzung kann dabei weiterhin aktiv sein. Den Projektschalter ausschalten, die Ursache beheben und die Freigabe wieder einschalten.

Die Oberfläche nutzt standardmäßig nur den gemeinsamen rootless Samba-Container. Er trennt Projektkonten mit Samba-Berechtigungen und erhält die gefilterten Ansichten. Der Server verlangt verschlüsseltes SMB 3. Wer einen eigenen lokalen Container pro Projekt benötigt, verwendet weiterhin [session.mount mit samba=true](ipc.md). Dieser Einzelzugang verwendet den Benutzernamen `agent` und einen der 32 reservierten Loopback-Ports 24450 bis 24481. Für streng getrennte Server zusätzlich den gemeinsamen Dienst deaktivieren.

Der Portbereich begrenzt nur Einzelzugänge. Bestehende Kontonummern bleiben beim Wechsel zum gemeinsamen Server erhalten. Ein vorheriger Einzelport wird bei diesem Wechsel frei. Automatische Namen neuer Projekte beginnen bei `vol24482`. Auch nach einem Widerruf bleibt das Konto für dieselbe Projekt-ID erhalten.

Nach einem sauberen Dienstende werden nur ausdrücklich freigegebene, unveränderte Revisionen lokal wieder aufgenommen. Normale CLI-Ansichten bleiben aus. Nach einem Absturz oder fehlgeschlagener dauerhafter Speicherung eines Widerrufs müssen die Projekte erneut freigegeben werden. Ein Widerruf sperrt neue Dateizugriffe. Kopien und Caches der Clients bleiben bestehen.

## Start und Verfügbarkeit

Für eine kopierbare SMB-Adresse müssen die Projektfreigaben und der gemeinsame SMB-Server dieselben laufenden Sitzungen melden. Nach einem abgebrochenen VM-Start erkennt ScopeFS den gestoppten, für die automatische Entfernung vorgesehenen eigenen Servercontainer und gibt dessen Namen vor dem Neustart frei. Laufende und fremde Container bleiben bestehen.

Fehlt die Bestätigung nach 15 Sekunden, zeigt ScopeFS **Fehler** an. Unter **Einstellungen → Zugangsdaten** kann der gemeinsame Server mit **Samba neu starten** neu gestartet werden. Die Projektregeln und Kennwörter bleiben erhalten. Bei anhaltenden Fehlern das Protokoll mit `journalctl --user -u scopefs-platform -n 30` prüfen.

## LAN

Beim Einschalten des ersten Projekts startet der Server auf dem Linux-PC lokal. Erst unter **Netzwerk …** ein privates IPv4-Netz anhand von Schnittstelle, Adresse und Präfix auswählen. Die Auswahl gilt für alle aktiven SMB-Projekte. Ein zusätzliches Projekt benötigt eine ausdrückliche Bestätigung, bevor es im gewählten Netz erreichbar wird. **Nur dieser Rechner** beendet den Netzwerkzugriff auch bei laufender Freigabe. Die lokale Adresse bleibt verfügbar.

1. Unter **Einstellungen → Zugangsdaten** entweder **Alle Projekte** für die persönliche Übersicht oder ein aktives Projekt wählen. Die Übersicht ist schreibgeschützt. Ein Projektkonto kann für mehrere ausgewählte Projekte gelten.
2. Die **SMB-Adresse** kopieren, etwa `smb://192.168.1.42/Example`. Der Linux-PC und alle Clients im selben privaten Netz verwenden dieselbe Adresse. Benutzername und Kennwort stehen separat.
3. Die Adresse im Dateimanager öffnen und mit dem angezeigten Konto anmelden. Vor einem Kontowechsel die bestehenden Verbindungen zum Server schließen. Die Netzwerkerkennung kann zusätzlich **ScopeFS** anzeigen.
4. Das Ausschalten des Projektschalters sperrt das Projekt lokal und im Netz. Das Schließen des Fensters lässt die Sitzungen bestehen.

Ohne passende IPv4-Adresse bleibt ScopeFS lokal erreichbar. Nach Verlust der gewählten Adresse oder Neustart des Dateisystemdienstes das Netz bei Bedarf erneut auswählen. Vor dem Wechsel in ein fremdes Netz die Sitzung beenden, da andere Netze dieselben Adressen verwenden können. Die automatische Erkennung verwendet mDNS. Bei aktiver Firewall TCP 445 aus dem lokalen Netz und für die Erkennung mDNS über UDP 5353 auf der betreffenden Schnittstelle prüfen. Gast-WLAN mit Client-Isolation kann Verbindungen blockieren. Keine Router-Portfreigabe einrichten.

Der Server beschränkt die Auflistung anhand von [Samba-Freigabe-ACLs](https://www.samba.org/samba/docs/current/man-html/sharesec.1.html). Ungültige Zeichen in Namen werden ersetzt. Bei Namenskollisionen kann ein Name wie `Volume-24482` erscheinen. Beim Hinzufügen lädt Samba die erweiterten Freigaben im laufenden Prozess. Bereits geöffnete Dateien bleiben dabei nutzbar. Wird eine Sitzung widerrufen oder ersetzt, baut ScopeFS den gemeinsamen Server neu auf. Dabei werden bestehende Verbindungen getrennt.

### Verbindung prüfen

Für den direkten Zugriff über die IP-Adresse ist keine Namensauflösung nötig. Die automatische Erkennung über `scopefs.local` bleibt verfügbar, wenn mDNS im Netzwerk funktioniert.

Wenn ein anderer Dienst TCP 445 belegt, zeigt ScopeFS das an und versucht es automatisch erneut. Ist nur die LAN-Adresse betroffen, bleibt der lokale Zugriff erhalten. Bei Startproblemen `ss -ltn 'sport = :445'` und `getcap /usr/lib/scopefs/bind445` prüfen. Nur die kleine Linux-Binärdatei zum Öffnen von TCP 445 benötigt die vom Paket gesetzte Fähigkeit `cap_net_bind_service=ep`. Der gemeinsame Container verwendet intern weiter Port 1445 auf Loopback. Der Kernel muss Mounts aus dem privaten Laufzeitverzeichnis an den Container weitergeben können (`findmnt -T "$XDG_RUNTIME_DIR" -o TARGET,PROPAGATION`, typischerweise `shared`).

Die lokale Adresse der Übersicht lautet `smb://127.0.0.1/Volumes`. Das Kennwort lässt sich am eigenen Terminal mit `scopefs-platform --owner-password` abrufen. Für die GUI den mitgelieferten Benutzerdienst `scopefs-platform.service` ohne manuelles `--bind` verwenden. Eine früher eingerichtete abweichende Startzeile in einem systemd-Drop-in vor der Umstellung prüfen. Manuell gebundene Server sind unabhängig von der automatischen Veröffentlichung.
