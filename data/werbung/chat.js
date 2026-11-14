// Receives "filmanhChat" ({ stil, nachrichten: [...] }) and "filmanhChatWeg" ({ weg: [{id}|{kanal}] }) from the plugin.
(() => {
	"use strict";

	const esc = (s) =>
		String(s ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);
	const text = (v) => (typeof v === "string" ? v : "");
	const zahl = (v, min, max, sonst) => (Number.isFinite(v) ? Math.min(max, Math.max(min, v)) : sonst);
	const EIN = "cubic-bezier(.16, 1, .3, 1)";
	// Avatars only from YouTube/Google image hosts; otherwise the initial is shown
	const BILD = /^https:\/\/(yt[0-9]\.ggpht\.com|yt[0-9]\.googleusercontent\.com|lh[0-9]\.googleusercontent\.com)\/[^\s"'<>]*$/;
	const FARBE = /^#[0-9a-fA-F]{6}$/;
	const TYPEN = ["text", "superchat", "supersticker", "member", "milestone", "gifting", "antwort"];

	const liste = document.getElementById("liste");
	let stil = { maxNachrichten: 8, sichtbarMs: 90000 };

	function setzeStil(s) {
		if (!s || typeof s !== "object") return;
		stil = {
			maxNachrichten: zahl(s.maxNachrichten, 1, 30, stil.maxNachrichten),
			sichtbarMs: zahl(s.sichtbarMs, 0, 3600000, stil.sichtbarMs),
		};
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

	function logo() {
		return `<svg class="logo" viewBox="0 0 512 512" aria-hidden="true"><rect x="50" y="50" width="412" height="412" rx="92" fill="#1c1c22"/>
			<circle cx="256" cy="256" r="121" fill="none" stroke="#3a3a44" stroke-width="52"/>
			<circle cx="256" cy="256" r="121" fill="none" stroke="#7097ff" stroke-width="52" stroke-linecap="round" pathLength="100" stroke-dasharray="78 100" transform="rotate(-88 256 256)"/>
			<circle cx="256" cy="256" r="29" fill="#eeeef4"/><circle cx="256" cy="256" r="12.5" fill="#131317"/></svg>`;
	}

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
		return el;
	}

	function entferne(el) {
		if (!el.isConnected || el.dataset.weg) return;
		el.dataset.weg = "1";
		const a = el.animate([{ opacity: 1, transform: "none" }, { opacity: 0, transform: "translateX(-24px)" }], { duration: 400, easing: "ease-in", fill: "forwards" });
		a.finished.then(() => el.remove()).catch(() => el.remove());
	}

	function hinzu(n) {
		if (!n || typeof n !== "object") return;
		const el = baue(n);
		liste.appendChild(el);
		el.animate([{ opacity: 0, transform: "translateY(16px) scale(.97)" }, { opacity: 1, transform: "none" }], { duration: 450, easing: EIN });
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

	// lang="en" on <html> switches the texts to English
	const T = document.documentElement.lang === "en"
		? { neu: "New member", jubilaeum: "Member for {monate} months", geschenk: "gifts {anzahl} memberships" }
		: { neu: "Neues Mitglied", jubilaeum: "Seit {monate} Monaten Mitglied", geschenk: "verschenkt {anzahl} Mitgliedschaften" };

	window.addEventListener("filmanhChat", (e) => {
		const d = e.detail;
		if (!d || typeof d !== "object") return;
		setzeStil(d.stil);
		for (const n of Array.isArray(d.nachrichten) ? d.nachrichten : []) hinzu(n);
	});
	window.addEventListener("filmanhChatWeg", (e) => weg(e.detail && e.detail.weg));

	window.FilmanhChat = { hinzu, weg, setzeStil };
})();
