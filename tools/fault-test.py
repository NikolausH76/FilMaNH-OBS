#!/usr/bin/env python3
"""Plays faults against the built plugin: connection lost halfway, YouTube errors, a print number used twice, …
All cases run at the same time (about 70 s), each with its own mocks, folders and libobs process. Nothing of the
real configuration is touched; no OBS window.

    python3 -I tools/fault-test.py [case …]      (build first; case names: see CASES)
"""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = Path(os.environ.get("BUILD_DIR", ROOT / "build"))
TOKEN = "fault-test-token"
CLIENT = {"client_id": "test-client.apps.googleusercontent.com", "client_secret": "test-secret",
          "refresh_token": "rt-test", "scope": "https://www.googleapis.com/auth/youtube.force-ssl", "channel": "Testkanal"}
NOW = int(time.time() * 1000)
SERIAL = json.loads((ROOT / "tools/sample-state.json").read_text())["printers"][0]["serial"]
STATES = {"RUNNING": "running", "PAUSE": "running", "PREPARE": "running"}  # printer state → FilMaNH's print state
CASES = {}


def case(f):
    CASES[f.__name__] = f
    return f


class Failed(Exception):
    pass


class Run:
    """Mocks, state and one libobs process of a case"""

    def __init__(self, name, port):
        self.name, self.port = name, port
        self.dir = Path(tempfile.mkdtemp(prefix=f"filmanh-{name}-"))
        self.procs, self.errors, self.checks = [], [], 0
        self.state = json.loads((ROOT / "tools/sample-state.json").read_text())
        self.state["printers"] = self.state["printers"][:1]
        self.p = self.state["printers"][0]
        self.save()
        self.t0 = time.time()

    def save(self):
        tmp = self.dir / "state.tmp"
        tmp.write_text(json.dumps(self.state))
        tmp.replace(self.dir / "state.json")

    def print_(self, number, started, state="RUNNING", **more):
        self.p["state"] = state
        self.p["print"] = {"job_id": number, "name": "Testdruck", "state": STATES.get(state, "finished"),
                           "started_at_ms": started, **more}
        if state == "RUNNING":
            self.p.update(percent=20, layer=40, total_layers=240, remaining_min=90, job="Testdruck")
        self.save()

    def idle(self):
        self.p.update(state="IDLE", percent=0, layer=0, total_layers=0, remaining_min=0, job=None, print=None)
        self.save()

    def proc(self, name, cmd, env=None):
        log = open(self.dir / f"{name}.log", "wb")
        p = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, env=env, cwd=ROOT)
        self.procs.append(p)
        return p

    def log(self, name="obs"):
        f = self.dir / f"{name}.log"
        return f.read_text(errors="replace") if f.exists() else ""

    def wait(self, what, ok, seconds):
        end = time.time() + seconds
        while time.time() < end:
            if ok():
                self.checks += 1
                return
            time.sleep(0.2)
        raise Failed(f"nicht eingetreten in {seconds} s: {what}")

    def check(self, what, ok):
        self.checks += 1
        if not ok:
            self.errors.append(what)

    def filmanh(self, *args):
        self.proc("filmanh", [sys.executable, "-I", "tools/mock-filmanh.py", "--port", str(self.port), "--state",
                              str(self.dir / "state.json"), "--token", TOKEN, *args])
        self.wait("Mock-FilMaNH", lambda: "Fingerabdruck" in self.log("filmanh"), 10)
        fp = re.search(r"Fingerabdruck ([0-9a-f]{64})", self.log("filmanh"))
        (self.dir / "pairing.json").write_text(json.dumps(
            {"computer": "Mock", "hosts": ["127.0.0.1"], "port": self.port, "fingerprint": fp.group(1), "token": TOKEN}))

    def youtube(self, *args, signed_in=True):
        self.yt = f"http://127.0.0.1:{self.port + 1}"
        self.proc("youtube", [sys.executable, "-I", "tools/mock-youtube.py", "--port", str(self.port + 1), "--quiet-chat",
                              "--no-script-video", "--refresh-token", "rt-test", *args])
        if signed_in:
            (self.dir / "youtube.json").write_text(json.dumps(CLIENT))
        self.wait("Mock-YouTube", lambda: "Mock-YouTube auf" in self.log("youtube"), 10)

    def post(self, path, **body):
        req = urllib.request.Request(self.yt + path, json.dumps(body).encode(), {"Content-Type": "application/json"})
        urllib.request.urlopen(req, timeout=20).read()

    def fault(self, match, times=1, **more):
        self.post("/fault", match=match, times=times, **more)

    def stats(self):
        return json.loads(urllib.request.urlopen(self.yt + "/stats", timeout=20).read())

    def obs(self, seconds, source, settings, **env):
        e = dict(os.environ, FILMANH_OBS_PAIRING_FILE=str(self.dir / "pairing.json"),
                 FILMANH_YOUTUBE_FILE=str(self.dir / "youtube.json"), CONFIG_DIR=str(self.dir / "config"),
                 FILMANH_DATA_DIR=str(self.dir / "hier"), FILMANH_CACHE_DIR=str(self.dir / "geholt"),
                 FILMANH_TEST_REMOTE="1", SETTINGS=json.dumps(settings))
        if hasattr(self, "yt"):
            e.update(FILMANH_YOUTUBE_API=self.yt + "/youtube/v3", FILMANH_YOUTUBE_AUTH_URL=self.yt + "/o/oauth2/v2/auth",
                     FILMANH_YOUTUBE_TOKEN_URL=self.yt + "/token", FILMANH_YOUTUBE_REVOKE_URL=self.yt + "/revoke")
        e.update({k: str(v) for k, v in env.items()})
        self.host = self.proc("obs", [str(BUILD / "filmanh-obs-host-test"), str(BUILD / "filmanh-obs.plugin"),
                                      str(self.dir / "out.png"), str(seconds), "-", source], e)
        return self.host

    def pages(self, event):
        return re.findall(rf"TEST {event}: (.*)", self.log())

    def leaks(self):
        """The host has ended: everything given back to OBS?"""
        found = re.findall(r"Nicht freigegebener Speicher: (-?\d+)", self.log())
        self.check(f"Speicher nicht freigegeben: {found}", found == ["0"])

    def close(self):
        for p in self.procs:
            if p.poll() is None:
                p.terminate()
        for p in self.procs:
            try:
                p.wait(10)
            except subprocess.TimeoutExpired:
                p.kill()


