# FilMaNH für OBS Studio

*English: [README.md](README.md)*

Ein natives OBS-Studio-Plugin für macOS, das Live-Daten aus [FilMaNH](https://github.com/NikolausH76/FilMaNH), dem
Filament-Manager für Bambu-Lab-Drucker, in den Stream bringt: Druckerstatus, ein mitwachsendes 3D-Modell des
laufenden Drucks, ein Laufband, Einblendungen bei Ereignissen, den YouTube-Chat im eigenen Design – und einen Stream,
der mit dem Druck von selbst startet und nach dem Druck endet.

![Druckerstatus](docs/overlay-beispiel.png)

Das Plugin koppelt sich wie ein Handy mit FilMaNH (FilMaNH › Einstellungen › Handy) und liest nur. FilMaNH selbst wird
nicht verändert.

## Quellen

| Quelle | Was sie zeigt |
|---|---|
| **FilMaNH Druckerstatus** | Zustand, Auftrag, Fortschritt, Restzeit und Uhrzeit des Endes, Schicht, Farben im AMS, die aktive Spule, Temperaturen. Dazu die Automatik: Stream nach dem Druck beenden, Szenen wechseln. |
| **FilMaNH 3D-Modell** | Die Werkzeugwege des laufenden Drucks als drehendes 3D-Modell, das Schicht für Schicht in den Filamentfarben wächst. |
| **FilMaNH Laufband** | Eine Zeile am unteren Rand: Fortschritt, Temperaturen, Schichten und Gramm je Farbe, nächster Farbwechsel, Kosten, Feuchte im AMS, Warnungen. |
| **FilMaNH Ereignisse** | Kurze Einblendungen: Druckstart, 25/50/75 %, letzte Schicht, Farbwechsel, Spule fast leer, Pause, Abbruch, fertig – und Super Chats oder neue Mitglieder von YouTube. |
| **FilMaNH Werbung** | Animierte Spots für FilMaNH (Marke, Funktionen, Karte mit QR-Code, Live-Druck, Abschlusskarte). |
| **FilMaNH Chat** | Der YouTube-Live-Chat im eigenen Design, Chat-Befehle wie `!filament`, `!restzeit`, `!kosten`, und der automatische Start des Streams. |
| **FilMaNH Musik** | Eine Playlist im Hintergrund aus eigenen Dateien (MP3, M4A/AAC, WAV, AIFF, FLAC, CAF). Musik ist nicht dabei. |

Alle Texte gibt es auf Deutsch und Englisch.

## Voraussetzungen

- Mac mit Apple Silicon, macOS 13 oder neuer, OBS Studio 31 oder neuer (getestet mit 33.0.1)
- FilMaNH im selben Netz. Ab FilMaNH 1.2.7 geht alles auch mit FilMaNH auf einem anderen Rechner (das Plugin holt
  die 3D-Daten eines Drucks über die gekoppelte Verbindung); ältere Versionen brauchen FilMaNH auf demselben Mac für
  das 3D-Modell und die Angaben je Farbe.

## Installieren

Die DMG aus den Releases laden, öffnen und `filmanh-obs.plugin` nach
`~/Library/Application Support/obs-studio/plugins/` kopieren (im Finder: *Gehe zu › Gehe zum Ordner …*). Dann OBS
neu starten.

Entfernen: in der Druckerstatus-Quelle **Trennen**, dann den Plugin-Ordner löschen.

## Erste Schritte

1. Eine Quelle **FilMaNH Druckerstatus** hinzufügen.
2. In FilMaNH *Einstellungen › Handy › QR-Code zeigen* öffnen, dann in den Eigenschaften der Quelle **Koppeln**
   klicken. Das Plugin liest den QR-Code aus dem Fenster von FilMaNH (OBS braucht dafür die Berechtigung
   *Bildschirm- & Systemaudioaufnahme*). Läuft FilMaNH auf einem anderen Rechner: ein Bild des QR-Codes in die
   Zwischenablage legen und **Koppeln** klicken; angenommen werden nur Adressen im Heimnetz.
3. Die übrigen Quellen nach Belieben hinzufügen. Alle nutzen dieselbe Kopplung.

Der Schlüssel der Kopplung liegt im Schlüsselbund von macOS („FilMaNH (OBS-Plugin)“).

## YouTube

Chat, Chat-Befehle und die automatische Übertragung nutzen die YouTube Data API v3 mit **einem eigenen
Google-Cloud-Projekt** (keine gemeinsamen Schlüssel):

1. Auf <https://console.cloud.google.com> ein Projekt anlegen und die **YouTube Data API v3** aktivieren.
2. Unter *Google Auth Platform*: App-Name, Support-E-Mail, Zielgruppe **Extern**, das eigene Google-Konto als
   Testnutzer eintragen.
3. Einen OAuth-Client vom Typ **Desktop-App** anlegen.
4. In der Quelle **FilMaNH Chat** Client-ID und Secret eintragen, *Antworten in den Chat schreiben erlauben*
   anhaken (nötig für Antworten und für das Anlegen von Übertragungen) und **Bei YouTube anmelden** klicken.

Solange das Projekt im Status *Testen* ist, läuft die Anmeldung bei Google nach 7 Tagen ab; das Plugin warnt einen
Tag vorher. Secret und Anmeldung liegen im Schlüsselbund, nie in der Szenensammlung. Google erlaubt 10 000 Einheiten
am Tag; eine Abfrage des Chats kostet 5, das Plugin verteilt das auf die erwartete Stream-Dauer.

### Stream automatisch starten

In **FilMaNH Chat › Stream automatisch starten (YouTube)**: Beginnt auf dem gewählten Drucker ein Druck (oder läuft
er schon, wenn OBS startet) und dauert er noch mindestens die eingestellte Zeit, dann

1. legt das Plugin bei YouTube eine Übertragung an (Titel und Beschreibung aus Vorlagen, Sichtbarkeit, startet und
   endet mit dem Stream), gebunden an seinen eigenen dauerhaften Stream-Schlüssel „FilMaNH“,
2. trägt diesen Schlüssel in OBS ein und startet den Stream,
3. lädt ein Vorschaubild in 1280 × 720 hoch: das 3D-Modell des Drucks.

Beenden: *Stream nach Druckende automatisch beenden* in der Druckerstatus-Quelle. Jeder Druck startet den Stream
einmal – wer ihn von Hand beendet, bekommt ihn für diesen Druck nicht zurück. Platzhalter: `{modell}`, `{drucker}`,
`{auftrag}`, `{material}`, `{restzeit}`; ein leeres Feld nimmt den Standardtext.

Voraussetzung: In OBS darf unter *Einstellungen › Stream* kein Konto verbunden sein (OBS verlangt sonst eine von Hand
eingerichtete Übertragung). Nach *Konto trennen* OBS einmal beenden und neu starten – OBS speichert das erst beim
Beenden.

## Aus dem Quellcode bauen

Voraussetzungen: Xcode Command Line Tools, CMake, optional Ninja, OBS in `/Applications/OBS.app` (sonst `OBS_APP`
setzen).

```sh
scripts/install.sh
```

Das Skript holt die zur installierten OBS-Version passenden libobs-Header, baut das Plugin und legt es in den
Plugin-Ordner von OBS.

Werkzeuge zum Entwickeln in `tools/`: Nachbildungen von FilMaNH und YouTube, ein libobs-Host ohne Oberfläche, der das
Plugin lädt und eine Quelle als PNG zeichnet, und ein Generator für Test-Werkzeugwege. Siehe Kopf der Dateien.

## Datenschutz

- Kopplung, YouTube-Secret und Anmeldung liegen nur im Schlüsselbund von macOS.
- Das Plugin spricht mit FilMaNH im Heimnetz (gepinntes Zertifikat) und mit der YouTube-API von Google, sonst mit
  niemandem.
- Der Rechnername aus FilMaNH erscheint nie im Bild.

## Lizenz

GPL-2.0-or-later, siehe [LICENSE](LICENSE). OBS-Studio-Plugins binden libobs ein, das unter GPL-2.0 steht.

Enthält `data/werbung/qrcode.js` von Kazuhiko Arase (MIT-Lizenz, Hinweis in der Datei).
