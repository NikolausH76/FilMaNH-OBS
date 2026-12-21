<h1 align="center">FilMaNH für OBS Studio</h1>

<p align="center">
  <b>Deine 3D-Drucker live im Stream</b><br>
  Kamera, Druckerstatus, mitwachsendes 3D-Modell, Laufband, Einblendungen, YouTube-Chat im eigenen Design –<br>
  und ein Stream, der mit dem Druck von selbst startet und danach wieder endet.
</p>

<p align="center">
  <a href="https://github.com/NikolausH76/FilMaNH-OBS/releases/latest"><img src="https://img.shields.io/github/v/release/NikolausH76/FilMaNH-OBS?label=Version&color=2A59D6" alt="Neueste Version"></a>
  <img src="https://img.shields.io/badge/macOS-Apple%20Silicon-555" alt="macOS, Apple Silicon">
  <img src="https://img.shields.io/badge/OBS%20Studio-31%2B-555" alt="OBS Studio 31 oder neuer">
  <img src="https://img.shields.io/badge/Lizenz-GPL--2.0-555" alt="Lizenz GPL-2.0">
</p>

<p align="center">
  <img src="docs/bilder/szene.jpg" width="900" alt="Eine Szene mit allen Quellen: Ereignis, Druckerstatus, 3D-Modell, Chat und Laufband">
</p>

<p align="center">
  <a href="https://github.com/NikolausH76/FilMaNH-OBS/releases/latest"><img src="https://img.shields.io/badge/macOS-Download-2A59D6?style=for-the-badge" alt="Download für macOS"></a>
</p>

## Worum es geht

