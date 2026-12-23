<p align="center"><a href="README.md">Deutsch</a> · <b>English</b></p>

<h1 align="center"><img src="docs/bilder/titel-en.webp" width="100%" alt="FilMaNH for OBS – Your print, live on stream."></h1>

<p align="center">
  <a href="https://github.com/NikolausH76/FilMaNH-OBS/releases/latest"><img src="https://img.shields.io/badge/macOS-Download-2A59D6?style=for-the-badge" alt="Download for macOS"></a>
  <a href="https://github.com/NikolausH76/FilMaNH/blob/main/README.en.md"><img src="https://img.shields.io/badge/Mac_·_Windows_·_Android-FilMaNH-2A59D6?style=for-the-badge" alt="FilMaNH for Mac, Windows and Android"></a>
</p>

<p align="center">
  Free · open source · Mac with Apple Silicon · OBS Studio 31 or later<br>
  <a href="FEATURES.md">All features</a> · <a href="YOUTUBE.en.md">Set up YouTube</a> · <a href="https://github.com/NikolausH76/FilMaNH-OBS/releases">What’s new</a> · <a href="https://ko-fi.com/filmanh">Support</a>
</p>

You stream your 3D prints? Then show your viewers what’s happening. The plugin gets everything live from
[FilMaNH](https://github.com/NikolausH76/FilMaNH/blob/main/README.en.md), the filament manager for 3D printers. There’s nothing to type in. The plugin speaks English and German;
the pictures here show the German version.

## A finished scene with one click

<img src="docs/bilder/szene-en.webp" width="100%" alt="Example scene with camera, printer status, 3D model, chat and ticker">

Camera, printer status, a 3D model that grows with the print, chat and ticker: **Set up scenes** creates it all. After
that you can move, resize or leave out any part.

## The stream starts with the print

<img src="docs/bilder/automatik.webp" width="100%" alt="YouTube thumbnail with 3D model and print details">

When a print starts, the plugin creates the YouTube broadcast with a title, a description and this thumbnail. When the
print is finished, the stream ends too. Short test prints are skipped.

## A finale for every print

<img src="docs/bilder/finale-en.webp" width="100%" alt="3D model and result card at the end of the print">

During the print, the 3D model grows along and the current layer glows. At the end it builds up once more, and a card
shows print time, filament, cost and how close the forecast was.

## Your viewers join in

<img src="docs/bilder/chat-en.webp" width="100%" alt="YouTube chat, colour poll and Super Chat in the design of the scene">

The YouTube chat runs in the design of your scene. If someone asks `!time` or `!filament`, the plugin answers by itself.
With `!tip 21:35`, everyone can guess when the print will be done. Print starts, colour changes, Super Chats and new
members appear as overlays.

## Everything in one window

<img src="docs/bilder/fenster.webp" width="100%" alt="Tools › FilMaNH window with connection, printers and display">

Printers, YouTube, automation and every overlay are set under **Tools › FilMaNH**. Music from your own files works there,
too.

## Requirements

- Mac with Apple Silicon, macOS 13 or later
- OBS Studio 31 or later (tested with 33.0.3)
- [FilMaNH](https://github.com/NikolausH76/FilMaNH/blob/main/README.en.md) on the same network. From FilMaNH 1.2.7 on, everything also works with FilMaNH on another computer; older
  versions need FilMaNH on the same Mac for the 3D model and the details per colour.
- For chat and automatic streams: a YouTube channel with live streaming and your own Google Cloud project (see
  [Set up YouTube](YOUTUBE.en.md))

## Install

1. Quit OBS.
2. Download the DMG from the [releases](https://github.com/NikolausH76/FilMaNH-OBS/releases/latest) and open it.
3. Copy `filmanh-obs.plugin` to `~/Library/Application Support/obs-studio/plugins/` (in Finder: *Go › Go to Folder …*;
   create the `plugins` folder if needed).
4. Start OBS.

The DMG is signed and notarized by Apple. To remove the plugin, click **Unpair** in the **Tools › FilMaNH** window, then
delete the plugin folder.

## First steps

1. Start OBS. On first launch the **FilMaNH** window opens (later under *Tools › FilMaNH*).
2. In FilMaNH, open *Settings › Phone › Show QR code* and click **Pair** in the window. The plugin reads the QR code from
   the FilMaNH window by itself (OBS needs the *Screen & System Audio Recording* permission for this). If FilMaNH runs on
   another computer, copy a picture of the QR code to the clipboard and click **Pair**. If a
   [FilMaNH Station](https://github.com/NikolausH76/FilMaNH-Station/blob/main/README.en.md) is the main device, FilMaNH shows the station’s QR code there and the
   plugin pairs with the station. If the station becomes the main device later, pair once more.
3. Click **Set up scenes**. This creates scenes for printing, print finished and problem with the camera and all overlays,
   and switches between them automatically. If you’d rather build your own, every overlay has **Add to scene**.

On first launch the plugin takes over existing settings from older versions.

For chat and automatic streams, continue with [Set up YouTube](YOUTUBE.en.md).

## Privacy

- Pairing, YouTube secret and sign-in are stored only in the macOS keychain, never in the scene collection.
- The plugin talks to FilMaNH on your home network (with a pinned certificate) and to Google’s YouTube API, and to nobody
  else.
- The computer name from FilMaNH never appears on screen.

## Build it yourself

You need the Xcode Command Line Tools, CMake, optionally Ninja, and OBS in `/Applications/OBS.app` (otherwise set
`OBS_APP`).

```sh
scripts/install.sh
```

The script fetches the headers matching the installed OBS version, builds the plugin and puts it in the OBS plugin
folder. `tools/` contains development tools: stand-ins for FilMaNH and YouTube, a headless OBS test host that draws a
source as a PNG, and a generator for test toolpaths.

## License

GPL-2.0-or-later, see [LICENSE](LICENSE). OBS plugins link libobs, which is under GPL-2.0. Contains `qrcode.js` by
Kazuhiko Arase (MIT license, notice in the file) and the font JetBrains Mono (OFL 1.1,
`data/design/JetBrainsMono-OFL.txt`).

## Questions and bugs

Please open an [issue](https://github.com/NikolausH76/FilMaNH-OBS/issues). The plugin’s messages are in the OBS log (*Help › Log Files*) with the prefix
`[filmanh]`.
