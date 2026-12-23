(() => {
	"use strict";

	const STANDARD = {
		alleMinuten: 3,
		dauerSekunden: 12,
		ersteNachSekunden: 20,
		reihenfolge: ["marke", "funktion", "karte", "funktion"],
		position: "unten-rechts",
		kartePosition: "rechts-mitte",
		link: "https://github.com/NikolausH76/FilMaNH",
		linkText: "github.com/NikolausH76/FilMaNH",
		marke: { titel: "FilMaNH", slogan: "", zeile: "" },
		funktionen: [],
		karte: { titel: "", text: "", zeile: "" },
	};
	const eigene = window.FILMANH_WERBUNG || {};
	const cfg = Object.assign({}, STANDARD, eigene);
	cfg.marke = Object.assign({}, STANDARD.marke, eigene.marke || {});
	cfg.karte = Object.assign({}, STANDARD.karte, eigene.karte || {});
	if (!Array.isArray(cfg.funktionen)) cfg.funktionen = [];
	if (!Array.isArray(cfg.reihenfolge) || !cfg.reihenfolge.length) cfg.reihenfolge = STANDARD.reihenfolge;
	// Clamp numbers so a typo in einstellungen.js cannot cause a tight loop
	const zahl = (v, min, max, sonst) => (Number.isFinite(Number(v)) ? Math.min(max, Math.max(min, Number(v))) : sonst);
	cfg.alleMinuten = zahl(cfg.alleMinuten, 0.25, 600, STANDARD.alleMinuten);
	cfg.dauerSekunden = zahl(cfg.dauerSekunden, 2, 600, STANDARD.dauerSekunden);
	cfg.ersteNachSekunden = zahl(cfg.ersteNachSekunden, 0, 3600, STANDARD.ersteNachSekunden);
	const POSITIONEN = ["unten-rechts", "unten-mitte", "unten-links", "oben-rechts", "oben-mitte", "oben-links", "rechts-mitte", "links-mitte"];
	const ARTEN = ["marke", "funktion", "karte", "live", "ende", "ereignis", "finale"];
	if (!POSITIONEN.includes(cfg.position)) cfg.position = STANDARD.position;
	if (!POSITIONEN.includes(cfg.kartePosition)) cfg.kartePosition = STANDARD.kartePosition;

	const EIN = "cubic-bezier(.16, 1, .3, 1)";
	const AUS = "cubic-bezier(.7, 0, .84, 0)";
	const esc = (s) =>
		String(s ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);
	const warte = (ms) => new Promise((r) => setTimeout(r, ms));
	const text = (v) => (typeof v === "string" ? v : "");
	const fertig = (anims) => Promise.all(anims.map((a) => a.finished.catch(() => {})));
	let nr = 0;

	// ---------- 3D parts (drei-d.js) ----------

	const { LOGO_ANTEIL, ringTeile, zeichneRing, zeichneSpule, logoZeichnen } = window.FilmanhDreiD;

	async function ringWachsen(canvas, ziel, verzoegerung, dauer, optionen) {
		const teile = await ringTeile();
		zeichneRing(canvas, teile, 0, optionen);
		await warte(verzoegerung);
		const start = performance.now();
		await new Promise((fertig) => {
			const schritt = (jetzt) => {
				if (!canvas.isConnected) return fertig();
				const t = Math.min(1, (jetzt - start) / dauer);
				zeichneRing(canvas, teile, ziel * (1 - Math.pow(1 - t, 3)), optionen);
				if (t < 1) requestAnimationFrame(schritt);
				else fertig();
			};
			requestAnimationFrame(schritt);
		});
	}

	// Pixel size of a canvas: twice its CSS size, so it stays sharp when the source is scaled up
	const leinwand = (klasse, css, daten = "") =>
		`<canvas class="${klasse}" width="${css * 2}" height="${css * 2}" style="width:${css}px;height:${css}px"${daten}></canvas>`;

	// FilMaNH logo in 3D; it draws itself when the spot comes in
	const logo = (klasse = "", css = 110) => leinwand(`logo3d ${klasse}`, css, " data-logo");

	const hex = (v) => (typeof v === "string" && /^#[0-9a-fA-F]{6}$/.test(v) ? v : "");

	const spule = (klasse, css, stufe, farbe) =>
		leinwand(`spule3d ${klasse}`, css, ` data-stufe="${stufe}" data-farbe="${esc(farbe)}"`);

	// Draw all 3D parts of a new spot (before it comes in, so nothing pops up late)
	async function dreiD(el) {
		const teile = await ringTeile();
		el.querySelectorAll("canvas[data-logo]").forEach((c) => zeichneRing(c, teile, LOGO_ANTEIL, { nabe: true }));
		await Promise.all(
			[...el.querySelectorAll("canvas.spule3d")].map((c) => zeichneSpule(c, Number(c.dataset.stufe) || 0, c.dataset.farbe ? [c.dataset.farbe] : []))
		);
	}

	// ---------- Icons ----------

	const SYMBOLE = {
		scan: [
			"M6 14V8a2 2 0 0 1 2-2h6",
			"M34 6h6a2 2 0 0 1 2 2v6",
			"M42 34v6a2 2 0 0 1-2 2h-6",
			"M14 42H8a2 2 0 0 1-2-2v-6",
			"M14 16v16",
			"M18 16v16",
			"M23 16v16",
			"M27 16v16",
			"M30 16v16",
			"M34 16v16",
		],
		waage: ["M24 8v30", "M15 40h18", "M8 14h32", "M8 14 3 25a5 5 0 0 0 10 0Z", "M40 14l-5 11a5 5 0 0 0 10 0Z", "M24 8a2.5 2.5 0 1 0 0 .1"],
		euro: ["M24 6a18 18 0 1 1 0 36a18 18 0 1 1 0-36", "M30.5 17a9 9 0 1 0 0 14", "M14.5 22h12", "M14.5 26.5h12"],
		ams: ["M6 12h8v24H6Z", "M16 12h8v24h-8Z", "M26 12h8v24h-8Z", "M36 12h8v24h-8Z", "M4 41h40"],
		handy: [
			"M15 4h18a3 3 0 0 1 3 3v34a3 3 0 0 1-3 3H15a3 3 0 0 1-3-3V7a3 3 0 0 1 3-3Z",
			"M21 39h6",
			"M18 13v11",
			"M21 13v11",
			"M25 13v11",
			"M28 13v11",
			"M30.5 13v11",
		],
		lokal: ["M14 35h20a8 8 0 0 0 1.5-15.9A11 11 0 0 0 13.6 20.2 7.5 7.5 0 0 0 14 35Z", "M7 7l34 34"],
		// Events
		kamera: ["M6 15h8l3-5h14l3 5h8v24H6Z", "M24 18a8 8 0 1 1 0 16a8 8 0 1 1 0-16"],
		start: ["M24 6a18 18 0 1 1 0 36a18 18 0 1 1 0-36", "M20 16v16l13-8Z"],
		pause: ["M24 6a18 18 0 1 1 0 36a18 18 0 1 1 0-36", "M20 17v14", "M28 17v14"],
		abbruch: ["M24 6a18 18 0 1 1 0 36a18 18 0 1 1 0-36", "M18 18l12 12", "M30 18l-12 12"],
		fertig: ["M24 6a18 18 0 1 1 0 36a18 18 0 1 1 0-36", "M16 24.5l6 6 11-12"],
		uhr: ["M24 6a18 18 0 1 1 0 36a18 18 0 1 1 0-36", "M24 14v10l7 5"], // almost done
		warnung: ["M24 7 43 40H5Z", "M24 19v10", "M24 34v.5"],
		schicht: ["M24 8 42 17 24 26 6 17Z", "M6 25l18 9 18-9", "M6 33l18 9 18-9"],
		farbe: ["M24 6c7 9 13 15.5 13 22a13 13 0 0 1-26 0c0-6.5 6-13 13-22Z", "M18 30a6 6 0 0 0 6 6"], // drop (colour change, colour unknown)
		ring: ["M12 42V7", "M12 8h22l-5 7 5 7H12"], // flag (milestone without percentage)
		herz: ["M24 40S7 30 7 18a8.5 8.5 0 0 1 17-2 8.5 8.5 0 0 1 17 2c0 12-17 22-17 22Z"],
		stern: ["M24 6l5.3 11.6 12.7 1.4-9.5 8.6 2.7 12.4L24 33.6 12.8 40l2.7-12.4L6 19l12.7-1.4Z"],
		geschenk: ["M8 20h32v8H8Z", "M11 28h26v14H11Z", "M24 20v22", "M24 20c-3-6-11-9-11-3s8 3 11 3", "M24 20c3-6 11-9 11-3s-8 3-11 3"],
	};
	const PUNKTE = { ams: [[20, 30]] };

	function symbol(name) {
		const eigen = Object.hasOwn(SYMBOLE, name) ? name : "scan";
		const pfade = SYMBOLE[eigen];
		const punkte = (PUNKTE[eigen] || []).map(([x, y]) => `<circle class="punkt" cx="${x}" cy="${y}" r="3"/>`).join("");
		return `<svg viewBox="0 0 48 48" aria-hidden="true">${pfade
			.map((d) => `<path class="linie" d="${d}" pathLength="1" stroke-dasharray="1" stroke-dashoffset="0"/>`)
			.join("")}${punkte}</svg>`;
	}

	// ---------- QR code (qrcode.js); modules grouped by diagonal for the wave animation ----------

	function qrSvg(inhalt) {
		if (typeof qrcode !== "function" || !inhalt) return "";
		// qrcode.js encodes only the low byte of each char by default; switch to UTF-8
		if (qrcode.stringToBytesFuncs && qrcode.stringToBytesFuncs["UTF-8"]) qrcode.stringToBytes = qrcode.stringToBytesFuncs["UTF-8"];
		const q = qrcode(0, "M");
		try {
			q.addData(inhalt);
			q.make();
		} catch (e) {
			return ""; // too long for a QR code: card without code
		}
		const n = q.getModuleCount();
		const diagonalen = [];
		for (let r = 0; r < n; r++)
			for (let c = 0; c < n; c++)
				if (q.isDark(r, c)) (diagonalen[r + c] ||= []).push(`M${c} ${r}h1v1h-1z`);
		const gruppen = diagonalen
			.map((d, i) => (d ? `<path class="qr-welle" data-i="${i}" d="${d.join("")}"/>` : ""))
			.join("");
		return `<svg viewBox="0 0 ${n} ${n}" shape-rendering="crispEdges" aria-hidden="true"><g fill="#111317">${gruppen}</g></svg>`;
	}

	// ---------- Spots ----------

	const seite = (pos) => (String(pos).includes("links") ? "links" : "rechts");

	// Glass surface with light sweep and the bar that runs down; content sits above it and may stick out
	const FLAECHE = `<div class="flaeche"><div class="glanz"></div><div class="leiste"></div></div>`;

	function baueMarke() {
		const el = document.createElement("div");
		el.className = `spot binde marke pos-${cfg.position}`;
		el.innerHTML = `${FLAECHE}${logo("gross", 188)}
			<div class="texte">
				<div class="titel" data-ein>${esc(cfg.marke.titel)}</div>
				${cfg.marke.slogan ? `<div class="slogan" data-ein>${esc(cfg.marke.slogan)}</div>` : ""}
				${cfg.marke.zeile ? `<div class="zeile" data-ein>${esc(cfg.marke.zeile)}</div>` : ""}
			</div>
			${cfg.linkText ? `<div class="pille" data-pille>${esc(cfg.linkText)}</div>` : ""}`;
		return { el, typ: "binde", seite: seite(cfg.position) };
	}

	function baueFunktion(index, objekt) {
		const liste = cfg.funktionen.length ? cfg.funktionen : [{ symbol: "scan", titel: cfg.marke.titel, text: cfg.marke.slogan }];
		const i = Number.isInteger(index) ? index : 0;
		const f = objekt && typeof objekt === "object" ? objekt : liste[((i % liste.length) + liste.length) % liste.length];
		const el = document.createElement("div");
		el.className = `spot binde funktion pos-${cfg.position}`;
		el.innerHTML = `${FLAECHE}<div class="kachel">${symbol(f.symbol)}</div>
			<div class="texte">
				<div class="kicker" data-ein>${logo("", 26)}<span>${esc(cfg.marke.titel)}</span></div>
				<div class="titel" data-ein>${esc(text(f.titel))}</div>
				${text(f.text) ? `<div class="zeile" data-ein>${esc(f.text)}</div>` : ""}
			</div>`;
		return { el, typ: "binde", seite: seite(cfg.position) };
	}

	// texte ({ titel, text, zeile, zeilen }) replaces cfg.karte, e.g. for the final card when a print ends
	function baueKarte(texte, ende) {
		const k = texte && typeof texte === "object" ? texte : cfg.karte;
		const zeilen = Array.isArray(k.zeilen) ? k.zeilen.map(text).filter((z) => z) : [];
		const absatz = zeilen.length
			? zeilen.map((z, i) => `<span class="${i === 0 ? "name" : "angabe"}">${esc(z)}</span>`).join("")
			: esc(text(k.text));
		const qr = qrSvg(text(cfg.link));
		const el = document.createElement("div");
		el.className = `spot karte pos-${cfg.kartePosition}${ende ? " ende" : ""}${qr ? "" : " ohne-qr"}`;
		el.innerHTML = `${FLAECHE}<div class="kopf" data-ein>${logo("", 62)}<div class="kopf-text">
				<div class="marke">${esc(cfg.marke.titel)}</div>
				${text(k.zeile) ? `<div class="geraete">${esc(k.zeile)}</div>` : ""}
			</div></div>
			<div class="mitte">
				${qr ? `<div class="qr" data-qr>${qr}</div>` : ""}
				<div class="spalte">
					<div class="titel" data-ein>${esc(text(k.titel))}</div>
					${absatz ? `<div class="text${zeilen.length ? " zeilen" : ""}" data-ein>${absatz}</div>` : ""}
				</div>
			</div>
			${cfg.linkText ? `<div class="link" data-ein>${esc(cfg.linkText)}</div>` : ""}`;
		return { el, typ: "karte", seite: seite(cfg.kartePosition) };
	}

	// Progress as the 3D ring with the percentage counting up; farbe recolors the arc (e.g. green when finished)
	function ringKachel(p, format, css, farbe = "") {
		return `<div class="kachel drei-d fortschritt">${leinwand("ring3d", css, ` data-ring="${p}" data-farbe="${esc(farbe)}"`)}
			<div class="prozent${p >= 100 ? " lang" : ""}" data-prozent="${p}" data-format="${esc(format)}">${esc(format.replace("{n}", p))}</div></div>`;
	}

	function baueLive(daten) {
		const l = daten && typeof daten === "object" ? daten : {};
		const p = Number.isFinite(l.prozent) && l.prozent >= 0 ? Math.min(100, Math.round(l.prozent)) : null;
		const format = typeof l.prozentFormat === "string" && l.prozentFormat.includes("{n}") ? l.prozentFormat : "{n} %";
		const kachel = p === null ? `<div class="kachel">${symbol("waage")}</div>` : ringKachel(p, format, 122);
		const el = document.createElement("div");
		el.className = `spot binde funktion live pos-${cfg.position}`;
		el.innerHTML = `${FLAECHE}${kachel}
			<div class="texte">
				<div class="kicker" data-ein><span class="live-punkt"></span><span>${esc(text(l.kicker) || "Live")}</span></div>
				<div class="titel" data-ein>${esc(text(l.titel))}</div>
				${text(l.zeile) ? `<div class="zeile" data-ein>${esc(l.zeile)}</div>` : ""}
			</div>
			${cfg.linkText ? `<div class="pille" data-pille>${esc(cfg.linkText)}</div>` : ""}`;
		return { el, typ: "binde", seite: seite(cfg.position) };
	}

	const PFEIL = `<svg class="pfeil" viewBox="0 0 48 24" aria-hidden="true"><path class="linie" d="M4 12h38M32 4l10 8-10 8" pathLength="1" stroke-dasharray="1"/></svg>`;

	function baueEreignis(daten) {
		const e = daten && typeof daten === "object" ? daten : {};
		const farbe = hex(e.farbe);
		const vorher = hex(e.farbeVorher);
		const p = Number.isFinite(e.prozent) && e.prozent >= 0 ? Math.min(100, Math.round(e.prozent)) : null;
		const format = typeof e.prozentFormat === "string" && e.prozentFormat.includes("{n}") ? e.prozentFormat : "{n} %";
		const typ = /^[a-z]+$/.test(text(e.typ)) ? e.typ : "";
		let kachel;
		if (p !== null) kachel = ringKachel(p, format, 96);
		else if (typ === "finish") kachel = ringKachel(100, format, 96, "#2aa956");
		else if (typ === "color" && farbe)
			kachel = `<div class="kachel drei-d spulen${vorher ? " wechsel" : ""}">${vorher ? spule("alt", 104, 4, vorher) + PFEIL : ""}${spule("neu", 104, 4, farbe)}</div>`;
		else if (typ === "low" && farbe) kachel = `<div class="kachel drei-d spulen">${spule("neu", 104, 1, farbe)}</div>`;
		else if (farbe) kachel = `<div class="kachel drei-d spulen">${spule("neu", 104, 4, farbe)}</div>`;
		else {
			// kachelfarbe: Super Chat tier colour
			const kf = hex(e.kachelfarbe);
			kachel = `<div class="kachel"${kf ? ` style="background:${kf}"` : ""}>${symbol(text(e.symbol))}</div>`;
		}
		const position = cfg.ereignisPosition || "oben-links";
		const el = document.createElement("div");
		el.className = `spot binde ereignis${typ ? " ereignis-" + typ : ""} pos-${position}`;
		el.innerHTML = `${FLAECHE}${kachel}
			<div class="texte">
				<div class="titel" data-ein>${esc(text(e.titel))}</div>
				${text(e.zeile) ? `<div class="zeile" data-ein>${esc(e.zeile)}</div>` : ""}
			</div>`;
		return { el, typ: "binde", seite: seite(position) };
	}

	// Result card at the print end: values, filament per color, flushing, how close the time predictions came
	function baueFinale(daten) {
		const f = daten && typeof daten === "object" ? daten : {};
		const liste = (v) => (Array.isArray(v) ? v.filter((x) => x && typeof x === "object") : []);
		const promille = (v) => (Number.isFinite(v) ? Math.min(1000, Math.max(0, Math.round(v))) : 0);
		const werte = liste(f.werte)
			.slice(0, 4)
			.map((w) => {
				const zahl = Number.isInteger(w.zahl) && w.zahl >= 0 ? w.zahl : null;
				return `<div class="wert" data-ein>
					<div class="betrag"><span class="zahl"${zahl !== null ? ` data-zahl="${zahl}"` : ""}>${esc(text(w.wert))}</span>${text(w.einheit) ? `<span class="einheit">${esc(w.einheit)}</span>` : ""}</div>
					<div class="text">${esc(text(w.text))}</div></div>`;
			})
			.join("");
		const farben = liste(f.farben).filter((c) => hex(c.farbe)).slice(0, 16);
		const balken = farben.length
			? `<div class="farben" data-ein><div class="balken">${farben
					.map((c) => `<i style="flex-basis:${promille(c.promille) / 10}%;background:${hex(c.farbe)}"></i>`)
					.join("")}</div>
				<div class="chips">${farben
					.slice(0, 6)
					.map((c) => `<span class="chip"><b style="background:${hex(c.farbe)}"></b>${esc(text(c.gramm))}</span>`)
					.join("")}</div></div>`
			: "";
		const sp = f.spuelen && typeof f.spuelen === "object" ? f.spuelen : null;
		const spuelen = sp
			? `<div class="spuelen" data-ein><div class="spur"><i style="width:${Math.max(1.5, promille(sp.promille) / 10)}%"></i></div><span>${esc(text(sp.text))}</span></div>`
			: "";
		const prognose = liste(f.prognose).slice(0, 3);
		const vergleich = prognose.length
			? `<div class="prognose" data-ein><div class="ueber">${esc(text(f.prognoseTitel))}</div>${prognose
					.map(
						(r) => `<div class="reihe${r.bester === true ? " bester" : ""}"><span class="wer">${esc(text(r.wer))}</span>
							<span class="spur"><i style="width:${promille(r.promille) / 10}%"></i></span><span class="abstand">${esc(text(r.text))}</span></div>`
					)
					.join("")}</div>`
			: "";
		const t = f.tipp && typeof f.tipp === "object" ? f.tipp : null;
		const tipp = t
			? `<div class="tipp" data-ein><div class="kachel">${symbol("stern")}</div><div><div class="ueber">${esc(text(t.titel))}</div><div class="zeile">${esc(text(t.text))}</div></div></div>`
			: "";
		const el = document.createElement("div");
		el.className = "spot finale pos-rechts-mitte";
		el.innerHTML = `${FLAECHE}<div class="kopf" data-ein>${logo("", 58)}<div class="kopf-text">
				<div class="kicker">${esc(text(f.titel))}</div>
				<div class="name">${esc(text(f.name))}</div>
				${text(f.drucker) ? `<div class="drucker">${esc(f.drucker)}</div>` : ""}
			</div></div>
			${werte ? `<div class="werte">${werte}</div>` : ""}${balken}${spuelen}${vergleich}${tipp}`;
		return { el, typ: "karte", seite: "rechts" };
	}

	// ---------- Animations ----------

	const FEDER = "cubic-bezier(.34, 1.45, .64, 1)"; // slight overshoot

	// The logo swings in and draws its arc, like in the videos
	function logoEin(canvas, verzoegerung) {
		const a = [];
		a.push(
			canvas.animate(
				[
					{ transform: "perspective(700px) rotateY(-75deg) scale(.55)", opacity: 0 },
					{ transform: "perspective(700px) rotateY(0deg) scale(1)", opacity: 1 },
				],
				{ duration: 1000, delay: verzoegerung, easing: EIN, fill: "backwards" }
			)
		);
		logoZeichnen(canvas, verzoegerung + 120); // not awaited: requestAnimationFrame stalls in a hidden page
		return a;
	}

	// Still picture (screenshots): everything in its final state, without waiting for animations
	async function endbild(el) {
		const teile = await ringTeile();
		el.querySelectorAll("canvas[data-logo]").forEach((c) => zeichneRing(c, teile, LOGO_ANTEIL, { nabe: true }));
		el.querySelectorAll("canvas.ring3d").forEach((c) => zeichneRing(c, teile, Number(c.dataset.ring) / 100, { farbe: c.dataset.farbe || "" }));
		const alt = el.querySelector("canvas.spule3d.alt");
		if (alt) Object.assign(alt.style, { transform: "scale(.82)", opacity: "0.75", filter: "saturate(.7)" });
	}

	function zaehle(feld, ziel, verzoegerung, dauer) {
		const format = feld.dataset.format || "{n}";
		feld.textContent = format.replace("{n}", 0);
		const start = performance.now() + verzoegerung;
		const schritt = (jetzt) => {
			const t = Math.min(1, Math.max(0, (jetzt - start) / dauer));
			const wert = Math.round(ziel * (1 - Math.pow(1 - t, 3)));
			feld.textContent = format.replace("{n}", wert);
			if (t < 1) requestAnimationFrame(schritt);
		};
		requestAnimationFrame(schritt);
	}

	function einblenden(spot) {
		const { el, typ } = spot;
		const rechts = spot.seite === "rechts";
		const flaeche = el.querySelector(":scope > .flaeche");
		const a = [];
		if (typ === "binde") {
			const zu = rechts ? "inset(0 0 0 100% round 26px)" : "inset(0 100% 0 0 round 26px)";
			a.push(el.animate([{ transform: `translateX(${rechts ? 120 : -120}px)`, opacity: 0 }, { transform: "translateX(0)", opacity: 1 }], { duration: 850, easing: EIN, fill: "backwards" }));
			if (flaeche) a.push(flaeche.animate([{ clipPath: zu }, { clipPath: "inset(0 0 0 0 round 26px)" }], { duration: 850, easing: EIN, fill: "backwards" }));
		} else {
			a.push(el.animate([{ transform: "translateY(30px) scale(.94)", opacity: 0, filter: "blur(10px)" }, { transform: "none", opacity: 1, filter: "blur(0)" }], { duration: 750, easing: EIN, fill: "backwards" }));
		}
		el.querySelectorAll("canvas[data-logo]").forEach((c) => a.push(...logoEin(c, typ === "binde" ? 120 : 250)));
		// The big logo keeps moving a little while the spot is up
		const gross = el.querySelector("canvas.logo3d.gross");
		if (gross)
			a[0].finished.then(() => {
				if (gross.isConnected)
					gross.animate([{ transform: "perspective(700px) rotateY(-10deg)" }, { transform: "perspective(700px) rotateY(10deg)" }], {
						duration: 4200,
						delay: 900,
						direction: "alternate",
						iterations: Infinity,
						easing: "ease-in-out",
						composite: "add",
					});
			}).catch(() => {});
		const kachel = el.querySelector(".kachel");
		if (kachel && !kachel.classList.contains("drei-d")) {
			a.push(kachel.animate([{ transform: "scale(.4) rotate(-14deg)", opacity: 0 }, { transform: "scale(1) rotate(0)", opacity: 1 }], { duration: 750, delay: 120, easing: FEDER, fill: "backwards" }));
			kachel.querySelectorAll(".linie").forEach((p, i) => a.push(p.animate([{ strokeDashoffset: 1 }, { strokeDashoffset: 0 }], { duration: 650, delay: 380 + i * 70, easing: "ease-out", fill: "backwards" })));
			kachel.querySelectorAll(".punkt").forEach((p) => a.push(p.animate([{ opacity: 0, transform: "scale(0)" }, { opacity: 1, transform: "scale(1)" }], { duration: 400, delay: 900, easing: EIN, fill: "backwards" })));
		}
		// Ring: grows from 0, the number counts with it
		const ring = el.querySelector("canvas.ring3d");
		if (ring) {
			const p = Number(ring.dataset.ring);
			a.push(ring.animate([{ transform: "scale(.6) rotate(-40deg)", opacity: 0 }, { transform: "none", opacity: 1 }], { duration: 800, delay: 120, easing: FEDER, fill: "backwards" }));
			ringWachsen(ring, p / 100, 300, 1300, { farbe: ring.dataset.farbe || "" }); // not awaited, see logoEin
			zaehle(el.querySelector("[data-prozent]"), p, 300, 1300);
		}
		// Spools: the new one rolls in; at a color change the old one steps back first
		const alt = el.querySelector("canvas.spule3d.alt");
		const neu = el.querySelector("canvas.spule3d.neu");
		if (alt) {
			a.push(alt.animate([{ transform: "translateX(-24px) scale(.7)", opacity: 0 }, { transform: "none", opacity: 1 }], { duration: 600, delay: 100, easing: EIN, fill: "backwards" }));
			a.push(alt.animate([{ transform: "none", opacity: 1, filter: "saturate(1)" }, { transform: "scale(.82)", opacity: 0.75, filter: "saturate(.7)" }], { duration: 600, delay: 900, easing: EIN, fill: "forwards" }));
			el.querySelectorAll(".pfeil .linie").forEach((l) => a.push(l.animate([{ strokeDashoffset: 1 }, { strokeDashoffset: 0 }], { duration: 500, delay: 950, easing: "ease-out", fill: "backwards" })));
		}
		if (neu)
			a.push(
				neu.animate([{ transform: "translateX(46px) rotate(28deg) scale(.6)", opacity: 0 }, { transform: "none", opacity: 1 }], {
					duration: 900,
					delay: alt ? 1050 : 220,
					easing: FEDER,
					fill: "backwards",
				})
			);
		el.querySelectorAll("[data-ein]").forEach((t, i) => a.push(t.animate([{ transform: "translateY(18px)", opacity: 0 }, { transform: "none", opacity: 1 }], { duration: 650, delay: 260 + i * 90, easing: EIN, fill: "backwards" })));
		// Result card: numbers count up, bars grow one after the other
		el.querySelectorAll("[data-zahl]").forEach((z, i) => {
			z.dataset.format = "{n}";
			zaehle(z, Number(z.dataset.zahl), 450 + i * 90, 1400);
		});
		el.querySelectorAll(".finale .balken i").forEach((b, i) =>
			a.push(b.animate([{ transform: "scaleX(0)" }, { transform: "none" }], { duration: 700, delay: 750 + i * 110, easing: EIN, fill: "backwards" }))
		);
		el.querySelectorAll(".finale .spur i").forEach((b, i) =>
			a.push(b.animate([{ transform: "scaleX(0)" }, { transform: "none" }], { duration: 900, delay: 1200 + i * 220, easing: EIN, fill: "backwards" }))
		);
		const pille = el.querySelector("[data-pille]");
		if (pille) a.push(pille.animate([{ transform: "scale(.8)", opacity: 0 }, { transform: "scale(1)", opacity: 1 }], { duration: 650, delay: 620, easing: FEDER, fill: "backwards" }));
		el.querySelectorAll(".qr-welle").forEach((g) => a.push(g.animate([{ opacity: 0 }, { opacity: 1 }], { duration: 260, delay: 380 + Number(g.dataset.i) * 11, easing: "ease-out", fill: "backwards" })));
		const qr = el.querySelector("[data-qr]");
		if (qr) a.push(qr.animate([{ transform: "scale(.85) rotate(-4deg)", opacity: 0 }, { transform: "none", opacity: 1 }], { duration: 600, delay: 200, easing: EIN, fill: "backwards" }));
		const glanz = el.querySelector(".glanz");
		if (glanz) glanz.animate([{ transform: "translateX(-120%)" }, { transform: "translateX(120%)" }], { duration: 1300, delay: 1000, easing: "ease-in-out" });
		return fertig(a);
	}

	function ausblenden(spot) {
		const { el, typ } = spot;
		const rechts = spot.seite === "rechts";
		const flaeche = el.querySelector(":scope > .flaeche");
		const a = [];
		el.querySelectorAll("[data-ein], [data-pille], .kachel, canvas.logo3d.gross").forEach((t) => a.push(t.animate([{ opacity: 1 }, { opacity: 0 }], { duration: 250, easing: "ease-in", fill: "forwards" })));
		if (typ === "binde") {
			const zu = rechts ? "inset(0 0 0 100% round 26px)" : "inset(0 100% 0 0 round 26px)";
			if (flaeche) a.push(flaeche.animate([{ clipPath: "inset(0 0 0 0 round 26px)" }, { clipPath: zu }], { duration: 600, delay: 120, easing: AUS, fill: "forwards" }));
			a.push(el.animate([{ transform: "translateX(0)", opacity: 1 }, { transform: `translateX(${rechts ? 80 : -80}px)`, opacity: 0 }], { duration: 600, delay: 120, easing: AUS, fill: "forwards" }));
		} else {
			a.push(el.animate([{ transform: "none", opacity: 1 }, { transform: "translateY(20px) scale(.96)", opacity: 0 }], { duration: 500, delay: 100, easing: AUS, fill: "forwards" }));
		}
		return fertig(a);
	}

	// ---------- Playback ----------

	let buehne = null;
	let aktuell = null;
	let wartend = null;

	function baue(art, funktion, daten) {
		if (art === "karte") return baueKarte();
		if (art === "ende") return baueKarte(daten && daten.ende, true);
		if (art === "live") return baueLive(daten && daten.live);
		if (art === "ereignis") return baueEreignis(daten && daten.ereignis);
		if (art === "finale") return baueFinale(daten && daten.finale);
		if (art === "funktion") return baueFunktion(funktion ?? 0, daten && daten.funktion);
		return baueMarke();
	}

	// opt: funktion (index), dauer (s), standbild (freeze, for screenshots), vorher (runs when the spot actually starts).
	// Only the newest pending spot waits for the current one; older pending ones are dropped.
	async function zeige(art, opt = {}) {
		if (!buehne) return false;
		if (aktuell || wartend) {
			if (wartend) wartend.abgebrochen = true;
			const ich = { abgebrochen: false };
			wartend = ich;
			while (aktuell && !ich.abgebrochen) await aktuell.fertig;
			if (wartend === ich) wartend = null;
			if (ich.abgebrochen || aktuell) return false;
		}
		if (typeof opt.vorher === "function") opt.vorher();
		const spot = baue(art, opt.funktion, opt.daten);
		let fertig;
		const lauf = { spot, abgebrochen: false, sofort: false, fertig: new Promise((r) => (fertig = r)) };
		aktuell = lauf;
		try {
			// Draw the 3D parts before the spot is in the page, so nothing appears late
			await dreiD(spot.el).catch(() => {});
			if (lauf.abgebrochen) return false;
			buehne.appendChild(spot.el);
			if (opt.standbild) {
				await endbild(spot.el);
				return true;
			}
			await einblenden(spot);
			const sekunden = Number(opt.dauer ?? cfg.dauerSekunden);
			const dauer = (Number.isFinite(sekunden) ? Math.min(600, Math.max(2, sekunden)) : cfg.dauerSekunden) * 1000;
			const leiste = spot.el.querySelector(".leiste");
			if (leiste && !lauf.abgebrochen) leiste.animate([{ transform: "scaleX(1)" }, { transform: "scaleX(0)" }], { duration: dauer, easing: "linear", fill: "forwards" });
			const ende = Date.now() + dauer;
			while (!lauf.abgebrochen && Date.now() < ende) await warte(Math.min(200, ende - Date.now()));
			if (!lauf.sofort) await ausblenden(spot);
		} finally {
			if (!opt.standbild) {
				spot.el.remove();
				if (aktuell === lauf) aktuell = null;
				fertig();
			}
		}
		return true;
	}

	// sofort: remove without fade-out. Needed when the source leaves the program: animations stall in a hidden page
	// and the spot would otherwise reappear later.
	function stopp(sofort) {
		if (wartend) {
			wartend.abgebrochen = true;
			wartend = null;
		}
		if (!aktuell) return;
		aktuell.abgebrochen = true;
		if (sofort) {
			aktuell.sofort = true;
			for (const a of aktuell.spot.el.getAnimations({ subtree: true })) {
				try {
					a.finish();
				} catch (e) {
					a.cancel(); // infinite animations (live dot) cannot be finished
				}
			}
		}
	}

	let takt = null;
	function ablauf(abstandMs, ersteMs, dauerS) {
		if (takt) clearTimeout(takt);
		let i = 0;
		let f = 0;
		const abstand = Math.max(5000, abstandMs ?? cfg.alleMinuten * 60000);
		const naechster = () => {
			const art = cfg.reihenfolge[i++ % cfg.reihenfolge.length];
			const opt = {};
			if (dauerS) opt.dauer = dauerS;
			if (art === "funktion") opt.funktion = f++;
			zeige(art, opt);
			takt = setTimeout(naechster, abstand);
		};
		takt = setTimeout(naechster, Math.max(0, ersteMs ?? cfg.ersteNachSekunden * 1000));
	}

	function ablaufStopp() {
		if (takt) clearTimeout(takt);
		takt = null;
		stopp();
	}

	// werbung.html: ?zeige=marke|funktion|karte &funktion=N &standbild=1 &hintergrund=kamera|dunkel|hell
	// &test=SECONDS (a spot every N seconds); without zeige the configured rotation runs.
	function start(params, ziel) {
		buehne = ziel || document.getElementById("buehne");
		const p = params || new URLSearchParams();
		if (p.get("hintergrund")) buehne.classList.add(`hintergrund-${p.get("hintergrund")}`);
		const art = p.get("zeige");
		if (art) {
			zeige(art, { funktion: Number(p.get("funktion") || 0), standbild: p.get("standbild") === "1" });
			return;
		}
		const test = Number(p.get("test"));
		if (test > 0) ablauf(test * 1000, 1000, Math.max(2, Math.min(cfg.dauerSekunden, test - 3)));
		else ablauf();
	}

	// Payload of the plugin's "filmanhSpot" event. Numbers arrive as integers (dauerMs, skalaProzent) so the JSON
	// does not depend on number formatting; dauer/skala are accepted for the previews.
	function zeigeDaten(d) {
		if (!d || typeof d !== "object") return false;
		const art = ARTEN.includes(d.art) ? d.art : "marke";
		const dauer = Number.isFinite(d.dauerMs) ? d.dauerMs / 1000 : Number.isFinite(d.dauer) ? d.dauer : cfg.dauerSekunden;
		const vorher = () => {
			const wurzel = document.documentElement.style;
			const skala = Number.isFinite(d.skalaProzent) ? d.skalaProzent / 100 : d.skala;
			if (Number.isFinite(skala)) wurzel.setProperty("--skala", String(Math.min(2, Math.max(0.3, skala))));
			for (const [k, v] of [["akzent", "--akzent"], ["akzentTief", "--akzent-tief"]])
				if (typeof d[k] === "string" && /^#[0-9a-fA-F]{6}$/.test(d[k])) wurzel.setProperty(v, d[k]);
			// Events keep their own position so they do not move the lower third
			if (POSITIONEN.includes(d.position)) cfg[art === "ereignis" ? "ereignisPosition" : "position"] = d.position;
			if (POSITIONEN.includes(d.kartePosition)) cfg.kartePosition = d.kartePosition;
			for (const k of ["link", "linkText"]) if (typeof d[k] === "string") cfg[k] = d[k];
			for (const teil of ["marke", "karte"])
				if (d[teil] && typeof d[teil] === "object")
					for (const k of ["titel", "slogan", "zeile", "text"]) if (typeof d[teil][k] === "string") cfg[teil] = { ...cfg[teil], [k]: d[teil][k] };
		};
		return zeige(art, { dauer, daten: d, vorher });
	}

	// ---------- Notice that stays (pause, cancelled print, camera reconnecting), apart from the spots ----------

	let hinweisEl = null;
	let hinweisKey = "";
	let hinweisUhr = null;

	const uhrText = (ms) => {
		const s = Math.max(0, Math.floor(ms / 1000));
		const h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60), sek = s % 60;
		const zwei = (n) => String(n).padStart(2, "0");
		return h ? `${h}:${zwei(m)}:${zwei(sek)}` : `${zwei(m)}:${zwei(sek)}`;
	};

	function hinweisWeg() {
		const el = hinweisEl;
		hinweisEl = null;
		hinweisKey = "";
		if (hinweisUhr) clearInterval(hinweisUhr);
		hinweisUhr = null;
		if (!el) return;
		el.animate([{ opacity: 1, transform: "none" }, { opacity: 0, transform: "translateY(24px) scale(.97)" }], { duration: 450, easing: AUS, fill: "forwards" })
			.finished.catch(() => {})
			.then(() => el.remove());
	}

	// d: {art: "pause"|"abbruch"|"kamera", titel, zeile, seitMs, seitText} or {aus: true}
	function hinweis(d) {
		if (!buehne) return;
		if (!d || typeof d !== "object" || d.aus === true) return hinweisWeg();
		const art = ["pause", "abbruch", "kamera"].includes(d.art) ? d.art : "pause";
		const seit = Number.isFinite(d.seitMs) && d.seitMs > 0 ? d.seitMs : 0;
		const key = `${art}|${seit}`;
		if (hinweisEl && key === hinweisKey) {
			hinweisEl.querySelector(".titel").textContent = text(d.titel);
			hinweisEl.querySelector(".zeile").textContent = text(d.zeile);
			return;
		}
		hinweisWeg();
		const el = document.createElement("div");
		el.className = `spot hinweis hinweis-${art}`;
		el.innerHTML = `<div class="flaeche"><div class="glanz"></div></div>
			<div class="kachel">${symbol(art === "kamera" ? "kamera" : art === "abbruch" ? "abbruch" : "pause")}<span class="puls"></span></div>
			<div class="texte"><div class="titel"></div><div class="zeile"></div></div>
			${seit ? `<div class="uhr"><span class="seit"></span><span class="zeit"></span></div>` : ""}`;
		el.querySelector(".titel").textContent = text(d.titel);
		el.querySelector(".zeile").textContent = text(d.zeile);
		if (seit) {
			el.querySelector(".seit").textContent = text(d.seitText);
			const zeit = el.querySelector(".zeit");
			const stelle = () => (zeit.textContent = uhrText(Date.now() - seit));
			stelle();
			hinweisUhr = setInterval(stelle, 1000);
		}
		buehne.appendChild(el);
		hinweisEl = el;
		hinweisKey = key;
		el.animate([{ opacity: 0, transform: "translateY(30px) scale(.94)", filter: "blur(8px)" }, { opacity: 1, transform: "none", filter: "blur(0)" }], { duration: 700, easing: EIN, fill: "backwards" });
		el.querySelectorAll(".kachel .linie").forEach((p, i) => p.animate([{ strokeDashoffset: 1 }, { strokeDashoffset: 0 }], { duration: 650, delay: 250 + i * 80, easing: "ease-out", fill: "backwards" }));
	}

	window.FilmanhWerbung = { cfg, start, zeige, zeigeDaten, stopp, ablauf, ablaufStopp, hinweis, setzeBuehne: (b) => (buehne = b) };
})();
