# Lokaler Verwaltungsvertrag v1

$XDG_RUNTIME_DIR/scopefs/control.sock (0600) akzeptiert nur die eigene UID. Kompaktes UTF-8-JSON, eine Nachricht pro Zeile mit LF, bis 1 MiB inklusive LF. IDs sind Zeichenketten. Zeiten sind UTC. Mehrere Anfragen auf derselben Verbindung werden in Reihenfolge verarbeitet. Bei abgebrochener Verbindung vor einem erneuten Schreibversuch den Stand abfragen.

```json
{"v":1,"id":"41","method":"policy.explain","params":{"profile_id":"p-demo","path":"/src/Protected.php","operation":"write"}}
{"v":1,"id":"41","result":{"allowed":false,"reason":"EXPLICIT_DENY","rule_path":"/src/Protected.php","scope":"self","revision":4}}
{"v":1,"id":"42","error":{"code":"REVISION_CONFLICT","message":"Das Profil wurde inzwischen geändert.","current_revision":5}}
```

| Methode | Parameter und Ergebnis |
|---|---|
| system.info, system.doctor | Version, IPC, FUSE, openat2, Laufzeit, Datenbank, verwaiste Mounts, Standardausschlüsse. recovered meldet einen unvollständig beendeten Dienstlauf. Bei fehlenden Voraussetzungen enthält mount_error den Grund. Optional prüft source einen absoluten Projektpfad und liefert source_ok=true oder einen Fehler. |
| profile.list, session.list | Arrays mit maximal 200 Einträgen, offset und limit |
| profile.get | profile_id oder name liefert id, revision und profile |
| profile.save | profile nach tests/demo-profile.json, bei Änderungen profile_id und expected_revision. import=true erstellt mit Standardausschlüssen. Entfernen mit confirm_exclusions=true bestätigen. |
| policy.selection | profile_id, expected_revision und selection mit path, dir und checked pro Auswahlgrenze. Optional change als {"read":true}, {"write":false}, {"delete":true} oder als "hide", "view" oder "edit". Liefert konfigurierte Rechte, bei Änderungen einen Vorschlag für profile.save und zusätzlich benötigte Elternregeln. |
| share.credentials | profile_id, leerer String für Alle Projekte. Liefert user, password, revision, locked, account_number und den optionalen Projektport. Beim ersten Abruf kann ein Kennwort erzeugt werden. Der Abruf startet keine Freigabe. |
| share.credentials.save | profile_id, expected_revision aus share.credentials, user und password. Ein leerer user wählt den Standard. Mehrere Projekte können denselben eigenen Namen mit identischem Kennwort verwenden. Der Name von Alle Projekte bleibt separat. Nur inaktiv erlaubt, sonst BUSY. Bei konkurrierenden Änderungen REVISION_CONFLICT. Liefert die gespeicherten Zugangsdaten. Anfragen und Antworten vertraulich behandeln. |
| volume.credentials | profile_id liefert url, port, user und password eines aktiven Einzelzugangs. Antwort vertraulich behandeln und nicht protokollieren. |
| profile.delete | profile_id, expected_revision |
| policy.validate | profile |
| policy.explain | profile_id oder draft, path und operation aus visible, read, write, create, delete |
| tree.list | profile_id oder draft, path, preview, offset und limit. next ist der nächste Offset oder null. rights folgen der Reihenfolge der fünf Rechte. Hostrechte bleiben ungeprüft. |
| session.mount | profile_id und expected_revision, bei Direktzugriff confirm_direct=true. samba=true registriert eine dauerhafte SMB-Freigabe der angegebenen Revision. Ohne shared=true startet der bisherige Einzelzugang. Das Feld samba nennt backend, account_number, state und den optionalen port. Nur der Einzelzugang enthält eine eigene url. mode gibt read_only oder direct an. path erscheint nur im Zustand active. |
| session.revoke, session.cleanup | profile_id, optional session_id. blocked_busy bedeutet abgeschlossene Sperre bei belegtem Mount. Bei BUSY Status nachprüfen. |
| share.start | projects enthält 1 bis 200 Objekte mit profile_id, expected_revision und bei Direktzugriff confirm_direct=true. Startet konfigurierte Projekte am gemeinsamen Server. Optional extend_network für ausdrücklich bestätigte Erweiterungen. |
| share.stop | projects enthält Paare aus profile_id und session_id. Sperrt alle passenden Sitzungen vor der Bereinigung. Veraltete Sitzungs-IDs treffen keine Ersatzsitzung. |
| share.status | sessions wie session.list mit offset und limit. server, network und choice beschreiben den gesamten gemeinsamen Server ohne Kennwörter. demo und gegebenenfalls external_ip kennzeichnen den isolierten Testbetrieb. |
| network.set | sessions ist die vollständige Zuordnung von Projekt-ID zu aktiver SMB-Sitzungs-ID. network ist null für lokalen Betrieb oder ein Objekt mit interface, address und prefix für ein privates IPv4-Netz. Die Antwort bestätigt die Anforderung. Die tatsächliche Erreichbarkeit separat mit share.status prüfen. |
| access.stats | profile_id und session_id, optional enabled als Boolean. Liefert flüchtige Zähler für FUSE-Aufrufe, getrennt nach Vorgang, Fehlern und ausgelassenen Zählungen. Ausschalten löscht die Werte. |
| audit.list, audit.clear | profile_id, bei list zusätzlich offset und limit |

