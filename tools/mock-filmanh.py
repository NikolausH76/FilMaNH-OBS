#!/usr/bin/env python3
"""Mock of the FilMaNH phone API (only what the OBS plugin uses), for testing without a printer.

    python3 -I tools/mock-filmanh.py [--port 47499] [--state tools/sample-state.json] [--start-after S]
                                     [--finish-after S] [--finish-printer N] [--disconnect-after S]
                                     [--swap-after S] [--pause-after S] [--resume-after S]

Prints a one-time pairing link (valid 10 min); the sample print keeps progressing. Listens on 127.0.0.1 only;
the self-signed certificate is kept in tools/.mock/.
"""

import argparse
import hashlib
import json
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
                self.wfile.write(raw)
                return
            if self.path == "/stats":
                return self.reply(200, {"fetched": mock.fetched})
            if self.path != "/v1/state":
                return self.reply(404, {"error": "not_found", "message": "nicht gefunden"})
            if self.token() not in mock.tokens:
                return self.unpaired()
            self.reply(200, mock.state())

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
            self.reply(200, {"token": token, "computer": "Mock-Rechner"})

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
    args = ap.parse_args()

    cert, key, fingerprint = certificate()
    mock = Mock(args.state, args.port, args.finish_after, args.start_after, args.disconnect_after, args.finish_printer)
    if args.resume_after is not None and (args.pause_after is None or args.resume_after <= args.pause_after):
        sys.exit("--resume-after braucht ein früheres --pause-after")
    if args.pause_after is not None and args.start_after is not None and args.pause_after <= args.start_after:
        sys.exit("--pause-after muss nach --start-after liegen")
    mock.swap_after, mock.pause_after, mock.resume_after = args.swap_after, args.pause_after, args.resume_after
    mock.files_dir = args.files_dir
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(cert, key)
    server = ThreadingHTTPServer(("127.0.0.1", args.port), handler(mock))
    server.socket = ctx.wrap_socket(server.socket, server_side=True)

    link = (f"filmanh://pair?v=1&n={quote('Mock-Rechner')}&h=127.0.0.1&p={args.port}"
            f"&f={fingerprint}&s={mock.secret}")
    print(f"Mock-FilMaNH auf https://127.0.0.1:{args.port}", flush=True)
    print(f"Kopplungs-Link (10 min, einmal):\n{link}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
