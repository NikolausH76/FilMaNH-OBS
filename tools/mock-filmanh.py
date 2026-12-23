#!/usr/bin/env python3
"""Mock of the FilMaNH phone API (only what the OBS plugin uses), for testing without a printer.

    python3 -I tools/mock-filmanh.py [--port 47499] [--state tools/sample-state.json] [--start-after S]
                                     [--finish-after S] [--finish-printer N] [--disconnect-after S]
                                     [--swap-after S] [--pause-after S] [--resume-after S]
                                     [--camera h264|jpeg] [--camera-named h264|jpeg]

Prints a one-time pairing link (valid 10 min); the sample print keeps progressing. Listens on 127.0.0.1 only;
the self-signed certificate is kept in tools/.mock/.
"""

import argparse
import hashlib
import json
import random
import re
import secrets
import ssl
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import quote

HERE = Path(__file__).resolve().parent
# /v1/print/<id>/<name> → file in the print folder and content type (as FilMaNH 1.2.7+)
PRINT_FILES = {"toolpath": ("3d.bin", "application/octet-stream"), "layers": ("schichten.json", "application/json"),
               "image": ("bild.png", "image/png")}
MOCK = HERE / ".mock"


def certificate():
    MOCK.mkdir(exist_ok=True)
    key, cert = MOCK / "key.pem", MOCK / "cert.pem"
    if not cert.exists():
        subprocess.run(["openssl", "ecparam", "-genkey", "-name", "prime256v1", "-out", str(key)], check=True,
                       capture_output=True)
        subprocess.run(["openssl", "req", "-new", "-x509", "-key", str(key), "-out", str(cert), "-days", "3650",
                        "-subj", "/CN=FilMaNH", "-addext", "subjectAltName=DNS:filmanh.local"],
                       check=True, capture_output=True)
        key.chmod(0o600)
    der = subprocess.run(["openssl", "x509", "-in", str(cert), "-outform", "der"], check=True,
                         capture_output=True).stdout
    return str(cert), str(key), hashlib.sha256(der).hexdigest()


class Mock:
    def __init__(self, state_file, port, finish_after=None, start_after=None, disconnect_after=None, finish_printer=0):
        self.state_file = Path(state_file)
        self.port = port
        self.finish_after = finish_after
        self.start_after = start_after
        self.disconnect_after = disconnect_after
        self.finish_printer = finish_printer
        self.tokens_file = MOCK / "tokens.json"
        self.tokens = set(json.loads(self.tokens_file.read_text())) if self.tokens_file.exists() else set()
        self.secret = secrets.token_urlsafe(16)
        self.secret_until = time.time() + 600
        self.started = time.time()
        self.lock = threading.Lock()
        self.files_dir = None
        self.fetched = []

    def save(self):
        self.tokens_file.write_text(json.dumps(sorted(self.tokens)))
        self.tokens_file.chmod(0o600)

    def state(self):
        data = json.loads(self.state_file.read_text())
        # Like FilMaNH, report own addresses and port (the plugin remembers them)
        data["addresses"] = ["127.0.0.1"]
        data["port"] = self.port
        elapsed = time.time() - self.started
        printers = data.get("printers", [])
        if self.camera:
            for p in printers:
                p["camera"] = self.camera_named or self.camera
        if self.disconnect_after is not None and elapsed >= self.disconnect_after and len(printers) > 1:
            printers[1]["connected"] = False
        for i, p in enumerate(printers):
            if i == 0 and p.get("state") == "RUNNING" and self.start_after is not None and elapsed < self.start_after:
                p.update(state="IDLE", percent=0, remaining_min=0, layer=0, total_layers=0, job=None)
            elif (i == self.finish_printer and p.get("state") == "RUNNING" and self.finish_after is not None
                  and elapsed >= self.finish_after):
                p.update(state="FINISH", percent=100, remaining_min=0, layer=p.get("total_layers"), job=None)
                for u in p.get("units", []):
                    for sl in u.get("slots", []):
                        sl["printing"] = False
            elif p.get("state") == "RUNNING":
                # Progress stands still while the first printer is paused
                run = elapsed
                if i == 0 and self.pause_after is not None and elapsed > self.pause_after:
                    run = self.pause_after + max(0.0, elapsed - (self.resume_after or float("inf")))
                pct = min(99, (p.get("percent") or 0) + int(run / 3))
                total = p.get("total_layers") or 100
                p["percent"] = pct
                p["layer"] = max(1, round(total * pct / 100))
                p["remaining_min"] = max(1, round((p.get("remaining_min") or 60) * (100 - pct) / 38))
                if i == 0 and self.swap_after is not None and elapsed >= self.swap_after:
                    units = p.get("units") or [{}]
                    slots = units[0].get("slots", [])
                    for k, sl in enumerate(slots):
                        sl["printing"] = sl["active"] = k == 2
                if (i == 0 and self.pause_after is not None and elapsed >= self.pause_after
                        and (self.resume_after is None or elapsed < self.resume_after)):
                    p["state"] = "PAUSE"
        if self.files_dir:
            # Offer the files that exist for each print (`print.files`)
            for p in printers:
                pr = p.get("print")
                if isinstance(pr, dict) and pr.get("job_id"):
                    folder = Path(self.files_dir) / "drucke" / str(pr["job_id"])
                    pr["files"] = [k for k, (name, _) in PRINT_FILES.items() if (folder / name).is_file()]
        return data


