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
	const ARTEN = ["marke", "funktion", "karte", "live", "ende", "ereignis"];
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

	// ---------- Logo ----------

	function logo(klasse = "") {
		const id = `fm-logo-${++nr}`;
		return `<svg class="logo ${klasse}" viewBox="0 0 512 512" aria-hidden="true">
			<defs><linearGradient id="${id}" x1="0" y1="0" x2="0" y2="1">
				<stop offset="0" stop-color="#22222a"/><stop offset="1" stop-color="#17171c"/></linearGradient></defs>
			<rect x="50" y="50" width="412" height="412" rx="92" fill="url(#${id})" stroke="rgba(255,255,255,.16)" stroke-width="3"/>
			<g class="spule">
				<circle cx="256" cy="256" r="95" fill="#1e1e24"/>
				<circle cx="256" cy="256" r="121" fill="none" stroke="#3a3a44" stroke-width="52"/>
				<circle class="bogen" cx="256" cy="256" r="121" fill="none" stroke="#7097ff" stroke-width="52"
					stroke-linecap="round" pathLength="100" stroke-dasharray="78 100" transform="rotate(-88 256 256)"/>
				<circle cx="256" cy="256" r="29" fill="#eeeef4"/>
				<circle cx="256" cy="256" r="12.5" fill="#131317"/>
			</g>
		</svg>`;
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
		start: ["M24 6a18 18 0 1 1 0 36a18 18 0 1 1 0-36", "M20 16v16l13-8Z"],
		pause: ["M24 6a18 18 0 1 1 0 36a18 18 0 1 1 0-36", "M20 17v14", "M28 17v14"],
		abbruch: ["M24 6a18 18 0 1 1 0 36a18 18 0 1 1 0-36", "M18 18l12 12", "M30 18l-12 12"],
		fertig: ["M24 6a18 18 0 1 1 0 36a18 18 0 1 1 0-36", "M16 24.5l6 6 11-12"],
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

	function baueMarke() {
		const el = document.createElement("div");
		el.className = `spot binde marke pos-${cfg.position}`;
		el.innerHTML = `${logo("gross")}
			<div class="texte">
				<div class="titel" data-ein>${esc(cfg.marke.titel)}</div>
				${cfg.marke.slogan ? `<div class="slogan" data-ein>${esc(cfg.marke.slogan)}</div>` : ""}
				${cfg.marke.zeile ? `<div class="zeile" data-ein>${esc(cfg.marke.zeile)}</div>` : ""}
			</div>
			${cfg.linkText ? `<div class="pille" data-pille>${esc(cfg.linkText)}</div>` : ""}
			<div class="glanz"></div><div class="leiste"></div>`;
		return { el, typ: "binde", seite: seite(cfg.position) };
	}

	function baueFunktion(index, objekt) {
		const liste = cfg.funktionen.length ? cfg.funktionen : [{ symbol: "scan", titel: cfg.marke.titel, text: cfg.marke.slogan }];
		const i = Number.isInteger(index) ? index : 0;
		const f = objekt && typeof objekt === "object" ? objekt : liste[((i % liste.length) + liste.length) % liste.length];
		const el = document.createElement("div");
		el.className = `spot binde funktion pos-${cfg.position}`;
		el.innerHTML = `<div class="kachel">${symbol(f.symbol)}</div>
			<div class="texte">
				<div class="kicker" data-ein>${logo()}<span>${esc(cfg.marke.titel)}</span></div>
				<div class="titel" data-ein>${esc(text(f.titel))}</div>
				${text(f.text) ? `<div class="zeile" data-ein>${esc(f.text)}</div>` : ""}
			</div>
			<div class="glanz"></div><div class="leiste"></div>`;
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
		el.innerHTML = `<div class="kopf" data-ein>${logo()}<div class="kopf-text">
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
			${cfg.linkText ? `<div class="link" data-ein>${esc(cfg.linkText)}</div>` : ""}
			<div class="glanz"></div><div class="leiste"></div>`;
		return { el, typ: "karte", seite: seite(cfg.kartePosition) };
	}

	function baueLive(daten) {
		const l = daten && typeof daten === "object" ? daten : {};
		const p = Number.isFinite(l.prozent) && l.prozent >= 0 ? Math.min(100, Math.round(l.prozent)) : null;
		const format = typeof l.prozentFormat === "string" && l.prozentFormat.includes("{n}") ? l.prozentFormat : "{n} %";
		const ring =
			p === null
				? symbol("waage")
				: `<svg class="ring" viewBox="0 0 48 48" aria-hidden="true">
					<circle class="spur" cx="24" cy="24" r="19"/>
					<circle class="voll" cx="24" cy="24" r="19" pathLength="100" stroke-dasharray="${p} 100" transform="rotate(-90 24 24)"/>
				</svg><div class="prozent" data-prozent="${p}" data-format="${esc(format)}">${esc(format.replace("{n}", p))}</div>`;
		const el = document.createElement("div");
		el.className = `spot binde funktion live pos-${cfg.position}`;
		el.innerHTML = `<div class="kachel fortschritt">${ring}</div>
			<div class="texte">
				<div class="kicker" data-ein><span class="live-punkt"></span><span>${esc(text(l.kicker) || "Live")}</span></div>
				<div class="titel" data-ein>${esc(text(l.titel))}</div>
				${text(l.zeile) ? `<div class="zeile" data-ein>${esc(l.zeile)}</div>` : ""}
			</div>
			${cfg.linkText ? `<div class="pille" data-pille>${esc(cfg.linkText)}</div>` : ""}
			<div class="glanz"></div><div class="leiste"></div>`;
		return { el, typ: "binde", seite: seite(cfg.position) };
	}

	function baueEreignis(daten) {
		const e = daten && typeof daten === "object" ? daten : {};
		const farbe = typeof e.farbe === "string" && /^#[0-9a-fA-F]{6}$/.test(e.farbe) ? e.farbe : "";
		const p = Number.isFinite(e.prozent) && e.prozent >= 0 ? Math.min(100, Math.round(e.prozent)) : null;
		const format = typeof e.prozentFormat === "string" && e.prozentFormat.includes("{n}") ? e.prozentFormat : "{n} %";
		let kachel;
		if (p !== null)
			kachel = `<div class="kachel fortschritt"><svg class="ring" viewBox="0 0 48 48" aria-hidden="true">
					<circle class="spur" cx="24" cy="24" r="19"/>
					<circle class="voll" cx="24" cy="24" r="19" pathLength="100" stroke-dasharray="${p} 100" transform="rotate(-90 24 24)"/>
				</svg><div class="prozent" data-prozent="${p}" data-format="${esc(format)}">${esc(format.replace("{n}", p))}</div></div>`;
		else if (farbe) kachel = `<div class="kachel farbig"><div class="klecks" style="background:${farbe}"></div></div>`;
		else {
			// kachelfarbe: Super Chat tier colour
			const kf = typeof e.kachelfarbe === "string" && /^#[0-9a-fA-F]{6}$/.test(e.kachelfarbe) ? e.kachelfarbe : "";
			kachel = `<div class="kachel"${kf ? ` style="background:${kf}"` : ""}>${symbol(text(e.symbol))}</div>`;
		}
		const typ = /^[a-z]+$/.test(text(e.typ)) ? e.typ : "";
		const position = cfg.ereignisPosition || "oben-links";
		const el = document.createElement("div");
		el.className = `spot binde ereignis${typ ? " ereignis-" + typ : ""} pos-${position}`;
		el.innerHTML = `${kachel}
			<div class="texte">
				<div class="titel" data-ein>${esc(text(e.titel))}</div>
				${text(e.zeile) ? `<div class="zeile" data-ein>${esc(e.zeile)}</div>` : ""}
			</div>
			<div class="glanz"></div><div class="leiste"></div>`;
		return { el, typ: "binde", seite: seite(position) };
	}

	// ---------- Animations ----------

	function logoEin(svg, verzoegerung) {
		const a = [];
		const spule = svg.querySelector(".spule");
		const bogen = svg.querySelector(".bogen");
		a.push(svg.animate([{ transform: "scale(.5)", opacity: 0 }, { transform: "scale(1)", opacity: 1 }], { duration: 700, delay: verzoegerung, easing: EIN, fill: "backwards" }));
		a.push(spule.animate([{ transform: "rotate(-240deg)" }, { transform: "rotate(0deg)" }], { duration: 1300, delay: verzoegerung, easing: EIN, fill: "backwards" }));
		a.push(bogen.animate([{ strokeDashoffset: 78 }, { strokeDashoffset: 0 }], { duration: 1100, delay: verzoegerung + 150, easing: EIN, fill: "backwards" }));
		return a;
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
		const a = [];
		if (typ === "binde") {
			const zu = rechts ? "inset(0 0 0 100% round 24px)" : "inset(0 100% 0 0 round 24px)";
			a.push(el.animate([{ clipPath: zu, transform: `translateX(${rechts ? 120 : -120}px)`, opacity: 0.6 }, { clipPath: "inset(0 0 0 0 round 24px)", transform: "translateX(0)", opacity: 1 }], { duration: 850, easing: EIN, fill: "backwards" }));
		} else {
			a.push(el.animate([{ transform: "translateY(30px) scale(.94)", opacity: 0, filter: "blur(10px)" }, { transform: "none", opacity: 1, filter: "blur(0)" }], { duration: 750, easing: EIN, fill: "backwards" }));
		}
		el.querySelectorAll(":scope > .logo, .kopf .logo").forEach((svg) => a.push(...logoEin(svg, typ === "binde" ? 120 : 250)));
		const kachel = el.querySelector(".kachel");
		if (kachel) {
			a.push(kachel.animate([{ transform: "scale(.4) rotate(-14deg)", opacity: 0 }, { transform: "scale(1) rotate(0)", opacity: 1 }], { duration: 700, delay: 120, easing: EIN, fill: "backwards" }));
			kachel.querySelectorAll(".linie").forEach((p, i) => a.push(p.animate([{ strokeDashoffset: 1 }, { strokeDashoffset: 0 }], { duration: 650, delay: 380 + i * 70, easing: "ease-out", fill: "backwards" })));
			kachel.querySelectorAll(".punkt").forEach((p) => a.push(p.animate([{ opacity: 0, transform: "scale(0)" }, { opacity: 1, transform: "scale(1)" }], { duration: 400, delay: 900, easing: EIN, fill: "backwards" })));
		}
		const klecks = el.querySelector(".klecks");
		if (klecks) a.push(klecks.animate([{ transform: "scale(0)" }, { transform: "scale(1.15)", offset: 0.7 }, { transform: "scale(1)" }], { duration: 700, delay: 300, easing: EIN, fill: "backwards" }));
		const voll = el.querySelector(".fortschritt .voll");
		if (voll) {
			const p = Number(el.querySelector("[data-prozent]").dataset.prozent);
			a.push(voll.animate([{ strokeDashoffset: p }, { strokeDashoffset: 0 }], { duration: 1200, delay: 300, easing: EIN, fill: "backwards" }));
			zaehle(el.querySelector("[data-prozent]"), p, 300, 1200);
		}
		el.querySelectorAll("[data-ein]").forEach((t, i) => a.push(t.animate([{ transform: "translateY(18px)", opacity: 0 }, { transform: "none", opacity: 1 }], { duration: 650, delay: 260 + i * 90, easing: EIN, fill: "backwards" })));
		const pille = el.querySelector("[data-pille]");
		if (pille) a.push(pille.animate([{ transform: "scale(.8)", opacity: 0 }, { transform: "scale(1)", opacity: 1 }], { duration: 600, delay: 620, easing: EIN, fill: "backwards" }));
		el.querySelectorAll(".qr-welle").forEach((g) => a.push(g.animate([{ opacity: 0 }, { opacity: 1 }], { duration: 260, delay: 380 + Number(g.dataset.i) * 11, easing: "ease-out", fill: "backwards" })));
		const qr = el.querySelector("[data-qr]");
		if (qr) a.push(qr.animate([{ transform: "scale(.85) rotate(-4deg)", opacity: 0 }, { transform: "none", opacity: 1 }], { duration: 600, delay: 200, easing: EIN, fill: "backwards" }));
		const glanz = el.querySelector(".glanz");
		if (glanz) glanz.animate([{ transform: "translateX(-120%)" }, { transform: "translateX(120%)" }], { duration: 1200, delay: 950, easing: "ease-in-out" });
		return fertig(a);
	}

	function ausblenden(spot) {
		const { el, typ } = spot;
		const rechts = spot.seite === "rechts";
		const a = [];
		el.querySelectorAll("[data-ein], [data-pille]").forEach((t) => a.push(t.animate([{ opacity: 1 }, { opacity: 0 }], { duration: 250, easing: "ease-in", fill: "forwards" })));
		if (typ === "binde") {
			const zu = rechts ? "inset(0 0 0 100% round 24px)" : "inset(0 100% 0 0 round 24px)";
			a.push(el.animate([{ clipPath: "inset(0 0 0 0 round 24px)", transform: "translateX(0)", opacity: 1 }, { clipPath: zu, transform: `translateX(${rechts ? 80 : -80}px)`, opacity: 0 }], { duration: 600, delay: 120, easing: AUS, fill: "forwards" }));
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
			buehne.appendChild(spot.el);
			await einblenden(spot);
			if (opt.standbild) return true;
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

	window.FilmanhWerbung = { cfg, start, zeige, zeigeDaten, stopp, ablauf, ablaufStopp, setzeBuehne: (b) => (buehne = b) };
})();
