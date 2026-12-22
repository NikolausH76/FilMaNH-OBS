# YouTube einrichten

[← Zurück zur Startseite](README.md) · [English](YOUTUBE.en.md)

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
