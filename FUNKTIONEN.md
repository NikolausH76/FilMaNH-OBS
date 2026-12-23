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

Die Werkzeugwege des laufenden Drucks als 3D-Modell, das Schicht für Schicht mit dem Druck wächst: Gedrucktes als
glänzende Kunststoff-Stränge in den echten Filamentfarben, die aktuelle Schicht glüht, der Rest steht als blaues
Hologramm darüber, darunter eine gläserne Druckplatte mit Spiegelung. Die Kamera fährt ruhig ums Modell und fliegt
regelmäßig an die Düse heran, die die aktuelle Schicht nachzeichnet. Ist der Druck fertig, baut sich das Modell als
Finale noch einmal auf. Drehgeschwindigkeit, Blickwinkel, Größe, Spülturm, Nahaufnahme und Kantenglättung sind
einstellbar.

<img src="docs/bilder/3d-duese.jpg" width="520" alt="Nahaufnahme: Die Düse zeichnet die aktuelle Schicht nach">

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

Kurze Einblendungen, wenn beim Druck etwas passiert: Druckstart, 25, 50 und 75 %, letzte Schicht, „Gleich fertig!“
fünf Minuten vor dem Ende, Farbwechsel, Spule fast leer, weiter nach einer Pause, fertig. Dazu von YouTube: Super Chats
und Super Sticker, neue Mitglieder, Mitglieds-Jubiläen und verschenkte Mitgliedschaften. Jedes Ereignis ist einzeln
abschaltbar, Titel und Text sind frei einstellbar (mit Platzhaltern wie `{auftrag}`, `{prozent}`, `{restzeit}`, `{name}`,
`{betrag}`). Was gleichzeitig passiert, kommt nacheinander.

Steht der Druck still, bleibt ein Hinweis stehen, bis es weitergeht: Pause oder Abbruch mit dem Grund vom Drucker
(etwa „Filament ist ausgegangen“) und der Zeit, die seitdem vergangen ist. Hängt das Kamerabild, wird es abgedunkelt
und der Hinweis „Kamera verbindet neu“ erscheint.

Am Druckende zeigt eine **Ergebniskarte** Druckzeit, Schichten, Filament je Farbe, Kosten, wie viel davon Spülen und
Spülturm waren, und wie genau die Prognose von FilMaNH gegen die des Slicers lag.

<img src="docs/bilder/ergebniskarte.png" width="520" alt="Ergebniskarte am Druckende">

## YouTube-Chat

<img src="docs/bilder/chat.png" width="360" alt="YouTube-Chat im eigenen Design">

Der Live-Chat von YouTube im Stil der übrigen Einblendungen – frei platzier- und skalierbar:

- Super Chats in der Farbe ihrer Stufe, neue Mitglieder hervorgehoben, Kennzeichen für Inhaber, Moderatoren und
  Mitglieder, Profilbilder
- Was ein Moderator auf YouTube löscht oder wen er sperrt, verschwindet auch im Stream
- Filter: Nachrichten mit Links ausblenden, gesperrte Wörter, nur Mitglieder
- **Befehle**, die das Plugin mit Daten aus FilMaNH beantwortet: `!filament`, `!druck`, `!restzeit`, `!kosten`,
  `!temp`, `!drucker`, `!befehle` – als Karte im Stream, auf Wunsch auch im YouTube-Chat
- **Tippspiel**: Zuschauer tippen mit `!tipp 21:35` oder `!tipp +2:15`, wann der Druck fertig ist (bis zur Hälfte
  des Drucks). Das Laufband zeigt, wer der Prognose am nächsten ist; die Ergebniskarte nennt den Sieger.
- **Umfrage** (wahlweise): vor einem Farbwechsel fragt eine YouTube-Umfrage „Welche Farbe kommt als Nächstes?“; beim
  Wechsel zeigt der Stream die Stimmen und die richtige Farbe

<img src="docs/bilder/umfrage.png" width="360" alt="Farb-Umfrage mit Ergebnis im Stream">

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
- Das Ende wartet das Finale ab: Modell und Ergebniskarte laufen noch, bevor der Stream schließt.
- **Kapitel**: Nach dem Stream stehen die Momente des Drucks (Start, erste Schicht, 25/50/75 %, Pause, fertig,
  Ergebnis) als Zeitmarken in der Beschreibung; YouTube macht daraus Kapitel. Dein eigener Text bleibt.
- Ein Hinweisfenster meldet, wenn etwas nicht klappt – und einen Tag bevor die YouTube-Anmeldung abläuft.

<img src="docs/bilder/fenster-automatik.png" width="640" alt="Fenster Werkzeuge › FilMaNH: Stream-Automatik">

## Übergänge

Wechselt die Szene von selbst, läuft ein Wischer im Stil von FilMaNH über das Bild. Ein Vorspann eröffnet den Stream, ein
Abspann mit dem Namen des fertigen Drucks beendet ihn. Alles ist einzeln abschaltbar und lässt sich im Fenster ansehen,
solange du nicht live bist.

<img src="docs/bilder/uebergang.jpg" width="520" alt="Vorspann beim Start des Streams">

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
