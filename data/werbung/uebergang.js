// Receives "filmanhUebergang" from the plugin: { art: "wischer" | "start" | "ende" | "weg", haltMs, kicker, titel,
// zeile, akzent, akzentTief }.
//   wischer: comes in from the right (950 ms), holds haltMs (the plugin switches the scene meanwhile), leaves left
//   start:   covers at once, logo and title come in, leaves after haltMs (intro when the stream starts)
//   ende:    comes in and stays until "weg" (outro: the stream ends under it)
//   weg:     leaves now
//   aus:     gone at once, without motion (before the plugin hides the source)
(() => {
	"use strict";

	const D = window.FilmanhDreiD;
	const $ = (id) => document.getElementById(id);
	const zug = $("zug");
	const inhalt = $("inhalt");
	const logo = $("logo");
	const kicker = $("kicker");
	const titel = $("titel");
	const zeile = $("zeile");
	const glanz = zug.querySelector(".glanz");

	const WISCH = "cubic-bezier(.37, 0, .63, 1)"; // even in-out: crosses the screen in about 0.6 s, no snap
	const EIN = "cubic-bezier(.16, 1, .3, 1)";
	const FEDER = "cubic-bezier(.34, 1.45, .64, 1)";
	const REIN_MS = 950;
	const RAUS_MS = 950;
	const FARBE = /^#[0-9a-fA-F]{6}$/;
	const text = (v) => (typeof v === "string" ? v : "");
	const warte = (ms) => new Promise((r) => setTimeout(r, ms));

	let lauf = 0; // each command starts a new run; older runs stop at their next step
	let drehen = null;

	function vorbereiten(d) {
		for (const [k, v] of [
			["akzent", "--akzent"],
			["akzentTief", "--akzent-tief"],
		])
			if (FARBE.test(text(d[k]))) document.documentElement.style.setProperty(v, d[k]);
		kicker.querySelector("span").textContent = text(d.kicker);
		kicker.classList.toggle("leer", !text(d.kicker));
		titel.textContent = text(d.titel);
		zeile.textContent = text(d.zeile);
		zug.className = `zug ${d.art}`;
		zug.hidden = false;
		// Logo canvas: twice its size on screen (34vh), at most 1024 px
		const px = Math.min(1024, Math.round(window.innerHeight * 0.34 * 2));
		if (logo.width !== px) logo.width = logo.height = px;
	}

	function alleStoppen() {
		clearInterval(drehen);
		drehen = null;
		for (const a of zug.getAnimations({ subtree: true })) a.cancel();
	}

	// Logo, kicker, title and line come in one after the other (ms after start)
	function inhaltEin(start) {
		logo.animate(
			[
				{ transform: "perspective(1200px) rotateY(-70deg) scale(.6)", opacity: 0 },
				{ transform: "perspective(1200px) rotateY(0) scale(1)", opacity: 1 },
			],
			{ duration: 950, delay: start, easing: EIN, fill: "backwards" }
		);
		if (D) D.logoZeichnen(logo, start + 80, 900);
		kicker.animate([{ transform: "scale(.6)", opacity: 0 }, { transform: "none", opacity: 1 }], { duration: 650, delay: start + 380, easing: FEDER, fill: "backwards" });
		[titel, zeile].forEach((el, i) =>
			el.animate([{ transform: "translateY(3vh)", opacity: 0, filter: "blur(.8vh)" }, { transform: "none", opacity: 1, filter: "blur(0)" }], {
				duration: 750,
				delay: start + 480 + i * 130,
				easing: EIN,
				fill: "backwards",
			})
		);
		glanz.animate([{ transform: "translateX(-110%)" }, { transform: "translateX(260%)" }], { duration: 1500, delay: start + 700, easing: "ease-in-out" });
	}

	async function rein() {
		const a = zug.animate([{ transform: "translateX(140vw)" }, { transform: "translateX(0)" }], { duration: REIN_MS, easing: WISCH, fill: "backwards" });
		// The content lags a little behind the curtain (depth)
		inhalt.animate([{ transform: "translateX(22vw)" }, { transform: "translateX(0)" }], { duration: REIN_MS + 500, easing: EIN, fill: "backwards" });
		inhaltEin(220);
		await a.finished.catch(() => {});
	}

	async function raus(nr) {
		inhalt.animate([{ transform: "translateX(0)", opacity: 1 }, { transform: "translateX(-14vw)", opacity: 0.4 }], { duration: RAUS_MS, easing: "cubic-bezier(.55,0,.75,.45)", fill: "forwards" });
		const a = zug.animate([{ transform: "translateX(0)" }, { transform: "translateX(-140vw)" }], { duration: RAUS_MS, easing: WISCH, fill: "forwards" });
		await a.finished.catch(() => {});
		if (nr === lauf) {
			alleStoppen();
			zug.hidden = true;
		}
	}

	async function spiele(d) {
		if (!d || typeof d !== "object") return;
		const nr = ++lauf;
		if (d.art === "aus") {
			alleStoppen();
			zug.hidden = true;
			return;
		}
		if (d.art === "weg") {
			clearInterval(drehen);
			if (!zug.hidden) await raus(nr);
			return;
		}
		if (!["wischer", "start", "ende"].includes(d.art)) return;
		alleStoppen();
		vorbereiten(d);
		const halt = Number.isFinite(d.haltMs) ? Math.min(20000, Math.max(200, d.haltMs)) : 600;
		if (d.art === "start") {
			// Covers at once: the stream begins with it
			zug.animate([{ opacity: 0 }, { opacity: 1 }], { duration: 500, easing: "ease-out", fill: "backwards" });
			inhaltEin(150);
		} else {
			await rein();
			if (nr !== lauf) return;
		}
		if (d.art === "ende") {
			// Stays until the stream ends; the logo turns once in a while
			drehen = setInterval(() => D && D.logoDrehen(logo, 1800), 7000);
			return;
		}
		await warte(halt);
		if (nr === lauf) await raus(nr);
	}

	// Still picture for screenshots: the covered state without motion
	function standbild(d) {
		lauf++;
		alleStoppen();
		vorbereiten(d);
		if (D) D.ringTeile().then((t) => D.zeichneRing(logo, t, D.LOGO_ANTEIL, { nabe: true }));
	}

	window.addEventListener("filmanhUebergang", (e) => spiele(e.detail));
	window.FilmanhUebergang = { spiele, standbild };
})();