LIVE = {"auto_live": True, "live_printer": SERIAL, "live_thumbnail": False, "live_min": 1}


def make_job(folder, number, layers):
    subprocess.run([sys.executable, "-I", "tools/make-toolpath.py", str(folder), str(number), "--layers", str(layers)],
                   check=True, cwd=ROOT, stdout=subprocess.DEVNULL)
    return (Path(folder) / "drucke" / str(number) / "3d.bin").read_bytes()


# ---------- FilMaNH ----------

@case
def nummer_doppelt(r):
    """A deleted print's number is used again; the same number also lies on this Mac"""
    a, b = make_job(r.dir / "a", 7, 240), make_job(r.dir / "b", 7, 200)
    make_job(r.dir / "hier", 7, 240)
    shutil.copytree(r.dir / "a", r.dir / "dort")
    r.print_(7, NOW - 3_600_000)
    r.filmanh("--files-dir", str(r.dir / "dort"))
    r.obs(40, "filmanh_model_3d", {})
    held = r.dir / "geholt/7/3d.bin"
    r.wait("Modell des ersten Drucks geholt (nicht der Ordner dieses Macs)",
           lambda: held.is_file() and held.read_bytes() == a, 15)
    time.sleep(3)
    shutil.copytree(r.dir / "b", r.dir / "dort", dirs_exist_ok=True)
    r.print_(7, NOW)
    r.p["total_layers"] = 200
    r.save()
    r.wait("Modell des neuen Drucks mit derselben Nummer", lambda: held.is_file() and held.read_bytes() == b, 25)


