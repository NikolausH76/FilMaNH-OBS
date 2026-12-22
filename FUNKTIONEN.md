# Alle Funktionen

[← Zurück zur Startseite](README.md) · [English](FEATURES.md)

## Kamera

Das Live-Bild des Druckers, geholt über FilMaNH – keine Kamera-Adresse, kein Zugangscode, kein Format zum Eintragen.
Video oder Einzelbilder, je nach Drucker; das Plugin erkennt selbst, was ankommt. Kommt das Bild über WLAN in Schüben
an (etwa über eine FilMaNH Station), hält das Plugin eine Sekunde vor und gibt es gleichmäßig weiter – der Stream
ruckelt nicht. Die Kamera läuft nur, solange das Bild im Programm ist (ab FilMaNH 1.4.15). Liegt in der Szene schon
eine Medienquelle mit dem Kamerabild, setzt **Zur Szene hinzufügen** die Kamera genau an ihre Stelle.

## Druckerstatus

<img src="docs/bilder/druckerstatus.png" width="520" alt="Druckerstatus-Tafel, dunkel">

Die Tafel zeigt Zustand, Auftrag, Fortschritt, Restzeit und Uhrzeit des Endes, die Schicht, die Temperaturen von Düse
und Bett, die Farben im AMS und die Spule, aus der gerade gedruckt wird – mit Restmenge. Sie wird scharf in jeder
Größe gezeichnet (50–300 %), dunkel oder hell, mit einstellbarer Deckkraft und Akzentfarbe. Wahlweise ein fester
Drucker oder automatisch der, der gerade druckt.

<img src="docs/bilder/druckerstatus-hell.png" width="520" alt="Druckerstatus-Tafel, hell">

## 3D-Modell

<img src="docs/bilder/3d-modell.jpg" width="520" alt="3D-Modell eines laufenden Drucks">

Die Werkzeugwege des laufenden Drucks als drehendes 3D-Modell, das Schicht für Schicht mit dem Druck wächst:
Gedrucktes in den echten Filamentfarben, der Rest blass, darunter die Druckplatte. Drehgeschwindigkeit,
Blickwinkel, Größe, Spülturm und Kantenglättung sind einstellbar.

## Laufband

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

## Ereignisse

<img src="docs/bilder/ereignisse.png" width="520" alt="Einblendungen bei Ereignissen">

Kurze Einblendungen, wenn beim Druck etwas passiert: Druckstart, 25, 50 und 75 %, letzte Schicht, Farbwechsel, Spule
fast leer, Pause und weiter, Abbruch, fertig. Dazu von YouTube: Super Chats und Super Sticker, neue Mitglieder,
Mitglieds-Jubiläen und verschenkte Mitgliedschaften. Jedes Ereignis ist einzeln abschaltbar, Titel und Text sind frei
einstellbar (mit Platzhaltern wie `{auftrag}`, `{prozent}`, `{restzeit}`, `{name}`, `{betrag}`). Was gleichzeitig
passiert, kommt nacheinander.

## YouTube-Chat

<img src="docs/bilder/chat.png" width="360" alt="YouTube-Chat im eigenen Design">

Der Live-Chat von YouTube im Stil der übrigen Einblendungen – frei platzier- und skalierbar:

- Super Chats in der Farbe ihrer Stufe, neue Mitglieder hervorgehoben, Kennzeichen für Inhaber, Moderatoren und
  Mitglieder, Profilbilder
- Was ein Moderator auf YouTube löscht oder wen er sperrt, verschwindet auch im Stream
- Filter: Nachrichten mit Links ausblenden, gesperrte Wörter, nur Mitglieder
- **Befehle**, die das Plugin mit Daten aus FilMaNH beantwortet: `!filament`, `!druck`, `!restzeit`, `!kosten`,
  `!temp`, `!drucker`, `!befehle` – als Karte im Stream, auf Wunsch auch im YouTube-Chat

## Stream automatisch starten und beenden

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

## Werbung für FilMaNH

<img src="docs/bilder/werbung.png" width="720" alt="Bauchbinden: Marke, Funktion, Live-Druck">

<img src="docs/bilder/werbung-karten.png" width="560" alt="Karte mit QR-Code und Abschlusskarte">

Animierte Spots im Takt: die Marke, sechs Funktionen von FilMaNH, eine Karte mit QR-Code, der laufende Druck mit
Verbrauch und Materialkosten – und am Ende eine Abschlusskarte. Takt, Sichtdauer, Positionen, Texte und Farbe sind
einstellbar; während des Countdowns zum Stream-Ende setzt die Werbung aus.

## Musik

Eine Playlist im Hintergrund aus deinen eigenen Dateien (MP3, M4A/AAC, WAV, AIFF, FLAC, CAF), mit Dauerschleife,
Zufall und der Mediensteuerung von OBS. Musik ist nicht dabei – du wählst sie selbst, im Fenster unter
*Einblendungen › Musik*.
