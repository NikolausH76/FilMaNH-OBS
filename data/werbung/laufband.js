// Receives "filmanhLaufband" ({ stil, eintraege: [...] }) from the plugin.
// Entry: { id, art: "info" | "warnung" | "kritisch", teile: [{ t, leise?, wert?, farbe? }] }; farbe draws a dot.
// Entries are built when queued, so they show current data; a warning runs after every `warnungAlle` info entries.
(() => {
	"use strict";

	const FARBE = /^#[0-9a-fA-F]{6}$/;
	const ARTEN = ["info", "warnung", "kritisch"];
	const text = (v) => (typeof v === "string" ? v : "");
	const zahl = (v, min, max, sonst) => (Number.isFinite(v) ? Math.min(max, Math.max(min, v)) : sonst);
	const DREIECK =
		'<svg class="dreieck" viewBox="0 0 24 24" aria-hidden="true">' +
		'<path fill="currentColor" d="M12 2.4c.62 0 1.18.33 1.49.86l9.25 16.02c.66 1.15-.17 2.58-1.49 2.58H2.75c-1.32 0-2.15-1.43-1.49-2.58L10.5 3.26c.32-.53.88-.86 1.5-.86Z"/>' +
		'<path fill="#15161a" d="M10.9 8.6h2.2l-.35 6.4h-1.5zM12 16.2a1.3 1.3 0 1 1 0 2.6 1.3 1.3 0 0 1 0-2.6Z"/></svg>';

	const band = document.getElementById("band");
	const marke = document.getElementById("marke");
	const bahn = document.getElementById("bahn");
	const zug = document.getElementById("zug");

	let stil = { tempo: 5, warnungAlle: 3 };
	let eintraege = [];
	let letzteInfo = null;
	let letzteWarnung = null;
	let seitWarnung = 0;
	let x = 0;
	let hoehe = 64;
	let zuletzt = null;
	let aktiv = false;

	function setzeStil(s) {
		if (!s || typeof s !== "object") return;
		stil = {
			tempo: zahl(s.tempo, 1, 10, stil.tempo),
			warnungAlle: Math.round(zahl(s.warnungAlle, 1, 20, stil.warnungAlle)),
		};
		if (typeof s.marke === "string") {
			marke.hidden = !s.marke;
			marke.querySelector("span").textContent = s.marke;
		}
		for (const [k, v] of [
			["akzent", "--akzent"],
			["akzentTief", "--akzent-tief"],
		])
			if (FARBE.test(text(s[k]))) document.documentElement.style.setProperty(v, s[k]);
		if (Number.isFinite(s.deckkraftProzent))
			band.style.setProperty("--grund", `rgba(16, 17, 21, ${zahl(s.deckkraftProzent, 0, 100, 86) / 100})`);
	}

	function pruefe(e) {
		if (!e || typeof e !== "object" || !Array.isArray(e.teile)) return null;
		const teile = e.teile
			.filter((t) => t && typeof t === "object")
			.map((t) => ({ t: text(t.t), leise: t.leise === true, wert: t.wert === true, farbe: FARBE.test(text(t.farbe)) ? t.farbe : "" }))
			.filter((t) => t.t || t.farbe);
		if (!teile.length) return null;
		return { id: text(e.id) || JSON.stringify(teile), art: ARTEN.includes(e.art) ? e.art : "info", teile };
	}

	function setze(daten) {
		if (!daten || typeof daten !== "object") return;
		setzeStil(daten.stil);
		if (!Array.isArray(daten.eintraege)) return;
		eintraege = daten.eintraege.map(pruefe).filter(Boolean);
		const an = eintraege.length > 0;
		if (an && !aktiv) {
			zug.replaceChildren();
			x = bahn.clientWidth;
			seitWarnung = stil.warnungAlle; // start with a warning
		}
		aktiv = an;
		band.classList.toggle("an", an);
	}

	function nachDem(liste, id) {
		if (!liste.length) return null;
		return liste[(liste.findIndex((e) => e.id === id) + 1) % liste.length];
	}

	function naechster() {
		const infos = eintraege.filter((e) => e.art === "info");
		const warnungen = eintraege.filter((e) => e.art !== "info");
		if (warnungen.length && (seitWarnung >= stil.warnungAlle || !infos.length)) {
			const w = nachDem(warnungen, letzteWarnung);
			letzteWarnung = w.id;
			seitWarnung = 0;
			return w;
		}
		const e = nachDem(infos, letzteInfo);
		if (e) {
			letzteInfo = e.id;
			seitWarnung++;
		}
		return e;
	}

	function punkt(farbe) {
		const p = document.createElement("i");
		p.className = "farbe";
		p.style.background = farbe;
		return p;
	}

	function baue(e) {
		const el = document.createElement("div");
		el.className = `eintrag ${e.art}`;
		let ziel = el;
		if (e.art !== "info") {
			ziel = document.createElement("span");
			ziel.className = "kapsel";
			ziel.insertAdjacentHTML("beforeend", DREIECK);
			el.appendChild(ziel);
		}
		for (const t of e.teile) {
			if (t.farbe) ziel.appendChild(punkt(t.farbe));
			if (!t.t) continue;
			const s = document.createElement("span");
			s.textContent = t.t;
			if (t.leise) s.className = "leise";
			else if (t.wert) s.className = "wert";
			ziel.appendChild(s);
		}
		return el;
	}

	function fuelle() {
		if (!aktiv) return;
		const breite = bahn.clientWidth;
		let rechts = x + zug.scrollWidth;
		for (let n = 0; rechts < breite + hoehe && n < 40; n++) {
			const e = naechster();
			if (!e) break;
			const el = baue(e);
			zug.appendChild(el);
			rechts += el.offsetWidth;
		}
	}

	function raeume() {
		for (let el = zug.firstElementChild; el; el = zug.firstElementChild) {
			const w = el.offsetWidth;
			if (x + w > 0) break;
			el.remove();
			x += w;
		}
	}

	function bild(t) {
		if (zuletzt !== null && zug.firstElementChild) {
			// Clamp to 1 s so a pause (hidden source, background tab) does not make the ticker jump
			const dt = Math.min(1, Math.max(0, (t - zuletzt) / 1000));
			x -= stil.tempo * hoehe * 0.25 * dt;
		}
		zuletzt = t;
		raeume();
		fuelle();
		zug.style.transform = `translate3d(${x.toFixed(2)}px, 0, 0)`;
		requestAnimationFrame(bild);
	}

	function messe() {
		hoehe = Math.max(16, band.clientHeight || 64);
		band.style.setProperty("--h", `${hoehe}px`);
	}

	new ResizeObserver(messe).observe(band);
	messe();
	requestAnimationFrame(bild);
	window.addEventListener("filmanhLaufband", (e) => setze(e.detail));
	window.FilmanhLaufband = { setze };
})();