@case
def abbruch_beim_laden(r):
    """The connection breaks off in the middle of the 3D file"""
    data = make_job(r.dir / "dort", 7, 240)
    r.print_(7, NOW)
    r.filmanh("--files-dir", str(r.dir / "dort"), "--file-break", "1")
    r.obs(50, "filmanh_model_3d", {})
    held = r.dir / "geholt/7/3d.bin"
    seen = set()

    def done():
        if held.is_file():
            seen.add(held.stat().st_size)
        return len(data) in seen
    r.wait("3D-Datei nach dem Abbruch doch noch geholt", done, 48)
    r.check(f"halbe oder leere Datei lag da: {seen}", seen <= {len(data)})


@case
def beenden_beim_laden(r):
    """OBS quits while a large file comes slowly: must not wait for it"""
    make_job(r.dir / "dort", 7, 240)
    r.print_(7, NOW)
    r.filmanh("--files-dir", str(r.dir / "dort"), "--file-rate", "5")
    p = r.obs(8, "filmanh_model_3d", {})
    r.wait("Laden läuft", lambda: "/v1/print/7/toolpath" in r.log("filmanh"), 8)
    r.wait("OBS beendet", lambda: p.poll() is not None, 14)
    r.check(f"Absturz beim Beenden ({p.poll()})", (p.poll() or 0) >= 0)
    r.leaks()


@case
def kurz_getrennt(r):
    """The printer drops out: for a moment (nothing shows) and for good"""
    r.filmanh()
    env = dict(os.environ, FILMANH_OBS_PAIRING_FILE=str(r.dir / "pairing.json"))
    r.proc("poll", [str(BUILD / "filmanh-client-test"), "poll", "60"], env)
    r.wait("Drucker da", lambda: "verbunden=1" in r.log("poll"), 10)
    r.p["connected"] = False
    r.save()
    time.sleep(12)
    r.p["connected"] = True
    r.save()
    time.sleep(4)
    r.check("12 s getrennt darf man nicht sehen", "verbunden=0" not in r.log("poll"))
    r.p["connected"] = False
    r.save()
    t = time.time()
    r.wait("nach 20 s als getrennt gezeigt", lambda: "verbunden=0" in r.log("poll"), 30)
    r.check(f"zu früh oder zu spät: {time.time() - t:.0f} s", 17 <= time.time() - t <= 27)


# ---------- YouTube ----------

def end_during_setup(r, faults):
    """The print ends while YouTube still sets up its broadcast; deleting that fails at first"""
    r.print_(7, NOW - 60_000)
    r.filmanh()
    r.youtube("--slow-insert", "4", "--no-autostart")
    r.fault("DELETE /liveBroadcasts", faults, status=503)
    r.obs(70, "filmanh_chat", dict(LIVE, live_title="Druck {auftrag}"), FILMANH_TEST_GOLIVE="1")
    r.wait("Übertragung wird angelegt", lambda: "richte Übertragung ein" in r.log(), 15)
    r.idle()
    r.wait("Löschen versucht", lambda: r.stats()["faults"], 20)
    return [b["id"] for b in r.stats()["broadcasts"]]


@case
def loeschen_scheitert(r):
    """The next print must not go live with the old broadcast and its title"""
    first = end_during_setup(r, 1)
    r.p.update(state="RUNNING", percent=1, layer=2, total_layers=100, remaining_min=60, job="Zweiter")
    r.p["print"] = {"job_id": 8, "name": "Zweiter", "state": "running", "started_at_ms": NOW}
    r.save()
    r.wait("zweiter Druck geht live", lambda: "Stream läuft" in r.log(), 30)
    s = r.stats()["broadcasts"]
    r.check(f"alte Übertragung noch da oder benutzt: {s}",
            [b["title"] for b in s] == ["Druck Zweiter"] and s[0]["id"] not in first)


