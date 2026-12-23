# All features

[← Back to the start page](README.en.md) · [Deutsch](FUNKTIONEN.md)

The pictures show the German version.

## Camera

The printer’s live view, fetched through FilMaNH – no camera address, access code or format to enter. Video or still
images, depending on the printer; the plugin detects what arrives. If the picture comes in bursts over Wi-Fi (for example
through a FilMaNH Station), the plugin buffers one second and plays it out evenly, so the stream doesn’t stutter. The
camera only runs while its picture is in the program (FilMaNH 1.4.15 or later). If the scene already has a media source
with the camera picture, **Add to scene** puts the camera exactly in its place.

## Printer status

<img src="docs/bilder/druckerstatus.png" width="520" alt="Printer status panel, dark">

The panel shows state, job, progress, time left and finish time, the layer, nozzle and bed temperatures, the colours in
the AMS and the spool currently printing, with its remaining amount. It is drawn sharp at any size (50–300 %), dark or
light, with adjustable opacity and accent colour. Either a fixed printer or automatically the one that is printing.

<img src="docs/bilder/druckerstatus-hell.png" width="520" alt="Printer status panel, light">

## 3D model

<img src="docs/bilder/3d-modell.jpg" width="520" alt="3D model of a running print">

The toolpaths of the running print as a 3D model that grows with the print, layer by layer: what’s printed as glossy
plastic strands in the real filament colours, the current layer glowing, the rest as a blue hologram above, and below it a
glass build plate with a reflection. The camera moves calmly around the model and regularly flies close to the nozzle,
which redraws the current layer. When the print is done, the model builds up once more as a finale. Rotation speed,
viewing angle, size, prime tower, close-up and antialiasing are adjustable.

<img src="docs/bilder/3d-duese.jpg" width="520" alt="Close-up: the nozzle redraws the current layer">

## Ticker

<img src="docs/bilder/laufband.png" alt="Ticker at the bottom of the picture">

A line that runs smoothly along the bottom of the picture, only during a print:

- job, layer, percent, time left and finish time, print speed
- nozzle, bed and chamber temperatures
- per colour: how many layers to go, how many grams already printed
- the next colour change with layer and time
- cost so far and expected – filament, electricity and machine time
- humidity and temperature in the AMS
- warnings as a coloured capsule: spool probably won’t last, printer messages, pause

New values appear the next time an entry comes around, so nothing jumps while it is on screen.

## Events

<img src="docs/bilder/ereignisse.png" width="520" alt="Event overlays">

Short overlays when something happens during the print: print start, 25, 50 and 75 %, last layer, “Almost done!” five
minutes before the end, colour change, spool almost empty, resumed after a pause, finished. From YouTube: Super Chats and Super Stickers, new members, membership
milestones and gifted memberships. Each event can be turned off, and title and text can be changed (with placeholders such
as `{job}`, `{percent}` and `{time}`). Events that happen at the same time are shown one after another.

When the print stands still, a notice stays until it goes on: pause or cancelled, with the reason from the printer (such as
“filament has run out”) and the time that has passed since. If the camera picture freezes, it is dimmed and a notice says
that the camera is reconnecting.

At the end of the print, a **result card** shows print time, layers, filament per colour, cost, how much of it was purging
and prime tower, and how close FilMaNH’s forecast was compared with the slicer’s.

<img src="docs/bilder/ergebniskarte.png" width="520" alt="Result card at the end of the print">

## YouTube chat

<img src="docs/bilder/chat.png" width="360" alt="YouTube chat in its own design">

The YouTube live chat in the style of the other overlays, to place and scale as you like:

- Super Chats in the colour of their tier, new members highlighted, badges for owner, moderators and members, profile
  pictures
- What a moderator deletes on YouTube, or whom they ban, also disappears from the stream
- Filters: hide messages with links, blocked words, members only
- **Commands** answered with data from FilMaNH: `!filament`, `!print`, `!time`, `!cost`, `!temp`, `!printer`, `!commands` –
  as a card in the stream, optionally also in the YouTube chat
- **Guessing game**: viewers type `!tip 21:35` or `!tip +2:15` to guess when the print will be done (until it is half
  done). The ticker shows who is closest to the forecast; the result card names the winner.
- **Poll** (optional): before a colour change, a YouTube poll asks “Which color comes next?”; at the change, the stream
  shows the votes and the right colour

<img src="docs/bilder/umfrage.png" width="360" alt="Colour poll with the result in the stream">

## Start and end the stream automatically

<img src="docs/bilder/vorschaubild.jpg" width="520" alt="YouTube thumbnail with 3D model and print details">

When a print starts on the chosen printer, the plugin creates a YouTube broadcast – with title and description from
templates, the visibility you choose, and a thumbnail (above): the 3D model of the print, rendered like printed plastic in
the real filament colours, with name, printer, print time, cost, layers, filament and colours, optionally with your own
logo at the top left. Then it enters the stream key in OBS and starts the stream. When the print is finished, it ends the
stream; YouTube closes the broadcast by itself.

- Only the chosen printer triggers it, and only from a minimum duration – short test prints don’t start a stream.
- Each print once: if you end the stream by hand, it doesn’t come back for that print.
- If OBS crashes during a print, the same broadcast continues after the restart.
- Scenes switch by themselves: one for printing, one for pause or cancelled, one for finished.
- The end waits for the finale: the model and the result card are shown before the stream closes.
- **Chapters**: after the stream, the moments of the print (start, first layer, 25/50/75 %, pause, finished, result) are
  added to the description as timestamps; YouTube turns them into chapters. Your own text stays.
- A window tells you when something doesn’t work – and a day before the YouTube sign-in expires.

<img src="docs/bilder/fenster-automatik.png" width="640" alt="Tools › FilMaNH window: stream automation">

## Transitions

A wipe in the FilMaNH look runs across the picture on automatic scene switches. An intro opens the stream, an outro closes
it with the name of the finished print. Each one can be turned off, and previewed in the window while you’re not live.

<img src="docs/bilder/uebergang.jpg" width="520" alt="Intro at the start of the stream">

## Promotion for FilMaNH

<img src="docs/bilder/werbung.png" width="720" alt="Lower thirds: brand, feature, live print">

<img src="docs/bilder/werbung-karten.png" width="560" alt="Card with QR code and finish card">

Animated spots at intervals: the brand, six FilMaNH features, a card with a QR code, the running print with usage and
material cost – and a finish card at the end. Interval, duration, positions, texts and colour are adjustable; the spots
pause during the countdown to the end of the stream.

## Music

A background playlist from your own files (MP3, M4A/AAC, WAV, AIFF, FLAC, CAF), with loop, shuffle and the OBS media
controls. No music is included – you choose it yourself, in the window under *Overlays*.
