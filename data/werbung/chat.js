// Receives "filmanhChat" ({ stil, nachrichten: [...] }), "filmanhChatWeg" ({ weg: [{id}|{kanal}] }) and
// "filmanhUmfrage" (color poll: { titel, frage, offen, optionen: [{text, farbe, stimmen?, promille?, vorn?, richtig?}],
// hinweis, sichtbarMs? } or { aus: true }) from the plugin.
(() => {
	"use strict";

	const esc = (s) =>
		String(s ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);
	const text = (v) => (typeof v === "string" ? v : "");
	const zahl = (v, min, max, sonst) => (Number.isFinite(v) ? Math.min(max, Math.max(min, v)) : sonst);
	const FEDER = "cubic-bezier(.34, 1.45, .64, 1)"; // slight overshoot
	// Avatars only from YouTube/Google image hosts; otherwise the initial is shown
	const BILD = /^https:\/\/(yt[0-9]\.ggpht\.com|yt[0-9]\.googleusercontent\.com|lh[0-9]\.googleusercontent\.com)\/[^\s"'<>]*$/;
	const FARBE = /^#[0-9a-fA-F]{6}$/;
	const TYPEN = ["text", "superchat", "supersticker", "member", "milestone", "gifting", "antwort"];

	// The plugin says which language OBS runs in (stil.sprache)
	const TEXTE = {
		en: { neu: "New member", jubilaeum: "Member for {monate} months", geschenk: "gifts {anzahl} memberships" },
		de: { neu: "Neues Mitglied", jubilaeum: "Seit {monate} Monaten Mitglied", geschenk: "verschenkt {anzahl} Mitgliedschaften" },
	};
	let T = document.documentElement.lang === "en" ? TEXTE.en : TEXTE.de;

	const liste = document.getElementById("liste");
	let stil = { maxNachrichten: 8, sichtbarMs: 90000 };

	function setzeStil(s) {
		if (!s || typeof s !== "object") return;
		stil = {
			maxNachrichten: zahl(s.maxNachrichten, 1, 30, stil.maxNachrichten),
			sichtbarMs: zahl(s.sichtbarMs, 0, 3600000, stil.sichtbarMs),
		};
		if (Object.hasOwn(TEXTE, text(s.sprache))) T = TEXTE[s.sprache];
		const w = document.documentElement.style;
		if (Number.isFinite(s.skalaProzent)) w.setProperty("--skala", String(zahl(s.skalaProzent, 50, 200, 100) / 100));
		for (const [k, v] of [["akzent", "--akzent"], ["akzentTief", "--akzent-tief"]]) if (FARBE.test(text(s[k]))) w.setProperty(v, s[k]);
	}

	function namensfarbe(name) {
		let h = 0;
		for (const ch of name) h = (h * 31 + ch.codePointAt(0)) % 360;
		return `hsl(${h} 45% 42%)`;
	}

	function bild(n) {
		const name = text(n.name) || "?";
		const initiale = esc([...name.replace(/^@/, "")][0] || "?");
		if (BILD.test(text(n.bild)))
			return `<span class="bild"><img src="${esc(n.bild)}" alt="" referrerpolicy="no-referrer"><b style="background:${namensfarbe(name)}">${initiale}</b></span>`;
		return `<span class="bild"><b style="background:${namensfarbe(name)}">${initiale}</b></span>`;
	}

	function rollen(n) {
		const r = text(n.rollen).split(/\s+/).filter((x) => ["inhaber", "moderator", "mitglied", "verifiziert"].includes(x));
		return {
			klassen: r.map((x) => "rolle-" + x).join(" "),
			abzeichen: r
				.map((x) => ({ inhaber: "★", moderator: "🔧", mitglied: "◆", verifiziert: "✓" })[x])
				.map((z) => `<i class="abzeichen">${z}</i>`)
				.join(""),
		};
	}

	// FilMaNH logo in 3D (drei-d.js); it draws itself when the answer comes in
	const D = window.FilmanhDreiD;
	const logo = () => `<canvas class="logo3d" width="80" height="80" aria-hidden="true"></canvas>`;

	function baue(n) {
		const typ = TYPEN.includes(n.typ) ? n.typ : "text";
		const el = document.createElement("div");
		el.dataset.id = text(n.id);
		el.dataset.kanal = text(n.kanal);
		const r = rollen(n);
		const name = `<span class="name">${esc(text(n.name))}${r.abzeichen}</span>`;
		const farbe = FARBE.test(text(n.farbe)) ? n.farbe : "";
		if (typ === "text") {
			el.className = `nachricht ${r.klassen}`;
			el.innerHTML = `${bild(n)}<div class="inhalt">${name}<span class="text">${esc(text(n.text))}</span></div>`;
		} else if (typ === "superchat" || typ === "supersticker") {
			el.className = `nachricht hervor superchat ${r.klassen}`;
			if (farbe) el.style.setProperty("--farbe", farbe);
			el.innerHTML = `<div class="kopf">${bild(n)}${name}<span class="betrag">${esc(text(n.betrag))}</span></div>
				${text(n.text) ? `<div class="text">${esc(n.text)}</div>` : ""}`;
		} else if (typ === "member" || typ === "milestone" || typ === "gifting") {
			el.className = `nachricht hervor mitglied ${r.klassen}`;
			const zeile =
				typ === "member" ? T.neu
				: typ === "milestone" ? T.jubilaeum.replace("{monate}", Number.isFinite(n.monate) ? n.monate : "")
				: T.geschenk.replace("{anzahl}", Number.isFinite(n.anzahl) ? n.anzahl : "");
			el.innerHTML = `<div class="kopf">${bild(n)}${name}</div>
				<div class="text"><b>${esc(zeile)}</b>${text(n.stufe) ? ` · ${esc(n.stufe)}` : ""}${text(n.text) ? `<br>${esc(n.text)}` : ""}</div>`;
		} else {
			el.className = "nachricht hervor antwort";
			el.innerHTML = `<div class="kopf">${logo()}<span class="befehl">${esc(text(n.befehl))}</span><span class="fuer">${esc(text(n.name))}</span></div>
				<div class="text">${esc(text(n.text))}</div>`;
		}
		// If the avatar fails to load, the initial underneath shows through
		el.querySelectorAll(".bild img").forEach((img) => img.addEventListener("error", () => img.remove()));
		if (el.classList.contains("hervor")) el.insertAdjacentHTML("beforeend", `<div class="glanz"></div>`);
		return el;
	}

	function entferne(el) {
		if (!el.isConnected || el.dataset.weg) return;
		el.dataset.weg = "1";
		const a = el.animate([{ opacity: 1, transform: "none" }, { opacity: 0, transform: "translateX(-40px)", filter: "blur(4px)" }], { duration: 450, easing: "ease-in", fill: "forwards" });
		a.finished.then(() => el.remove()).catch(() => el.remove());
	}

	function hinzu(n) {
		if (!n || typeof n !== "object") return;
		const el = baue(n);
		liste.appendChild(el);
		// Comes in from the left with a little spring; highlighted ones get a light sweep
		el.animate(
			[
				{ opacity: 0, transform: "translateX(-60px) scale(.94)", filter: "blur(6px)" },
				{ opacity: 1, transform: "none", filter: "blur(0)" },
			],
			{ duration: 650, easing: FEDER }
		);
		const glanz = el.querySelector(".glanz");
		if (glanz) glanz.animate([{ transform: "translateX(-120%)" }, { transform: "translateX(120%)" }], { duration: 1200, delay: 450, easing: "ease-in-out" });
		const bild = el.querySelector(".bild");
		if (bild) bild.animate([{ transform: "scale(.4)", opacity: 0 }, { transform: "none", opacity: 1 }], { duration: 600, delay: 120, easing: FEDER, fill: "backwards" });
		const zeichen = el.querySelector("canvas.logo3d");
		if (zeichen && D) {
			zeichen.width = zeichen.height = 80;
			D.logoZeichnen(zeichen, 200, 900);
		}
		const da = [...liste.children].filter((c) => !c.dataset.weg);
		for (const alt of da.slice(0, Math.max(0, da.length - stil.maxNachrichten))) entferne(alt);
		if (stil.sichtbarMs > 0) setTimeout(() => entferne(el), stil.sichtbarMs);
	}

	function weg(liste_) {
		for (const w of Array.isArray(liste_) ? liste_ : []) {
			if (!w || typeof w !== "object") continue;
			for (const el of liste.children) {
				if ((text(w.id) && el.dataset.id === w.id) || (text(w.kanal) && el.dataset.kanal === w.kanal)) entferne(el);
			}
		}
	}

	window.addEventListener("filmanhChat", (e) => {
		const d = e.detail;
		if (!d || typeof d !== "object") return;
		setzeStil(d.stil);
		for (const n of Array.isArray(d.nachrichten) ? d.nachrichten : []) hinzu(n);
	});
	window.addEventListener("filmanhChatWeg", (e) => weg(e.detail && e.detail.weg));

	// ---------- Poll: pinned on top while open, then the votes with the right answer ----------

	const umfrageEl = document.createElement("div");
	umfrageEl.className = "umfrage";
	document.body.appendChild(umfrageEl);
	let umfrageZeit = 0;
	const SAEULEN = `<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M5 20V11M12 20V5M19 20v-6" /></svg>`;

	function umfrage(d) {
		clearTimeout(umfrageZeit);
		if (!d || typeof d !== "object" || d.aus) {
			umfrageEl.classList.remove("an");
			return;
		}
		const offen = d.offen === true;
		const optionen = (Array.isArray(d.optionen) ? d.optionen : []).slice(0, 4).filter((o) => o && typeof o === "object");
		umfrageEl.classList.toggle("ergebnis", !offen);
		umfrageEl.innerHTML =
			`<div class="kopf"><span class="kachel">${SAEULEN}</span><span class="titel">${esc(d.titel)}</span></div>` +
			`<div class="frage">${esc(d.frage)}</div><div class="optionen">` +
			optionen
				.map((o) => {
					const farbe = FARBE.test(text(o.farbe)) ? o.farbe : "#8a90a0";
					const klasse = (o.richtig === true ? " richtig" : "") + (o.vorn === true ? " vorn" : "");
					const zahlen = offen
						? ""
						: `<span class="zahl">${Number.isFinite(o.stimmen) ? o.stimmen : "–"}</span>` +
						  `<span class="balken"><i style="transform:scaleX(${zahl(o.promille, 0, 1000, 0) / 1000})"></i></span>`;
					return `<div class="option${klasse}" style="--farbe:${farbe}"><span class="punkt"></span>` +
						`<span class="name">${esc(o.text)}${o.richtig === true ? '<b class="haken">✓</b>' : ""}</span>${zahlen}</div>`;
				})
				.join("") +
			`</div><div class="fuss">${esc(d.hinweis)}</div>`;
		requestAnimationFrame(() => umfrageEl.classList.add("an"));
		if (!offen) umfrageZeit = setTimeout(() => umfrageEl.classList.remove("an"), zahl(d.sichtbarMs, 3000, 120000, 25000));
	}
	window.addEventListener("filmanhUmfrage", (e) => umfrage(e.detail));

	window.FilmanhChat = { hinzu, weg, setzeStil, umfrage };
})();