@case
def loeschen_spaeter(r):
    """No other print follows: deleted with the second try"""
    first = end_during_setup(r, 1)
    r.check("nichts angelegt", len(first) == 1)
    r.wait("beim zweiten Versuch gelöscht", lambda: not r.stats()["broadcasts"], 45)


@case
def zu_viele_anfragen(r):
    """Own chat: 403 rateLimitExceeded says nothing about the chat; an invalid page token; no message twice or lost"""
    r.print_(7, NOW)
    r.filmanh()
    r.youtube()
    r.obs(75, "filmanh_chat", dict(LIVE), FILMANH_TEST_GOLIVE="1")

    def shown(t):
        return sum(p.count(f'"{t}"') for p in r.pages("filmanhChat"))
    r.wait("live", lambda: "Stream läuft" in r.log(), 20)
    r.wait("Chat wird gelesen", lambda: r.stats()["calls"].get("list", 0) >= 1, 15)
    time.sleep(3)
    r.post("/say", name="Anna", text="eins")
    r.wait("erste Nachricht", lambda: shown("eins") == 1, 20)
    r.fault("GET /liveChat/messages", 1, status=400, reason="pageTokenInvalid")
    r.post("/say", name="Anna", text="zwei")
    r.wait("Nachricht nach ungültigem Seitenzeichen", lambda: shown("zwei") == 1, 25)
    before = r.stats()["calls"].get("broadcasts", 0)
    r.fault("GET /liveChat/messages", 1, status=403, reason="rateLimitExceeded")
    r.wait("Fehler gekommen", lambda: len(r.stats()["faults"]) == 2, 20)
    r.post("/say", name="Anna", text="drei")
    r.wait("Nachricht nach „zu viele Anfragen“", lambda: shown("drei") == 1, 45)
    r.check("nichts doppelt", shown("eins") == 1 and shown("zwei") == 1)
    r.check("Chat wurde neu gesucht", r.stats()["calls"].get("broadcasts", 0) - before <= 1)


@case
def umfrage_schliessen(r):
    """Two chat sources: one poll, shown in both; closing fails twice"""
    fil = [{"idx": i, "material": "PLA", "color": c, "planned_g": 10} for i, c in enumerate(("#FFFFFF", "#FF0000", "#0000FF"))]
    r.print_(7, NOW, filaments=fil, next_change={"layer": 60, "idx": 1, "in_min": 5})
    r.filmanh()
    r.youtube()
    chat = dict(LIVE, umfragen=True)
    r.obs(75, "filmanh_chat", chat, FILMANH_TEST_GOLIVE="1", ALSO_SOURCE="filmanh_chat", ALSO_SETTINGS=json.dumps(chat))
    r.wait("Umfrage offen", lambda: r.stats()["polls"], 30)
    r.wait("in beiden Quellen zu sehen", lambda: len(r.pages("filmanhUmfrage")) == 2, 5)
    r.fault("POST /liveChat/messages/transition", 2)
    r.print_(7, NOW, filaments=fil, next_change={"layer": 120, "idx": 2, "in_min": 25})
    r.wait("Umfrage geschlossen",
           lambda: all(p["status"] == "closed" for p in r.stats()["polls"].values()), 40)
    r.check("Schließen nicht zweimal gescheitert", len(r.stats()["faults"]) == 2)
    r.check("mehr als eine Umfrage", len(r.stats()["polls"]) == 1)
    r.wait("Ergebnis in beiden Quellen", lambda: sum('"richtig":true' in p for p in r.pages("filmanhUmfrage")) == 2, 5)


