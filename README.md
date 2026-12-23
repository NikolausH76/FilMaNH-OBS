<p align="center"><b>Deutsch</b> · <a href="README.en.md">English</a></p>

<h1 align="center"><img src="docs/bilder/titel.webp" width="100%" alt="FilMaNH für OBS – Dein Druck. Live im Stream."></h1>

<p align="center">
  <a href="https://github.com/NikolausH76/FilMaNH-OBS/releases/latest"><img src="https://img.shields.io/badge/macOS-Download-2A59D6?style=for-the-badge" alt="Download für macOS"></a>
  <a href="https://github.com/NikolausH76/FilMaNH"><img src="https://img.shields.io/badge/Mac_·_Windows_·_Android-FilMaNH-2A59D6?style=for-the-badge" alt="FilMaNH für Mac, Windows und Android"></a>
</p>

<p align="center">
  Kostenlos · quelloffen · Mac mit Apple Silicon · OBS Studio ab 31<br>
  <a href="FUNKTIONEN.md">Alle Funktionen</a> · <a href="YOUTUBE.md">YouTube einrichten</a> · <a href="https://github.com/NikolausH76/FilMaNH-OBS/releases">Neuigkeiten</a> · <a href="https://ko-fi.com/filmanh">Unterstützen</a>
</p>

Du streamst deine 3D-Drucke? Dann zeig deinen Zuschauern, was gerade passiert. Das Plugin holt alles live aus
[FilMaNH](https://github.com/NikolausH76/FilMaNH), der Filamentverwaltung für 3D-Drucker. Du tippst nichts ein.

## Eine fertige Szene mit einem Klick

<img src="docs/bilder/szene.webp" width="100%" alt="Beispielszene mit Kamera, Druckerstatus, 3D-Modell, Chat und Laufband">

Kamera, Druckerstatus, ein 3D-Modell, das mit dem Druck wächst, Chat und Laufband: **Szenen einrichten** legt alles
an. Verschieben, vergrößern oder weglassen kannst du danach jedes Teil.

## Der Stream startet mit dem Druck

<img src="docs/bilder/automatik.webp" width="100%" alt="Vorschaubild für YouTube mit 3D-Modell und Druckangaben">

Beginnt ein Druck, legt das Plugin die Übertragung bei YouTube an, mit Titel, Beschreibung und diesem Vorschaubild. Ist
der Druck fertig, endet auch der Stream. Kurze Testdrucke lässt es aus.

## Jeder Druck bekommt ein Finale

<img src="docs/bilder/finale.webp" width="100%" alt="3D-Modell und Ergebniskarte am Druckende">

Während des Drucks wächst das 3D-Modell mit, die aktuelle Schicht glüht. Am Ende baut es sich noch einmal auf, und eine
Karte zeigt Druckzeit, Filament, Kosten und wie genau die Prognose war.

## Deine Zuschauer reden mit

<img src="docs/bilder/chat.webp" width="100%" alt="YouTube-Chat, Farb-Umfrage und Super Chat im Design der Szene">

Der YouTube-Chat läuft im Design der Szene mit. Fragt jemand `!restzeit` oder `!filament`, antwortet das Plugin selbst.
Mit `!tipp 21:35` raten alle mit, wann der Druck fertig ist. Druckstart, Farbwechsel, Super Chats und neue Mitglieder
werden eingeblendet.

## Alles in einem Fenster

<img src="docs/bilder/fenster.webp" width="100%" alt="Fenster Werkzeuge › FilMaNH mit Verbindung, Druckern und Anzeige">

Drucker, YouTube, Automatik und jede Einblendung stellst du unter **Werkzeuge › FilMaNH** ein. Musik aus deinen eigenen
Dateien geht dort auch.

## Voraussetzungen

- Mac mit Apple Silicon, macOS 13 oder neuer
- OBS Studio 31 oder neuer (getestet mit 33.0.3)
- [FilMaNH](https://github.com/NikolausH76/FilMaNH) im selben Netz. Ab FilMaNH 1.2.7 geht alles auch, wenn FilMaNH auf
  einem anderen Rechner läuft; ältere Versionen brauchen FilMaNH auf demselben Mac für das 3D-Modell und die Angaben je
  Farbe.
- Für Chat und automatischen Stream: ein YouTube-Kanal mit Live-Streaming und ein eigenes Google-Cloud-Projekt (siehe
  [YouTube einrichten](YOUTUBE.md))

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

Bestehende Einstellungen aus älteren Versionen übernimmt das Plugin beim ersten Start in das Fenster.

Für Chat und automatischen Stream geht es weiter mit [YouTube einrichten](YOUTUBE.md).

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
Enthält `qrcode.js` von Kazuhiko Arase (MIT-Lizenz, Hinweis in der Datei) und die Schrift JetBrains Mono (OFL 1.1,
`data/design/JetBrainsMono-OFL.txt`).

## Fragen und Fehler

Am besten als [Issue](https://github.com/NikolausH76/FilMaNH-OBS/issues). Meldungen des Plugins stehen im Protokoll
von OBS (*Hilfe › Protokolldateien*) mit dem Präfix `[filmanh]`.