Die Konfiguration liegt in $XDG_DATA_HOME/scopefs/scopefs.sqlite3 oder ~/.local/share/scopefs/scopefs.sqlite3. Migrationen sichern bestehende Datenbanken mit VACUUM INTO. Kein Zugriff aus Qt oder CLI auf SQLite. Verwendete Schnittstellen sind [QLocalSocket](https://doc.qt.io/qt-6/qlocalsocket.html), [QAbstractItemModel](https://doc.qt.io/qt-6/qabstractitemmodel.html) und [fuser 0.16](https://docs.rs/fuser/0.16.0/fuser/trait.Filesystem.html).

Mit dem optionalen Parameter `with_access: true` enthalten die Antworten auf `profile.list`, `profile.get` und `profile.save` zusätzlich `configured`. Der Wert zählt wirksame Zugriffsrechte außerhalb der reinen Wurzelregel. Der Dienst erzwingt diese Prüfung bei `share.start`. Scheitert ein Mount, widerruft er die neu angelegten Sitzungen anhand ihrer IDs. Die Bereinigung kann bei offenen Handles ausstehen. Der Gruppenstart bestätigt zunächst die Mounts, die Plattform stellt SMB anschließend asynchron bereit. Erst der Abgleich der Sitzungsliste mit dem veröffentlichten Server und dem Netzstatus erlaubt die Anzeige einer Adresse.

Neue Gruppen starten lokal. Um ein bereits freigegebenes Netz beizubehalten, muss `extend_network` dem zuletzt bestätigten `choice` einschließlich aller bisherigen Sitzungs-IDs entsprechen. Der Dienst überprüft den Stand vor und nach den Mounts. Er übernimmt ausschließlich die neu gestarteten IDs. Ohne diese Bestätigung endet die alte Netzfreigabe. Ein einzelner Widerruf kann die bereits bestätigte Menge verkleinern.

Schema 4 führt die Markierung für einen laufenden Dienst ein. Schema 5 übernimmt den bisherigen Einzelport als stabile Kontonummer und hält `port` getrennt davon optional. Neue Kontonummern liegen oberhalb von 24481. Ein Wechsel des Betriebsmodus behält Kontonummer, individuellen Namen und Kennwort bei. Nur unveränderte, aktivierte Revisionen dürfen nach einem sauberen Dienstende wieder anlaufen. Bei einem unterbrochenen Lauf verwirft der Dienst vor dem Start alle Wiederanlaufrechte. Ein Fehler `REVOKE_PERSIST` bedeutet, dass der Zugriff bereits gesperrt wurde, die Speicherung aber fehlgeschlagen ist.