@case
def antworten(r):
    """Two chat sources: one reply per question, at most 200 characters, not shown again as a message"""
    r.print_(7, NOW)
    r.filmanh()
    r.youtube()
    chat = dict(LIVE, commands=True, reply_in_chat=True, blocked="blödmann")
    r.obs(50, "filmanh_chat", chat, FILMANH_TEST_GOLIVE="1", ALSO_SOURCE="filmanh_chat", ALSO_SETTINGS=json.dumps(chat))
    r.wait("live", lambda: "Stream läuft" in r.log(), 20)
    r.wait("Chat wird gelesen", lambda: r.stats()["calls"].get("list", 0) >= 1, 15)
    time.sleep(3)
    r.post("/say", name="Jürgen " + "ü" * 190, text="!befehle")
    r.post("/say", name="Jo", text="Du BLÖDMANN")
    r.wait("Antwort im Chat", lambda: r.stats()["inserted"], 20)
    time.sleep(8)
    sent = r.stats()["inserted"]
    r.check(f"{len(sent)} Antworten statt einer", len(sent) == 1)
    r.check(f"Länge {len(sent[0])}", len(sent[0]) <= 200 and sent[0].endswith("…"))
    pages = "\n".join(r.pages("filmanhChat"))
    r.check("Antwort erscheint noch einmal als Nachricht", '"own1"' not in pages)
    r.check("gesperrtes Wort in Großbuchstaben erschienen", "BLÖDMANN" not in pages)
    r.check("Seite kennt die Sprache nicht", '"sprache":"de"' in pages)


@case
def vorschaubild(r):
    """The thumbnail upload fails once"""
    r.print_(7, NOW)
    r.filmanh()
    r.youtube()
    r.fault("POST /thumbnails/set")
    r.obs(45, "filmanh_chat", dict(LIVE, live_thumbnail=True), FILMANH_TEST_GOLIVE="1", FILMANH_TEST_THUMB_WAIT="3")
    r.wait("erster Versuch scheitert", lambda: r.stats()["faults"], 40)
    r.wait("zweiter Versuch gelingt", lambda: len(r.stats()["thumbnails"]) == 1, 35)
    r.wait("beendet", lambda: r.host.poll() is not None, 40)
    r.leaks()


@case
def von_hand_gestartet(r):
    """Stream started by hand while YouTube still sets up: the broadcast must be switched live"""
    r.print_(7, NOW)
    r.filmanh()
    r.youtube("--slow-insert", "8", "--no-autostart")
    r.obs(60, "filmanh_chat", dict(LIVE), FILMANH_TEST_GOLIVE="manual=6")
    r.wait("Übertragung ist live", lambda: [b["status"] for b in r.stats()["broadcasts"]] == ["live"], 55)


@case
def abgelaufener_zugang(r):
    """YouTube rejects the token in the middle"""
    r.print_(7, NOW)
    r.filmanh()
    r.youtube("--no-autostart")
    r.fault("POST /liveBroadcasts/bind", 1, status=401, reason="authError")
    r.obs(75, "filmanh_chat", dict(LIVE), FILMANH_TEST_GOLIVE="1")
    r.wait("Fehler gekommen", lambda: r.stats()["faults"], 20)
    r.wait("geht beim nächsten Versuch", lambda: "Stream läuft" in r.log(), 70)
    r.check("genau eine Übertragung", len(r.stats()["broadcasts"]) == 1)


@case
def zweimal_anmelden(r):
    """The browser window was closed (no answer): the second click signs in"""
    r.filmanh()
    r.youtube(signed_in=False)
    r.fault("GET /o/oauth2/v2/auth", 1, status=400)
    r.obs(3, "filmanh_chat", {"yt_client_id": CLIENT["client_id"], "yt_client_secret": CLIENT["client_secret"],
                              "yt_write": True}, ADS_PRESSES="2", ADS_GAP="4")
    r.wait("angemeldet", lambda: (r.dir / "youtube.json").is_file(), 20)
    r.check("erste Anmeldung nicht gescheitert", r.stats()["faults"])
    r.wait("beendet", lambda: r.host.poll() is not None, 20)
    r.check("Fenster zeigt keine Anmeldung: " + str(re.findall("YouTube: .*", r.log())), "YouTube: Angemeldet" in r.log())
    r.leaks()


