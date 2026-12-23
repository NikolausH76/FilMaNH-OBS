// 3D parts of the overlays, shared by spots, ticker and chat. The pictures (data/design) are rendered in Blender by
// tools/design/render-3d.py: the ring of the FilMaNH logo in parts (track, arc, round end, hub) and a spool in two
// layers (frame, winding) that add up exactly, so the winding can take any filament color.
(() => {
	"use strict";

	// Same framing as the render script: the picture spans 1.12 units, ring centre line 0.41
	const RING = { bild: 1.12, mitte: 0.41 };
	const LOGO_ANTEIL = 0.725; // arc of the FilMaNH logo (261°)
	const OBEN = -Math.PI / 2;

	const bilder = {};
	function bild(name) {
		if (!bilder[name])
			bilder[name] = new Promise((fertig) => {
				const i = new Image();
				i.onload = () => fertig(i);
				i.onerror = () => fertig(null);
				i.src = `../design/${name}`;
			});
		return bilder[name];
	}
	const ringTeile = () => Promise.all(["ring-spur.png", "ring-bogen.png", "ring-kappe.png", "ring-nabe.png"].map(bild));

	const ebenen = new Map();
	function ebene(n, nr) {
		const key = `${n}-${nr}`;
		if (!ebenen.has(key)) {
			const c = document.createElement("canvas");
			c.width = c.height = n;
			ebenen.set(key, c);
		}
		return ebenen.get(key);
	}

	// Ring like the logo: track, arc clockwise from `start` (radians, default top) over anteil 0..1 with round ends,
	// optional hub. farbe: hue for the arc (keeps the 3D light). The light is baked into the full torus, so an arc
	// that starts elsewhere still looks lit from the same side, as if the ring turned in place.
	function zeichneRing(canvas, teile, anteil, { farbe = "", nabe = false, start = OBEN, spur = true } = {}) {
		const [spurBild, bogen, kappe, nabeBild] = teile;
		const n = canvas.width;
		const g = canvas.getContext("2d");
		g.clearRect(0, 0, n, n);
		if (!bogen || !kappe) return false;
		if (spur && spurBild) g.drawImage(spurBild, 0, 0, n, n);
		const l = ebene(n, 1);
		const c = l.getContext("2d");
		c.globalCompositeOperation = "source-over";
		c.clearRect(0, 0, n, n);
		const m = n / 2;
		const rc = (RING.mitte / RING.bild) * n;
		const a0 = start - OBEN; // angle from the top, clockwise
		const a1 = a0 + Math.max(0, Math.min(1, anteil)) * 2 * Math.PI;
		if (anteil > 0.0005) {
			c.save();
			c.beginPath();
			c.moveTo(m, m);
			c.arc(m, m, n, OBEN + a0, OBEN + a1);
			c.closePath();
			c.clip();
			c.drawImage(bogen, 0, 0, n, n);
			c.restore();
		}
		// Only the half of each cap beyond the arc, so the tube runs smoothly into its round end
		for (const [a, richtung] of [
			[a0, -1],
			[a1, 1],
		]) {
			const px = m + rc * Math.sin(a);
			const py = m - rc * Math.cos(a);
			const tx = richtung * Math.cos(a);
			const ty = richtung * Math.sin(a);
			const nx = Math.sin(a);
			const ny = -Math.cos(a);
			c.save();
			c.beginPath();
			c.moveTo(m - nx * n, m - ny * n);
			c.lineTo(m + nx * n, m + ny * n);
			c.lineTo(m + nx * n + tx * n, m + ny * n + ty * n);
			c.lineTo(m - nx * n + tx * n, m - ny * n + ty * n);
			c.closePath();
			c.clip();
			c.drawImage(kappe, px - n / 2, py - n / 2, n, n);
			c.restore();
		}
		if (farbe) {
			const kopie = ebene(n, 2);
			const k = kopie.getContext("2d");
			k.clearRect(0, 0, n, n);
			k.drawImage(l, 0, 0);
			c.globalCompositeOperation = "color";
			c.fillStyle = farbe;
			c.fillRect(0, 0, n, n);
			c.globalCompositeOperation = "destination-in";
			c.drawImage(kopie, 0, 0);
			c.globalCompositeOperation = "source-over";
		}
		g.drawImage(l, 0, 0);
		if (nabe && nabeBild) g.drawImage(nabeBild, 0, 0, n, n);
		return true;
	}

	// Logo that draws its arc (dauer ms, after verzoegerung ms); not awaited by callers, since requestAnimationFrame
	// stalls in a hidden page
	async function logoZeichnen(canvas, verzoegerung = 0, dauer = 1150) {
		const teile = await ringTeile();
		zeichneRing(canvas, teile, 0, { nabe: true });
		await new Promise((r) => setTimeout(r, verzoegerung));
		const start = performance.now();
		await new Promise((fertig) => {
			const schritt = (jetzt) => {
				if (!canvas.isConnected) return fertig();
				const t = Math.min(1, (jetzt - start) / dauer);
				zeichneRing(canvas, teile, LOGO_ANTEIL * (1 - Math.pow(1 - t, 3)), { nabe: true });
				if (t < 1) requestAnimationFrame(schritt);
				else fertig();
			};
			requestAnimationFrame(schritt);
		});
	}

	// Logo whose arc turns once around (dauer ms), the light staying in place
	async function logoDrehen(canvas, dauer = 1600) {
		const teile = await ringTeile();
		const start = performance.now();
		await new Promise((fertig) => {
			const schritt = (jetzt) => {
				if (!canvas.isConnected) return fertig();
				const t = Math.min(1, (jetzt - start) / dauer);
				const w = t < 0.5 ? 4 * t * t * t : 1 - Math.pow(-2 * t + 2, 3) / 2; // ease in-out
				zeichneRing(canvas, teile, LOGO_ANTEIL, { nabe: true, start: OBEN + w * 2 * Math.PI });
				if (t < 1) requestAnimationFrame(schritt);
				else fertig();
			};
			requestAnimationFrame(schritt);
		});
	}

	const HEX = /^#[0-9a-fA-F]{6}$/;

	// Spool: frame plus winding multiplied with the filament colors (black lifted a little); stufe 0 (empty) .. 4 (full)
	async function zeichneSpule(canvas, stufe, farben) {
		const [rahmen, wicklung] = await Promise.all([bild(`spule-rahmen-${stufe}.png`), stufe > 0 ? bild(`spule-wicklung-${stufe}.png`) : null]);
		const w = canvas.width;
		const h = canvas.height;
		const g = canvas.getContext("2d");
		g.clearRect(0, 0, w, h);
		if (!rahmen) return false;
		const liste = (farben || []).filter((f) => HEX.test(f));
		if (wicklung) {
			g.drawImage(wicklung, 0, 0, w, h);
			if (liste.length) {
				g.globalCompositeOperation = "multiply";
				liste.forEach((f, i) => {
					const [r, gr, b] = [1, 3, 5].map((k) => parseInt(f.slice(k, k + 2), 16));
					const hoch = (x) => Math.round(36 + 0.86 * x);
					g.fillStyle = `rgb(${hoch(r)},${hoch(gr)},${hoch(b)})`;
					g.fillRect((i * w) / liste.length, 0, w / liste.length + 1, h);
				});
				g.globalCompositeOperation = "destination-in";
				g.drawImage(wicklung, 0, 0, w, h);
			}
		}
		// Frame and winding were rendered as complementary layers: adding them leaves no seam
		g.globalCompositeOperation = "lighter";
		g.drawImage(rahmen, 0, 0, w, h);
		g.globalCompositeOperation = "source-over";
		return true;
	}

	// Finished spool pictures by size, level and color, for places that show many (ticker)
	const spulen = new Map();
	function spulenBild(px, stufe, farbe) {
		const key = `${px}-${stufe}-${farbe}`;
		if (!spulen.has(key)) {
			const c = document.createElement("canvas");
			c.width = c.height = px;
			spulen.set(key, zeichneSpule(c, stufe, [farbe]).then((ok) => (ok ? c : null)));
			if (spulen.size > 64) spulen.delete(spulen.keys().next().value);
		}
		return spulen.get(key);
	}

	window.FilmanhDreiD = { RING, LOGO_ANTEIL, OBEN, bild, ringTeile, zeichneRing, logoZeichnen, logoDrehen, zeichneSpule, spulenBild };
})();