Wer seine 3D-Drucke streamt, will den Zuschauern zeigen, was gerade passiert: welcher Druck läuft, wie weit er ist,
wann er fertig wird, welches Filament drin ist. [FilMaNH](https://github.com/NikolausH76/FilMaNH), der
Filament-Manager für Bambu-Lab-Drucker und den Snapmaker U1, weiß das alles schon. Dieses Plugin holt es live in OBS – ohne dass du etwas
eintippen oder nachpflegen musst.

Das Plugin koppelt sich mit FilMaNH wie die Handy-App und liest nur. Am Drucker und an FilMaNH wird nichts verändert.
Alle Quellen nutzen dieselbe Kopplung.

Eingestellt wird alles an einem Ort: im Fenster **Werkzeuge › FilMaNH** – Kopplung, Drucker, YouTube, Stream-Automatik
und jede Einblendung. Der Drucker wird dort einmal gewählt und gilt für alle Quellen. Ein Klick auf **Szenen
einrichten** legt fertige Szenen mit Kamera und allen Einblendungen an.

<img src="docs/bilder/fenster-uebersicht.png" width="640" alt="Fenster Werkzeuge › FilMaNH: Übersicht mit Verbindung, Druckern und Anzeige">

## Was es kann

### Kamera

Das Live-Bild des Druckers, geholt über FilMaNH – keine Kamera-Adresse, kein Zugangscode, kein Format zum Eintragen.
Video oder Einzelbilder, je nach Drucker; das Plugin erkennt selbst, was ankommt. Kommt das Bild über WLAN in Schüben
an (etwa über eine FilMaNH Station), hält das Plugin eine Sekunde vor und gibt es gleichmäßig weiter – der Stream
ruckelt nicht. Die Kamera läuft nur, solange das Bild im Programm ist (ab FilMaNH 1.4.15). Liegt in der Szene schon
eine Medienquelle mit dem Kamerabild, setzt **Zur Szene hinzufügen** die Kamera genau an ihre Stelle.

### Druckerstatus

<img src="docs/bilder/druckerstatus.png" width="520" alt="Druckerstatus-Tafel, dunkel">

Die Tafel zeigt Zustand, Auftrag, Fortschritt, Restzeit und Uhrzeit des Endes, die Schicht, die Temperaturen von Düse
und Bett, die Farben im AMS und die Spule, aus der gerade gedruckt wird – mit Restmenge. Sie wird scharf in jeder
Größe gezeichnet (50–300 %), dunkel oder hell, mit einstellbarer Deckkraft und Akzentfarbe. Wahlweise ein fester
Drucker oder automatisch der, der gerade druckt.

<img src="docs/bilder/druckerstatus-hell.png" width="520" alt="Druckerstatus-Tafel, hell">

### 3D-Modell

<img src="docs/bilder/3d-modell.jpg" width="520" alt="3D-Modell eines laufenden Drucks">

Die Werkzeugwege des laufenden Drucks als drehendes 3D-Modell, das Schicht für Schicht mit dem Druck wächst:
Gedrucktes in den echten Filamentfarben, der Rest blass, darunter die Druckplatte. Drehgeschwindigkeit,
Blickwinkel, Größe, Spülturm und Kantenglättung sind einstellbar.

### Laufband

<img src="docs/bilder/laufband.png" alt="Laufband am unteren Bildrand">

Eine Zeile, die am unteren Bildrand gleichmäßig durchläuft – nur während eines Drucks:

- Auftrag, Schicht, Prozent, Restzeit und Uhrzeit des Endes, Druckgeschwindigkeit
- Temperaturen von Düse, Bett und Kammer
- je Farbe: wie viele Schichten noch, wie viel Gramm schon gedruckt
- der nächste Farbwechsel mit Schicht und Zeit
- Kosten bisher und erwartet – Filament, Strom und Maschinenzeit
- Feuchte und Temperatur im AMS
- Warnungen als farbige Kapsel: „reicht voraussichtlich nicht“, Meldungen des Druckers, Pause

Neue Werte erscheinen, wenn ein Eintrag das nächste Mal an der Reihe ist – was gerade läuft, springt nicht.

### Ereignisse

<img src="docs/bilder/ereignisse.png" width="520" alt="Einblendungen bei Ereignissen">

Kurze Einblendungen, wenn beim Druck etwas passiert: Druckstart, 25, 50 und 75 %, letzte Schicht, Farbwechsel, Spule
fast leer, Pause und weiter, Abbruch, fertig. Dazu von YouTube: Super Chats und Super Sticker, neue Mitglieder,
Mitglieds-Jubiläen und verschenkte Mitgliedschaften. Jedes Ereignis ist einzeln abschaltbar, Titel und Text sind frei
einstellbar (mit Platzhaltern wie `{auftrag}`, `{prozent}`, `{restzeit}`, `{name}`, `{betrag}`). Was gleichzeitig
passiert, kommt nacheinander.

### YouTube-Chat

<img src="docs/bilder/chat.png" width="360" alt="YouTube-Chat im eigenen Design">

Der Live-Chat von YouTube im Stil der übrigen Einblendungen – frei platzier- und skalierbar:

- Super Chats in der Farbe ihrer Stufe, neue Mitglieder hervorgehoben, Kennzeichen für Inhaber, Moderatoren und
  Mitglieder, Profilbilder
- Was ein Moderator auf YouTube löscht oder wen er sperrt, verschwindet auch im Stream
- Filter: Nachrichten mit Links ausblenden, gesperrte Wörter, nur Mitglieder
- **Befehle**, die das Plugin mit Daten aus FilMaNH beantwortet: `!filament`, `!druck`, `!restzeit`, `!kosten`,
  `!temp`, `!drucker`, `!befehle` – als Karte im Stream, auf Wunsch auch im YouTube-Chat

### Stream automatisch starten und beenden

<img src="docs/bilder/vorschaubild.jpg" width="520" alt="Vorschaubild für YouTube mit 3D-Modell und Druckangaben">

Beginnt auf dem gewählten Drucker ein Druck, legt das Plugin bei YouTube eine Übertragung an – mit Titel und
Beschreibung aus Vorlagen (Platzhalter wie `{modell}` und `{auftrag}`, Hashtags), Sichtbarkeit nach Wahl und einem
Vorschaubild (oben): das 3D-Modell des Drucks, gerendert wie gedruckter Kunststoff in den echten Filamentfarben, mit
Licht und Schatten, dazu Name, Drucker, Druckzeit, Kosten, Schichten, Filament und Farben – auf Wunsch mit deinem
eigenen Logo oben links. Dann trägt es den Stream-Schlüssel in OBS ein und startet den Stream.
Ist der Druck fertig, beendet es den Stream wieder; YouTube schließt die Übertragung von selbst.

- Nur der gewählte Drucker löst aus, und erst ab einer Mindestdauer – kurze Testdrucke starten keinen Stream.
- Jeder Druck einmal: Wer den Stream von Hand beendet, bekommt ihn für diesen Druck nicht zurück.
- Stürzt OBS mitten im Druck ab, geht es nach dem Neustart in derselben Übertragung weiter.
- Szenen wechseln von selbst: eine Szene für „Druck läuft“, eine für „Pause oder Abbruch“, eine für „fertig“.
- Ein Hinweisfenster meldet, wenn etwas nicht klappt – und einen Tag bevor die YouTube-Anmeldung abläuft.

<img src="docs/bilder/fenster-automatik.png" width="640" alt="Fenster Werkzeuge › FilMaNH: Stream-Automatik">

### Werbung für FilMaNH

<img src="docs/bilder/werbung.png" width="720" alt="Bauchbinden: Marke, Funktion, Live-Druck">

<img src="docs/bilder/werbung-karten.png" width="560" alt="Karte mit QR-Code und Abschlusskarte">

Animierte Spots im Takt: die Marke, sechs Funktionen von FilMaNH, eine Karte mit QR-Code, der laufende Druck mit
Verbrauch und Materialkosten – und am Ende eine Abschlusskarte. Takt, Sichtdauer, Positionen, Texte und Farbe sind
einstellbar; während des Countdowns zum Stream-Ende setzt die Werbung aus.

### Musik

Eine Playlist im Hintergrund aus deinen eigenen Dateien (MP3, M4A/AAC, WAV, AIFF, FLAC, CAF), mit Dauerschleife,
Zufall und der Mediensteuerung von OBS. Musik ist nicht dabei – du wählst sie selbst, im Fenster unter
*Einblendungen › Musik*.

## Voraussetzungen

- Mac mit Apple Silicon, macOS 13 oder neuer
- OBS Studio 31 oder neuer (getestet mit 33.0.3)
- [FilMaNH](https://github.com/NikolausH76/FilMaNH) im selben Netz. Ab FilMaNH 1.2.7 geht alles auch, wenn FilMaNH auf
  einem anderen Rechner läuft; ältere Versionen brauchen FilMaNH auf demselben Mac für das 3D-Modell und die Angaben je
  Farbe.
- Für Chat und automatischen Stream: ein YouTube-Kanal mit Live-Streaming und ein eigenes Google-Cloud-Projekt (siehe
  unten)

## Installieren

1. OBS beenden.
2. Die DMG aus den [Releases](https://github.com/NikolausH76/FilMaNH-OBS/releases/latest) laden und öffnen.
3. `filmanh-obs.plugin` nach `~/Library/Application Support/obs-studio/plugins/` kopieren (im Finder: *Gehe zu ›
   Gehe zum Ordner …*, den Ordner `plugins` gegebenenfalls anlegen).
4. OBS starten.

Die DMG ist signiert und von Apple notarisiert. Entfernen: im Fenster **Werkzeuge › FilMaNH** auf **Trennen**, dann den
Plugin-Ordner löschen.

## Erste Schritte

1. OBS starten. Beim ersten Start öffnet sich das Fenster **FilMaNH** (später unter *Werkzeuge › FilMaNH*).
2. In FilMaNH *Einstellungen › Handy › QR-Code zeigen* öffnen und im Fenster auf **Koppeln** klicken. Das Plugin liest
   den QR-Code selbst aus dem Fenster von FilMaNH (OBS braucht dafür die Berechtigung *Bildschirm- &
   Systemaudioaufnahme*). Läuft FilMaNH auf einem anderen Rechner: ein Bild des QR-Codes in die Zwischenablage legen
   und **Koppeln** klicken. Ist eine [FilMaNH Station](https://github.com/NikolausH76/FilMaNH-Station) Hauptgerät,
   zeigt FilMaNH dort den QR-Code der Station, und das Plugin koppelt sich mit ihr. Wird die Station erst später
   Hauptgerät, einmal neu koppeln.
3. **Szenen einrichten** klicken. Das legt die Szenen *Druck läuft*, *Druck fertig* und *Problem* mit Kamera und allen
   Einblendungen an und wechselt automatisch zwischen ihnen. Wer lieber selbst baut: Bei jeder Einblendung gibt es
   **Zur Szene hinzufügen**.

<img src="docs/bilder/fenster-einblendungen.png" width="640" alt="Fenster Werkzeuge › FilMaNH: Einblendungen, jede mit Hinweis, ob sie in der Szene ist">

Bestehende Einstellungen aus älteren Versionen übernimmt das Plugin beim ersten Start in das Fenster.

## YouTube einrichten

Chat, Befehle und der automatische Stream nutzen die YouTube Data API v3 mit **deinem eigenen Google-Cloud-Projekt** –
es gibt keine gemeinsamen Schlüssel:

1. Auf <https://console.cloud.google.com> ein Projekt anlegen und die **YouTube Data API v3** aktivieren.
2. Unter *Google Auth Platform*: App-Name und Support-E-Mail eintragen, Zielgruppe **Extern**, das Google-Konto des
   Kanals als Testnutzer hinzufügen.
3. Einen OAuth-Client vom Typ **Desktop-App** anlegen.
4. Im Fenster **FilMaNH** unter *YouTube* Client-ID und Secret eintragen, *Antworten in den Chat schreiben erlauben*
   einschalten (nötig für Antworten und das Anlegen von Übertragungen) und **Bei YouTube anmelden** klicken.

Gut zu wissen:

- Solange das Google-Projekt im Status *Testen* ist, läuft die Anmeldung nach 7 Tagen ab. Das Plugin warnt einen Tag
  vorher; dann einfach neu anmelden.
- Google erlaubt 10 000 Einheiten am Tag. Eine Abfrage des Chats kostet 5, eine Übertragung anlegen etwa 5, das
  Vorschaubild 50. Das Plugin verteilt das Kontingent auf die erwartete Stream-Dauer.
- Für den automatischen Start darf in OBS unter *Einstellungen › Stream* kein Konto verbunden sein – sonst verlangt OBS
  eine von Hand eingerichtete Übertragung. Nach *Konto trennen* OBS einmal beenden und neu starten. Den
  Stream-Schlüssel trägt das Plugin selbst ein (Knopf *Stream-Schlüssel jetzt einrichten*).

## Datenschutz

- Kopplung, YouTube-Secret und Anmeldung liegen nur im Schlüsselbund von macOS – nie in der Szenensammlung.
- Das Plugin spricht mit FilMaNH in deinem Heimnetz (mit gepinntem Zertifikat) und mit der YouTube-API von Google,
  sonst mit niemandem.
- Der Rechnername aus FilMaNH erscheint nie im Bild.

## Selbst bauen

Voraussetzungen: Xcode Command Line Tools, CMake, optional Ninja, OBS in `/Applications/OBS.app` (sonst `OBS_APP`
setzen).

```sh
scripts/install.sh
```

Das Skript holt die zur installierten OBS-Version passenden Header, baut das Plugin und legt es in den Plugin-Ordner
von OBS. In `tools/` liegen Werkzeuge zum Entwickeln: Nachbildungen von FilMaNH und YouTube, ein OBS-Testhost ohne
Oberfläche, der eine Quelle als PNG zeichnet, und ein Generator für Test-Werkzeugwege.

## Lizenz

GPL-2.0-or-later, siehe [LICENSE](LICENSE). OBS-Plugins binden libobs ein, das unter GPL-2.0 steht.
Enthält `qrcode.js` von Kazuhiko Arase (MIT-Lizenz, Hinweis in der Datei).

## Fragen und Fehler

Am besten als [Issue](https://github.com/NikolausH76/FilMaNH-OBS/issues). Meldungen des Plugins stehen im Protokoll
von OBS (*Hilfe › Protokolldateien*) mit dem Präfix `[filmanh]`.