@case
def nummer_doppelt_live(r):
    """Stopped by hand: off for this print, but not for the next one with the same number"""
    r.print_(7, NOW - 3_600_000)
    r.filmanh()
    r.youtube()
    r.obs(60, "filmanh_chat", dict(LIVE, tippspiel=True), FILMANH_TEST_GOLIVE="stop=14")
    r.wait("live", lambda: r.log().count("Stream läuft") == 1, 14)
    r.post("/say", name="Anna", text="!tipp +60")
    r.wait("von Hand beendet", lambda: "für diesen Druck aus" in r.log(), 20)
    time.sleep(6)
    r.check("derselbe Druck geht wieder live", r.log().count("Stream läuft") == 1)
    r.idle()
    time.sleep(5)
    r.print_(7, NOW)
    r.wait("neuer Druck mit derselben Nummer geht live", lambda: r.log().count("Stream läuft") == 2, 20)
    r.check("Tippspiel beginnt nicht neu", r.log().count("Tippspiel: neuer Druck") == 2)


@case
def super_chats(r):
    """Many Super Chats at once and a paused print in between: every one is shown"""
    r.print_(7, NOW)
    r.filmanh()
    r.youtube()
    r.obs(85, "filmanh_chat", dict(LIVE), FILMANH_TEST_GOLIVE="1", ACTIVE="1", ALSO_SOURCE="filmanh_events",
          ALSO_SETTINGS=json.dumps({"duration_s": 3, "only_live": True}), ALSO_ACTIVE="1")
    r.wait("live", lambda: "Stream läuft" in r.log(), 20)
    r.wait("Chat wird gelesen", lambda: r.stats()["calls"].get("list", 0) >= 1, 15)
    time.sleep(3)
    for i in range(7):
        r.post("/say", name=f"Clara{i}", superchat=f"{i + 1},00 €")
    time.sleep(8)
    r.p["state"] = "PAUSE"
    r.save()
    r.wait("Pause sofort gemeldet", lambda: any('"art":"pause"' in p for p in r.pages("filmanhHinweis")), 6)
    r.wait("alle 7 Super Chats gezeigt", lambda: r.log().count("Ereignis: superchat") == 7, 60)
    names = [n for n in re.findall(r"Clara\d", "".join(p for p in r.pages("filmanhSpot")))]
    r.check(f"falsche Reihenfolge {names}", list(dict.fromkeys(names)) == [f"Clara{i}" for i in range(7)])


def main():
    names = sys.argv[1:] or list(CASES)
    runs = [Run(n, 47600 + 10 * list(CASES).index(n)) for n in names]
    # one certificate for all mocks: made once before they start together
    subprocess.run([sys.executable, "-I", "-c", "import runpy; m = runpy.run_path('tools/mock-filmanh.py'); "
                    "m['certificate']()"], cwd=ROOT, check=True)

    def play(r):
        try:
            CASES[r.name](r)
        except Failed as e:
            r.errors.append(str(e))
        except Exception as e:  # noqa: BLE001 – a broken case is a failed case
            r.errors.append(f"{type(e).__name__}: {e}")
        r.seconds = time.time() - r.t0
        r.close()
    threads = [threading.Thread(target=play, args=(r,)) for r in runs]
    for t in threads:
        t.start()
        time.sleep(0.3)
    for t in threads:
        t.join()
    bad = [r for r in runs if r.errors]
    for r in runs:
        print(f"{'FEHLER' if r.errors else 'ok    '} {r.name} ({r.checks} Prüfungen, {r.seconds:.0f} s)")
        for e in r.errors:
            print("         -", e)
        if r.errors:
            print("         Protokolle:", r.dir)
        else:
            shutil.rmtree(r.dir)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
