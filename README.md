# FilMaNH for OBS Studio

*Deutsch: [README.de.md](README.de.md)*

A native OBS Studio plugin for macOS that brings live data from [FilMaNH](https://github.com/NikolausH76/FilMaNH),
the filament manager for Bambu Lab printers, into your stream: printer status, a growing 3D model of the current
print, a ticker, event pop-ups, your YouTube chat in your own design – and a stream that starts by itself when a
print begins and ends when it is done.

![Printer status](docs/overlay-beispiel.png)

The plugin pairs with FilMaNH like a phone does (FilMaNH › Settings › Phone) and only reads from it. FilMaNH itself is
not changed.

## Sources

| Source | What it shows |
|---|---|
| **FilMaNH Printer Status** | State, job, progress, time left and finish time, layer, AMS colors, the active spool, temperatures. Also the automation: stop the stream after the print, switch scenes. |
| **FilMaNH 3D Model** | The toolpaths of the running print as a rotating 3D model that grows layer by layer in the filament colors. |
| **FilMaNH Ticker** | A line running along the bottom: progress, temperatures, layers and grams per color, next color change, costs, AMS humidity, warnings. |
| **FilMaNH Events** | Short pop-ups: print started, 25/50/75 %, last layer, color change, spool almost empty, paused, failed, finished – and Super Chats or new members from YouTube. |
| **FilMaNH Promotion** | Animated spots for FilMaNH (brand, features, QR code card, live print, closing card). |
| **FilMaNH Chat** | The YouTube live chat in your own design, chat commands like `!filament`, `!time`, `!cost`, and the automatic start of the stream. |
| **FilMaNH Music** | A background playlist from your own files (MP3, M4A/AAC, WAV, AIFF, FLAC, CAF). No music is included. |

All texts are available in English and German.

## Requirements

- Mac with Apple Silicon, macOS 13 or later, OBS Studio 31 or later (tested with 33.0.1)
- FilMaNH in the same network. With FilMaNH 1.2.7 or later everything works with FilMaNH on any computer (the plugin
  fetches the 3D data of a print over the paired connection); older versions need FilMaNH on the same Mac for the 3D
  model and the per-color details.

## Install

Download the DMG from the releases, open it and copy `filmanh-obs.plugin` to
`~/Library/Application Support/obs-studio/plugins/` (in Finder: *Go › Go to Folder…*). Then restart OBS.

To remove it: click **Unpair** in the Printer Status source, then delete the plugin folder.

## Getting started

1. Add a **FilMaNH Printer Status** source.
2. In FilMaNH open *Settings › Phone › Show QR code*, then click **Pair** in the source's properties. The plugin reads
   the QR code from the FilMaNH window (OBS needs the *Screen & System Audio Recording* permission). If FilMaNH runs on
   another computer, copy an image of the QR code to the clipboard and click **Pair**; only home network addresses
   are accepted.
3. Add the other sources as you like. All of them share the one pairing.

The pairing key is stored in the macOS keychain ("FilMaNH (OBS-Plugin)").

## YouTube

The chat, the chat commands and the automatic broadcast use the YouTube Data API v3 with **your own Google Cloud
project** (no shared keys):

1. At <https://console.cloud.google.com> create a project and enable the **YouTube Data API v3**.
2. In *Google Auth Platform*: app name, support e-mail, audience **External**, add your Google account as a test user.
3. Create an OAuth client of type **Desktop app**.
4. In the **FilMaNH Chat** source enter client ID and secret, tick *Allow writing answers to the chat* (needed for
   replies and for creating broadcasts), and click **Sign in to YouTube**.

While the project is in *Testing*, Google expires the sign-in after 7 days; the plugin warns a day before. Client
secret and sign-in are kept in the keychain, never in the scene collection. Google allows 10,000 quota units per
day; reading the chat costs 5 per request, and the plugin spreads its budget over the expected stream length.

### Start the stream automatically

In **FilMaNH Chat › Start the stream automatically (YouTube)**: when a print starts on the chosen printer (or is
already running when OBS starts) and at least the set time is left, the plugin

1. creates a broadcast on YouTube (title and description from templates, visibility, starts and ends with the
   stream), bound to its own reusable stream key "FilMaNH",
2. enters that key in OBS and starts streaming,
3. uploads a 1280 × 720 thumbnail of the print's 3D model.

Stop it with *Stop the stream automatically after the print* in the Printer Status source. Each print starts the
stream once: if you stop it by hand, it stays off for that print. Placeholders: `{model}`, `{printer}`, `{job}`,
`{material}`, `{time}`; an empty field means the default text.

Requirement: no account may be connected in OBS under *Settings › Stream* (OBS would ask for a manually prepared
broadcast). After *Disconnect account*, quit and restart OBS once – OBS only stores this when it quits.

## Build from source

Requirements: Xcode Command Line Tools, CMake, optionally Ninja, OBS in `/Applications/OBS.app` (or set `OBS_APP`).

```sh
scripts/install.sh
```

The script fetches the libobs headers matching the installed OBS, builds the plugin and installs it into the OBS
plugin folder.

Development tools in `tools/`: mock servers for FilMaNH and YouTube, a headless libobs host that loads the plugin
and renders a source to PNG, and a generator for test toolpaths. See the headers of those files.

## Privacy

- Pairing key, YouTube client secret and sign-in are stored in the macOS keychain only.
- The plugin talks to FilMaNH in your home network (pinned certificate) and to Google's YouTube API, nothing else.
- The computer name from FilMaNH is never shown in the picture.

## License

GPL-2.0-or-later, see [LICENSE](LICENSE). OBS Studio plugins link against libobs, which is GPL-2.0.

Includes `data/werbung/qrcode.js` by Kazuhiko Arase (MIT license, notice in the file).