def handler(mock):
    class H(BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            sys.stderr.write("mock: " + (fmt % args) + "\n")

        def reply(self, status, body=None):
            raw = json.dumps(body).encode() if body is not None else b""
            self.send_response(status)
            if body is not None:
                self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def token(self):
            auth = self.headers.get("Authorization", "")
            return auth[7:] if auth.startswith("Bearer ") else ""

        def unpaired(self):
            self.reply(401, {"error": "unpaired", "message": "Dieses Handy ist nicht (mehr) gekoppelt.", "lang": "de"})

        def do_GET(self):
            m = re.fullmatch(r"/v1/print/(\d+)/(toolpath|layers|image)", self.path)
            if m and mock.files_dir:
                if self.token() not in mock.tokens:
                    return self.unpaired()
                f = Path(mock.files_dir) / "drucke" / m.group(1) / PRINT_FILES[m.group(2)][0]
                if not f.is_file():
                    return self.reply(404, {"error": "not_found", "message": "Keine solche Datei."})
                raw = f.read_bytes()
                mock.fetched.append(f"{m.group(1)}/{m.group(2)}")
                self.send_response(200)
                self.send_header("Content-Type", PRINT_FILES[m.group(2)][1])
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                if mock.file_break > 0:  # the connection breaks off halfway
                    mock.file_break -= 1
                    self.wfile.write(raw[:len(raw) // 2])
                    self.wfile.flush()
                    self.close_connection = True
                    return self.connection.close()
                if not mock.file_rate:
                    self.wfile.write(raw)
                    return
                try:  # slow Wi-Fi
                    for i in range(0, len(raw), mock.file_rate * 100):
                        self.wfile.write(raw[i:i + mock.file_rate * 100])
                        time.sleep(0.1)
                except OSError:
                    print("Datei abgebrochen", flush=True)
                return
            m = re.fullmatch(r"/v1/station/camera/([A-Za-z0-9_-]+)", self.path)
            if m:
                if self.token() not in mock.tokens:
                    return self.unpaired()
                if not mock.camera:
                    return self.reply(404, {"error": "no_camera", "message": "Keine Kamera."})
                return self.camera_stream()
            if self.path == "/stats":
                return self.reply(200, {"fetched": mock.fetched})
            if self.path != "/v1/state":
                return self.reply(404, {"error": "not_found", "message": "nicht gefunden"})
            if self.token() not in mock.tokens:
                return self.unpaired()
            self.reply(200, mock.state())

        def camera_stream(self):
            # Live test picture from ffmpeg: raw H.264 (Annex B) or JPEG frames, like FilMaNH 1.4.15+
            if mock.camera == "h264":
                out = ["-c:v", "libx264", "-preset", "ultrafast", "-tune", "zerolatency", "-g", "25",
                       "-bsf:v", "h264_mp4toannexb", "-f", "h264", "-"]
                ctype, rate = "video/h264", 25
            else:
                out = ["-c:v", "mjpeg", "-q:v", "5", "-f", "mpjpeg", "-boundary_tag", "filmanh", "-"]
                ctype, rate = "multipart/x-mixed-replace; boundary=filmanh", 10
            if mock.camera_url:  # a real camera, e.g. a printer's H.264 stream
                proc = subprocess.Popen(["curl", "-sN", mock.camera_url], stdout=subprocess.PIPE)
            else:
                proc = subprocess.Popen(["ffmpeg", "-loglevel", "error", "-re", "-f", "lavfi", "-i",
                                         f"testsrc=size=1280x720:rate={rate}", *out], stdout=subprocess.PIPE)
            mock.camera_opens += 1
            print(f"Kamera geöffnet ({mock.camera})", flush=True)
            try:
                self.send_response(200)
                self.send_header("Content-Type", ctype)
                self.send_header("Cache-Control", "no-store")
                self.send_header("Connection", "close")
                self.end_headers()
                if mock.burst:
                    return self.bursty(proc)
                while chunk := proc.stdout.read1(65536):
                    self.wfile.write(chunk)
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError, ssl.SSLError, OSError):
                pass
            finally:
                proc.kill()
                proc.wait()
                print("Kamera geschlossen", flush=True)

        def bursty(self, proc):
            # Like a station over Wi-Fi: data waits 100-320 ms (now and then 0.7 s, rarely 3 s), then comes all at once
            held, lock = [], threading.Lock()

            def reader():
                while chunk := proc.stdout.read1(65536):
                    with lock:
                        held.append(chunk)
            threading.Thread(target=reader, daemon=True).start()
            rnd = random.Random(7)
            while proc.poll() is None:
                r = rnd.random()
                if r < 0.001:
                    print("Kamera: 3 s Stau", flush=True)
                time.sleep(3 if r < 0.001 else 0.7 if r < 0.03 else rnd.uniform(0.1, 0.32) if r < 0.35 else 0.015)
                with lock:
                    data, held[:] = b"".join(held), []
                if data:
                    self.wfile.write(data)
                    self.wfile.flush()

        def do_POST(self):
            if self.path != "/v1/pair":
                return self.reply(404, {"error": "not_found", "message": "nicht gefunden"})
            body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
            with mock.lock:
                ok = mock.secret and time.time() < mock.secret_until and secrets.compare_digest(
                    str(body.get("secret", "")), mock.secret)
                if not ok:
                    time.sleep(1)
                    return self.reply(403, {"error": "pair_closed",
                                            "message": "Koppeln ist am Rechner nicht geöffnet oder abgelaufen."})
                mock.secret = None
                token = secrets.token_urlsafe(32)
                mock.tokens.add(token)
                mock.save()
            print(f"gekoppelt: {body.get('device')}", flush=True)
            self.reply(200, {"token": token, "computer": mock.computer})

        def do_DELETE(self):
            if self.path != "/v1/pair":
                return self.reply(404, {"error": "not_found", "message": "nicht gefunden"})
            t = self.token()
            if t not in mock.tokens:
                return self.unpaired()
            with mock.lock:
                mock.tokens.discard(t)
                mock.save()
            print("getrennt", flush=True)
            self.reply(204)

    return H


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=47499)
    ap.add_argument("--state", default=str(HERE / "sample-state.json"))
    ap.add_argument("--finish-after", type=float, default=None, help="Druck nach so vielen Sekunden fertig")
    ap.add_argument("--start-after", type=float, default=None, help="Druck beginnt erst nach so vielen Sekunden")
    ap.add_argument("--disconnect-after", type=float, default=None, help="zweiter Drucker nach so vielen Sekunden getrennt")
    ap.add_argument("--finish-printer", type=int, default=0, help="welcher Drucker (Index) mit --finish-after fertig wird")
    ap.add_argument("--swap-after", type=float, default=None, help="erster Drucker druckt ab dann aus Slot 3 (Farbwechsel)")
    ap.add_argument("--pause-after", type=float, default=None, help="erster Drucker pausiert ab dann")
    ap.add_argument("--resume-after", type=float, default=None, help="… und druckt ab dann weiter")
    ap.add_argument("--files-dir", default=None, help="serve /v1/print/<id>/<file> from <dir>/drucke/<id>/")
    ap.add_argument("--camera", choices=["h264", "jpeg"], default=None, help="Drucker mit Kamera (Testbild von ffmpeg)")
    ap.add_argument("--computer", default="Mock-Rechner", help="Name des Rechners beim Koppeln")
    ap.add_argument("--burst", action="store_true", help="Kamera in Schüben wie über WLAN")
    ap.add_argument("--camera-url", default=None, help="echtes Kamerabild statt Testbild (Art wie --camera)")
    ap.add_argument("--camera-named", choices=["h264", "jpeg"], default=None,
                    help="im Stand gemeldete Art, wenn sie von der gelieferten abweicht (wie der U1)")
    ap.add_argument("--file-rate", type=int, default=0, help="Druckdateien nur so schnell (KB/s)")
    ap.add_argument("--file-break", type=int, default=0, help="so viele Druckdateien brechen auf halbem Weg ab")
    ap.add_argument("--token", default=None, help="dieses Gerät ist schon gekoppelt")
    args = ap.parse_args()

    cert, key, fingerprint = certificate()
    mock = Mock(args.state, args.port, args.finish_after, args.start_after, args.disconnect_after, args.finish_printer)
    if args.resume_after is not None and (args.pause_after is None or args.resume_after <= args.pause_after):
        sys.exit("--resume-after braucht ein früheres --pause-after")
    if args.pause_after is not None and args.start_after is not None and args.pause_after <= args.start_after:
        sys.exit("--pause-after muss nach --start-after liegen")
    mock.swap_after, mock.pause_after, mock.resume_after = args.swap_after, args.pause_after, args.resume_after
    mock.files_dir = args.files_dir
    mock.file_rate, mock.file_break = args.file_rate, args.file_break
    if args.token:
        mock.tokens.add(args.token)
    mock.camera, mock.camera_opens, mock.camera_named = args.camera, 0, args.camera_named
    mock.burst, mock.camera_url, mock.computer = args.burst, args.camera_url, args.computer
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(cert, key)
    server = ThreadingHTTPServer(("127.0.0.1", args.port), handler(mock))
    server.socket = ctx.wrap_socket(server.socket, server_side=True)

    link = (f"filmanh://pair?v=1&n={quote(args.computer)}&h=127.0.0.1&p={args.port}"
            f"&f={fingerprint}&s={mock.secret}")
    print(f"Mock-FilMaNH auf https://127.0.0.1:{args.port} Fingerabdruck {fingerprint}", flush=True)
    print(f"Kopplungs-Link (10 min, einmal):\n{link}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
