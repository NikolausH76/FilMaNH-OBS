// Settings for the standalone FilMaNH ad browser source (werbung.html).
// After editing, right-click the browser source in OBS › „Refresh“.

window.FILMANH_WERBUNG = {
	// Interval between spots (minutes) and how long each stays visible (seconds)
	alleMinuten: 3,
	dauerSekunden: 12,
	// First spot this many seconds after the source loads
	ersteNachSekunden: 20,

	// Spots rotate in this order: "marke", "funktion" (next entry of funktionen each time), "karte"
	reihenfolge: ["marke", "funktion", "karte", "funktion"],

	// Lower third (1200×150): "unten-rechts", "unten-mitte", "unten-links", "oben-rechts", "oben-mitte", "oben-links"
	position: "unten-rechts",
	// Card (480×400): "rechts-mitte", "links-mitte", "unten-rechts", "unten-links", "oben-rechts", "oben-links"
	kartePosition: "rechts-mitte",

	// Link for the QR code and the text shown with it
	link: "https://github.com/NikolausH76/FilMaNH",
	linkText: "github.com/NikolausH76/FilMaNH",

	marke: {
		titel: "FilMaNH",
		slogan: "Dein Filament. Immer im Blick.",
		zeile: "Kostenlos für Mac & Windows · mit App für iPhone & Android",
	},

	// Spots of type "funktion". symbol: "scan", "waage", "euro", "ams", "handy", "lokal"
	funktionen: [
		{ symbol: "scan", titel: "Spule scannen – fertig", text: "EAN oder Etikett scannen, FilMaNH legt die Spule mit allen Daten an." },
		{ symbol: "waage", titel: "Verbrauch bucht sich selbst", text: "Jeder Druck wird automatisch abgezogen – aufs Gramm genau." },
		{ symbol: "euro", titel: "Was kostet der Druck?", text: "Material, Strom und Maschinenzeit – für jeden Druck ausgerechnet." },
		{ symbol: "ams", titel: "Das AMS im Blick", text: "Welche Spule steckt wo, wie viel ist noch drauf, wie feucht ist es?" },
		{ symbol: "handy", titel: "Auch auf dem Handy", text: "Scannen, wiegen, nachsehen – mit der App für iPhone und Android." },
		{ symbol: "lokal", titel: "Ohne Cloud, ohne Konto", text: "Alles bleibt auf deinem Rechner – kein Abo, keine Anmeldung." },
	],

	karte: {
		titel: "Jetzt kostenlos laden",
		text: "Filament-Manager für Bambu Lab und Snapmaker U1",
		zeile: "Mac · Windows · iPhone · Android",
	},
};
