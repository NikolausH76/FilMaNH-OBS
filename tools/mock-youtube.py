#!/usr/bin/env python3
"""Mock of Google sign-in and the parts of the YouTube Data API the OBS plugin uses (live chat, live streaming,
thumbnails), for testing without a Google account. Listens on 127.0.0.1 only.

    python3 -I tools/mock-youtube.py [--port 47510] [--live-after S] [--live-after-bind S] [--token-ttl S]
                                    [--revoke-after S] [--quota UNITS] [--end-after S] [--slow-insert S]
                                    [--no-script-video] [--thumb-dir DIR]

Point the plugin at it:
    FILMANH_YOUTUBE_FILE=/tmp/yt.json FILMANH_YOUTUBE_API=http://127.0.0.1:47510/youtube/v3
    FILMANH_YOUTUBE_AUTH_URL=http://127.0.0.1:47510/o/oauth2/v2/auth FILMANH_YOUTUBE_TOKEN_URL=http://127.0.0.1:47510/token
    FILMANH_YOUTUBE_REVOKE_URL=http://127.0.0.1:47510/revoke
Client ID "test-client.apps.googleusercontent.com", secret "test-secret". The consent page redirects at once with
a code; PKCE (S256) is checked. From the first poll the chat plays a fixed script. GET /stats reports quota units,
calls and inserted replies.

Faults and chat at run time (tools/fault-test.py):
    POST /fault {"match": "DELETE /liveBroadcasts", "times": 2, "status": 503, "reason": "backendError"}
    POST /fault {"match": "GET /auth", "drop": true}      the connection breaks off
    POST /say   {"name": "Anna", "text": "Hallo"} or {"name": "Clara", "superchat": "5,00 €"}   (with --quiet-chat)
"""

import argparse
import base64
import os
import hashlib
import json
import secrets
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlencode, urlparse

CLIENT_ID = "test-client.apps.googleusercontent.com"
CLIENT_SECRET = "test-secret"
COST = {"list": 5, "insert": 20, "broadcasts": 1, "videos": 1, "channels": 1, "live": 1, "thumbnail": 50}


def author(name, channel, owner=False, moderator=False, member=False):
    return {"channelId": channel, "channelUrl": f"https://www.youtube.com/channel/{channel}", "displayName": name,
            # .invalid never resolves, so tests stay offline (the page falls back to the initial)
            "profileImageUrl": f"https://test.invalid/{channel}=s64", "isVerified": False,
            "isChatOwner": owner, "isChatSponsor": member, "isChatModerator": moderator}


def text(mid, name, channel, msg, **roles):
    return {"kind": "youtube#liveChatMessage", "id": mid,
            "snippet": {"type": "textMessageEvent", "liveChatId": "CHAT1", "authorChannelId": channel,
                        "publishedAt": "2026-11-11T18:00:00.000Z", "hasDisplayContent": True, "displayMessage": msg,
                        "textMessageDetails": {"messageText": msg}},
            "authorDetails": author(name, channel, **roles)}


def now_text():
    t = time.time()
    return time.strftime("%Y-%m-%dT%H:%M:%S", time.gmtime(t)) + ".%03dZ" % (t % 1 * 1000)


def special(mid, name, channel, typ, details_key, details, display=""):
    return {"kind": "youtube#liveChatMessage", "id": mid,
            "snippet": {"type": typ, "liveChatId": "CHAT1", "authorChannelId": channel,
                        "publishedAt": "2026-11-11T18:00:00.000Z", "hasDisplayContent": bool(display),
                        "displayMessage": display, details_key: details},
            "authorDetails": author(name, channel)}


HISTORY = [text("alt1", "Früh", "UCalt1", "Alte Nachricht 1"), text("alt2", "Früh", "UCalt1", "Alte Nachricht 2")]
SCRIPT = [  # (seconds after the first poll, message)
    (1, text("m1", "Anna", "UCanna", "Hallo zusammen!", member=True)),
    (2, text("m2", "Ben", "UCben", "!filament")),
    (3, text("m3", "Ben", "UCben", "!filament")),  # cooldown: no second reply
    (4, special("m4", "Clara", "UCclara", "superChatEvent", "superChatDetails",
                {"amountMicros": "5000000", "currency": "EUR", "amountDisplayString": "5,00 €",
                 "userComment": "Tolle Drucke!", "tier": 2}, "5,00 € Tolle Drucke!")),
    (5, special("m5", "Dieter", "UCdieter", "newSponsorEvent", "newSponsorDetails",
                {"memberLevelName": "Filament-Freund", "isUpgrade": False})),
    (6, text("m6", "Eve", "UCeve", "Kauft hier: spam.example.com/billig")),  # contains a link: hidden
    (7, text("m7", "Moritz", "UCmoritz", "Bitte freundlich bleiben", moderator=True)),
    (8, {"kind": "youtube#liveChatMessage", "id": "m1",
         "snippet": {"type": "tombstone", "liveChatId": "CHAT1", "publishedAt": "2026-11-11T18:00:08.000Z"}}),
    (9, text("m9", "Ben", "UCben", "!kosten")),
    (10, special("m10", "Fritz", "UCfritz", "membershipGiftingEvent", "membershipGiftingDetails",
                 {"giftMembershipsCount": 5, "giftMembershipsLevelName": "Filament-Freund"})),
    (11, special("m11", "Moritz", "UCmoritz", "userBannedEvent", "userBannedDetails",
                 {"bannedUserDetails": {"channelId": "UCeve", "displayName": "Eve"}, "banType": "permanent"})),
    (12, special("m12", "Gina", "UCgina", "memberMilestoneChatEvent", "memberMilestoneChatDetails",
                 {"userComment": "Ein Jahr schon!", "memberMonth": 12, "memberLevelName": "Filament-Freund"})),
    (13, text("m13", "Hans", "UChans", "!temp")),
    (14, text("m14", "Ina", "UCina", "!unbekannt")),
    (15, text("m15", "Jo", "UCjo", "Du Blödmann")),  # blocked word in tests
    (16, special("m16", "Jana", "UCjana", "superStickerEvent", "superStickerDetails",
                 {"superStickerMetadata": {"stickerId": "x", "altText": "Daumen hoch", "language": "de"},
                  "amountMicros": "2000000", "currency": "EUR", "amountDisplayString": "2,00 €", "tier": 1})),
    # Guessing game: a tip from now, a clock time, a changed tip (the last counts), no tip
    (17, text("m17", "Anna", "UCanna", "!tipp +5")),
    (18, text("m18", "Ben", "UCben", "!tip 23:59")),
    (19, text("m19", "Hans", "UChans", "!guess in 90min")),
    (20, text("m20", "Ben", "UCben", "!tipp +1h")),
    (21, text("m21", "Ina", "UCina", "!tipp bald")),
]


class Mock:
    def __init__(self, args):
        self.args = args
        self.started = time.time()
        self.lock = threading.Lock()
        self.codes = {}  # code → (challenge, redirect, scope)
        self.access = {}  # token → expiry
        self.refresh = {}  # token → scope
        self.revoked = set()
        self.units = 0
        self.calls = {}
        self.inserted = []
        self.videos = {}  # video id → snippet set by videos.update
        self.polls = {}  # message id → pollDetails
        self.chat_start = None
        self.log = []  # append-only like YouTube; pageToken = index
        self.next_script = 0
        self.streams = {}  # id → liveStream
        self.broadcasts = {}  # id → liveBroadcast (+ "_bound_at")
        self.thumbnails = []
        self.chat_ids = {"CHAT1"}
        self.counter = 0
        self.faults = []
        self.fault_log = []
        if args.refresh_token:
            self.refresh[args.refresh_token] = "https://www.googleapis.com/auth/youtube.force-ssl"

    def next_id(self, prefix):
        self.counter += 1
        return f"{prefix}{self.counter}"

    def broadcast_view(self, b):
        """Bound broadcasts go from ready to live after --live-after-bind seconds (not with --no-autostart, like
        YouTube when the video signal was already running at bind time). testStarting/liveStarting settle after 1.5 s."""
        st = b["status"]
        went_live = None  # when it went live (looked at later, it still started back then)
        if st["lifeCycleStatus"] == "ready" and b.get("_bound_at") is not None and not self.args.no_autostart \
                and time.time() - b["_bound_at"] >= self.args.live_after_bind:
            st["lifeCycleStatus"] = "live"
            went_live = b["_bound_at"] + self.args.live_after_bind
        if st["lifeCycleStatus"] in ("testStarting", "liveStarting") and time.time() - b.get("_moved_at", 0) >= 1.5:
            st["lifeCycleStatus"] = "testing" if st["lifeCycleStatus"] == "testStarting" else "live"
            went_live = b.get("_moved_at", 0) + 1.5
        if went_live and st["lifeCycleStatus"] == "live" and "actualStartTime" not in b["snippet"]:
            b["snippet"]["actualStartTime"] = time.strftime("%Y-%m-%dT%H:%M:%S.000Z", time.gmtime(went_live))
        return {k: v for k, v in b.items() if not k.startswith("_")}

    def spend(self, what):
        self.units += COST.get(what, 1)
        self.calls[what] = self.calls.get(what, 0) + 1

    def messages(self):
        if self.args.quiet_chat:
            return self.log
        if self.chat_start is None:
            self.chat_start = time.time()
            self.log = list(HISTORY)
        elapsed = time.time() - self.chat_start
        while self.next_script < len(SCRIPT) and SCRIPT[self.next_script][0] <= elapsed:
            self.log.append(SCRIPT[self.next_script][1])
            self.next_script += 1
        return self.log


def handler(mock):
    class H(BaseHTTPRequestHandler):
        def log_message(self, fmt, *a):
            sys.stderr.write("mock-youtube: " + (fmt % a) + "\n")

        def reply(self, status, body=None, headers=None):
            raw = json.dumps(body).encode() if body is not None else b""
            self.send_response(status)
            for k, v in (headers or {}).items():
                self.send_header(k, v)
            if body is not None:
                self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def error(self, status, reason, message=""):
            self.reply(status, {"error": {"code": status, "message": message or reason,
                                          "errors": [{"reason": reason, "message": message or reason}]}})

        def faulty(self, method):
            """An ordered fault for this call: answered here (True), nothing reaches the mock."""
            path = urlparse(self.path).path
            with mock.lock:
                for f in mock.faults:
                    want, part = f["match"].split(" ", 1)
                    if f.get("times", 1) > 0 and want == method and path.endswith(part):
                        f["times"] = f.get("times", 1) - 1
                        mock.fault_log.append(f["match"])
                        break
                else:
                    return False
            n = int(self.headers.get("Content-Length") or 0)
            if n:
                self.rfile.read(n)
            if f.get("drop"):
                self.close_connection = True
                self.connection.close()
            else:
                self.error(f.get("status", 503), f.get("reason", "backendError"))
            return True

        def control(self):
            u = urlparse(self.path)
            if u.path not in ("/fault", "/say"):
                return False
            body = json.loads(self.rfile.read(int(self.headers.get("Content-Length") or 0)) or b"{}")
            with mock.lock:
                if u.path == "/fault":
                    mock.faults.append(body)
                else:
                    mid, name = mock.next_id("say"), body.get("name", "Anna")
                    channel = body.get("channel", "UC" + name.encode().hex()[:20])
                    if "superchat" in body:
                        m = special(mid, name, channel, "superChatEvent", "superChatDetails",
                                    {"amountMicros": "5000000", "currency": "EUR",
                                     "amountDisplayString": body["superchat"], "tier": 2}, body["superchat"])
                    else:
                        m = text(mid, name, channel, body.get("text", ""))
                    m["snippet"]["publishedAt"] = now_text()
                    mock.log.append(m)
            self.reply(200, {})
            return True

        def authorized(self):
            h = self.headers.get("Authorization", "")
            tok = h[7:] if h.startswith("Bearer ") else ""
            exp = mock.access.get(tok)
            if exp is None or exp < time.time():
                self.error(401, "authError", "Invalid Credentials")
                return False
            return True

        def quota_ok(self, what):
            if mock.args.quota is not None and mock.units + COST.get(what, 1) > mock.args.quota:
                mock.calls["abgelehnt"] = mock.calls.get("abgelehnt", 0) + 1
                self.error(403, "quotaExceeded", "The request cannot be completed because you have exceeded your quota.")
                return False
            mock.spend(what)
            return True

        def do_GET(self):
            if self.faulty("GET"):
                return
            u = urlparse(self.path)
            q = {k: v[0] for k, v in parse_qs(u.query).items()}
            with mock.lock:
                if u.path == "/o/oauth2/v2/auth":
                    if q.get("client_id") != CLIENT_ID or q.get("code_challenge_method") != "S256" \
                            or q.get("response_type") != "code" or not q.get("code_challenge"):
                        return self.reply(400, {"error": "invalid_request"})
                    code = "code-" + secrets.token_urlsafe(8)
                    mock.codes[code] = (q["code_challenge"], q["redirect_uri"], q.get("scope", ""))
                    loc = q["redirect_uri"] + "?" + urlencode({"state": q.get("state", ""), "code": code,
                                                               "scope": q.get("scope", "")})
                    return self.reply(302, None, {"Location": loc})
                if u.path == "/stats":
                    return self.reply(200, {"units": mock.units, "calls": mock.calls, "faults": mock.fault_log, "inserted": mock.inserted,
                                            "streams": len(mock.streams),
                                            "broadcasts": [{"id": b["id"], "title": b["snippet"]["title"],
                                                            "description": b["snippet"]["description"],
                                                            "privacy": b["status"]["privacyStatus"],
                                                            "status": mock.broadcast_view(b)["status"]["lifeCycleStatus"],
                                                            "bound": b["contentDetails"].get("boundStreamId")}
                                                           for b in mock.broadcasts.values()],
                                            "thumbnails": mock.thumbnails, "videos": mock.videos, "polls": mock.polls})
                if not u.path.startswith("/youtube/v3/"):
                    return self.reply(404, {"error": "not found"})
                if not self.authorized():
                    return
                path = u.path[len("/youtube/v3"):]
                if path == "/channels":
                    if not self.quota_ok("channels"):
                        return
                    return self.reply(200, {"items": [{"snippet": {"title": "Testkanal"}}]})
                if path == "/liveBroadcasts":
                    if not self.quota_ok("broadcasts"):
                        return
                    if "id" in q:
                        b = mock.broadcasts.get(q["id"])
                        return self.reply(200, {"items": [mock.broadcast_view(b)] if b else []})
                    status = q.get("broadcastStatus", "")
                    if status not in ("active", "upcoming", "completed", "all"):
                        return self.error(400, "incompatibleParameters", "broadcastStatus fehlt")
                    want = {"active": {"live", "liveStarting", "testing", "testStarting"},
                            "upcoming": {"created", "ready"}, "completed": {"complete"}}.get(status)
                    items = [v for v in (mock.broadcast_view(b) for b in mock.broadcasts.values())
                             if want is None or v["status"]["lifeCycleStatus"] in want]
                    live = time.time() - mock.started >= (mock.args.live_after or 0)
                    if status in ("active", "all") and live and not mock.args.no_script_video:
                        items.append({"id": "VIDEO1", "snippet": {"title": "Testdruck live", "liveChatId": "CHAT1"},
                                      "status": {"lifeCycleStatus": "live"}, "contentDetails": {"boundStreamId": "ANDERER"}})
                    return self.reply(200, {"items": items})
                if path == "/liveStreams":
                    if not self.quota_ok("live"):
                        return
                    if "id" in q:
                        s = mock.streams.get(q["id"])
                        return self.reply(200, {"items": [s] if s else []})
                    if q.get("mine") == "true":
                        return self.reply(200, {"items": list(mock.streams.values())})
                    return self.error(400, "incompatibleParameters")
                if path == "/videos":
                    if not self.quota_ok("videos"):
                        return
                    b = mock.broadcasts.get(q.get("id"))
                    snip = mock.videos.get(q.get("id")) or (
                        {"title": b["snippet"]["title"], "description": b["snippet"].get("description", ""),
                         "categoryId": "28", "tags": ["3D-Druck"], "channelId": "UCowner", "publishedAt": "x"}
                        if b else {"title": "Testdruck live"})
                    return self.reply(200, {"items": [{"id": q.get("id"), "snippet": snip,
                                                       "liveStreamingDetails": {"activeLiveChatId": "CHAT1"}}]})
                if path == "/liveChat/messages":
                    if q.get("liveChatId") not in mock.chat_ids:
                        return self.error(404, "liveChatNotFound")
                    if not self.quota_ok("list"):
                        return
                    if not q.get("pageToken"):
                        # No pageToken means a new session (e.g. OBS restarted): replay the script from the start
                        mock.chat_start, mock.next_script = None, 0
                    msgs = mock.messages()
                    start = int(q.get("pageToken") or 0)
                    body = {"kind": "youtube#liveChatMessageListResponse", "pollingIntervalMillis": 1500,
                            "nextPageToken": str(len(msgs)), "items": msgs[start:],
                            "pageInfo": {"totalResults": len(msgs) - start, "resultsPerPage": len(msgs) - start}}
                    if mock.args.end_after is not None and time.time() - mock.chat_start >= mock.args.end_after:
                        body["offlineAt"] = "2026-11-11T19:00:00Z"
                    return self.reply(200, body)
                return self.reply(404, {"error": "not found"})

        def do_POST(self):
            if self.control() or self.faulty("POST"):
                return
            u = urlparse(self.path)
            n = int(self.headers.get("Content-Length") or 0)
            raw = self.rfile.read(n) if n else b""
            with mock.lock:
                if u.path == "/token":
                    f = {k: v[0] for k, v in parse_qs(raw.decode()).items()}
                    if f.get("client_id") != CLIENT_ID or f.get("client_secret") != CLIENT_SECRET:
                        return self.reply(401, {"error": "invalid_client"})
                    if f.get("grant_type") == "authorization_code":
                        entry = mock.codes.pop(f.get("code", ""), None)
                        if not entry:
                            return self.reply(400, {"error": "invalid_grant"})
                        challenge, redirect, scope = entry
                        digest = base64.urlsafe_b64encode(hashlib.sha256(f.get("code_verifier", "").encode()).digest())
                        if digest.decode().rstrip("=") != challenge or f.get("redirect_uri") != redirect:
                            return self.reply(400, {"error": "invalid_grant", "error_description": "PKCE/redirect"})
                        rt = "rt-" + secrets.token_urlsafe(8)
                        mock.refresh[rt] = scope
                    elif f.get("grant_type") == "refresh_token":
                        rt = f.get("refresh_token", "")
                        expired = mock.args.revoke_after is not None and time.time() - mock.started >= mock.args.revoke_after
                        if rt not in mock.refresh or rt in mock.revoked or expired:
                            return self.reply(400, {"error": "invalid_grant", "error_description": "Token has been expired or revoked."})
                        scope = mock.refresh[rt]
                    else:
                        return self.reply(400, {"error": "unsupported_grant_type"})
                    at = "at-" + secrets.token_urlsafe(8)
                    mock.access[at] = time.time() + mock.args.token_ttl
                    body = {"access_token": at, "expires_in": mock.args.token_ttl, "token_type": "Bearer", "scope": scope}
                    if f.get("grant_type") == "authorization_code":
                        body["refresh_token"] = rt
                    return self.reply(200, body)
                if u.path == "/revoke":
                    tok = parse_qs(raw.decode()).get("token", [""])[0]
                    mock.revoked.add(tok)
                    return self.reply(200, {})
                if u.path == "/youtube/v3/liveChat/messages/transition":
                    if not self.authorized():
                        return
                    if raw:
                        return self.error(400, "invalidValue", "body must be empty")
                    q = {k: v[0] for k, v in parse_qs(u.query).items()}
                    poll = mock.polls.get(q.get("id", ""))
                    if not poll:
                        return self.error(404, "liveChatMessageNotFound")
                    if q.get("status") != "closed" or poll["status"] != "active":
                        return self.error(403, "modificationNotAllowed")
                    if not self.quota_ok("insert"):
                        return
                    poll["status"] = "closed"
                    for i, o in enumerate(poll["metadata"]["options"]):  # fixed votes: 7, 3, 2, 1
                        o["tally"] = str([7, 3, 2, 1][i])
                    return self.reply(200, {"id": q["id"], "snippet": {"type": "pollEvent", "pollDetails": poll}})
                if u.path == "/youtube/v3/liveChat/messages":
                    if not self.authorized():
                        return
                    if "force-ssl" not in " ".join(mock.refresh.values()):
                        return self.error(403, "insufficientPermissions")
                    if not self.quota_ok("insert"):
                        return
                    body = json.loads(raw or b"{}")
                    if body.get("snippet", {}).get("type") == "pollEvent":
                        meta = body["snippet"].get("pollDetails", {}).get("metadata", {})
                        opts = meta.get("options", [])
                        if not 2 <= len(opts) <= 4 or len(meta.get("questionText", "")) > 100 or \
                                not meta.get("questionText") or any(len(o.get("optionText", "")) > 35 for o in opts):
                            return self.error(400, "invalidPoll")
                        if any(p["status"] == "active" for p in mock.polls.values()):
                            return self.error(403, "pollAlreadyActive")
                        pid = f"poll{len(mock.polls) + 1}"
                        mock.polls[pid] = {"metadata": meta, "status": "active"}
                        return self.reply(200, {"id": pid, "snippet": body["snippet"]})
                    t = body.get("snippet", {}).get("textMessageDetails", {}).get("messageText", "")
                    mock.inserted.append(t)
                    mid = f"own{len(mock.inserted)}"
                    mock.messages()
                    own = text(mid, "Testkanal", "UCowner", t, owner=True)
                    own["snippet"]["publishedAt"] = now_text()
                    mock.log.append(own)
                    return self.reply(200, {"id": mid, "snippet": body.get("snippet")})
                if u.path == "/youtube/v3/liveStreams":
                    if not self.writable() or not self.quota_ok("live"):
                        return
                    body = json.loads(raw or b"{}")
                    if not body.get("snippet", {}).get("title") or body.get("cdn", {}).get("ingestionType") != "rtmp":
                        return self.error(400, "invalidValue", "snippet.title/cdn.ingestionType")
                    sid = mock.next_id("STREAM")
                    mock.streams[sid] = {
                        "id": sid, "snippet": body["snippet"],
                        "cdn": dict(body["cdn"], ingestionInfo={
                            "streamName": "test-key-" + secrets.token_hex(6),
                            "ingestionAddress": "rtmp://a.rtmp.youtube.com/live2",
                            "rtmpsIngestionAddress": "rtmps://a.rtmps.youtube.com/live2"}),
                        "contentDetails": body.get("contentDetails", {}), "status": {"streamStatus": "ready"}}
                    return self.reply(200, mock.streams[sid])
                if u.path == "/youtube/v3/liveBroadcasts":
                    if not self.writable() or not self.quota_ok("live"):
                        return
                    body = json.loads(raw or b"{}")
                    sn, st = body.get("snippet", {}), body.get("status", {})
                    title = sn.get("title", "")
                    if not 1 <= len(title) <= 100 or "<" in title or ">" in title:
                        return self.error(400, "invalidTitle", f"Titel ungültig ({len(title)} Zeichen)")
                    if len(sn.get("description", "").encode()) > 5000 or "<" in sn.get("description", ""):
                        return self.error(400, "invalidDescription")
                    if not sn.get("scheduledStartTime"):
                        return self.error(400, "invalidScheduledStartTime")
                    if st.get("privacyStatus") not in ("public", "unlisted", "private") \
                            or not isinstance(st.get("selfDeclaredMadeForKids"), bool):
                        return self.error(400, "invalidPrivacyStatus")
                    if mock.args.slow_insert:
                        time.sleep(mock.args.slow_insert)  # simulates a slow YouTube response
                    bid = mock.next_id("BC")
                    chat = "CHAT-" + bid
                    mock.chat_ids.add(chat)
                    mock.broadcasts[bid] = {
                        "id": bid, "snippet": dict(sn, liveChatId=chat),
                        "status": dict(st, lifeCycleStatus="created"),
                        "contentDetails": dict(body.get("contentDetails", {})), "_bound_at": None}
                    if mock.args.no_autostart:  # YouTube fills in the monitor stream (on by default)
                        mock.broadcasts[bid]["contentDetails"].setdefault("monitorStream", {"enableMonitorStream": True})
                    return self.reply(200, mock.broadcast_view(mock.broadcasts[bid]))
                if u.path == "/youtube/v3/liveBroadcasts/bind":
                    q = {k: v[0] for k, v in parse_qs(u.query).items()}
                    if not self.writable() or not self.quota_ok("live"):
                        return
                    b, s = mock.broadcasts.get(q.get("id")), mock.streams.get(q.get("streamId"))
                    if not b or not s:
                        return self.error(404, "liveBroadcastNotFound" if not b else "liveStreamNotFound")
                    b["contentDetails"]["boundStreamId"] = s["id"]
                    b["status"]["lifeCycleStatus"] = "ready"
                    b["_bound_at"] = time.time()
                    return self.reply(200, mock.broadcast_view(b))
                if u.path == "/youtube/v3/liveBroadcasts/transition":
                    q = {k: v[0] for k, v in parse_qs(u.query).items()}
                    if not self.writable() or not self.quota_ok("live"):
                        return
                    b = mock.broadcasts.get(q.get("id"))
                    if not b:
                        return self.error(404, "liveBroadcastNotFound")
                    to, now_st = q.get("broadcastStatus", "complete"), mock.broadcast_view(b)["status"]["lifeCycleStatus"]
                    if mock.args.no_autostart and to != "complete":
                        # Like YouTube: monitor stream (default on) means ready -> testing -> live
                        monitor = b["contentDetails"].get("monitorStream", {}).get("enableMonitorStream", True)
                        allowed = {("ready", "testing"): monitor, ("ready", "live"): not monitor,
                                   ("testing", "live"): True}
                        if not allowed.get((now_st, to)):
                            return self.error(403, "invalidTransition")
                        b["_moved_at"] = time.time()
                        to = "testStarting" if to == "testing" else "liveStarting"
                    b["status"]["lifeCycleStatus"] = to
                    return self.reply(200, mock.broadcast_view(b))
                if u.path == "/upload/youtube/v3/thumbnails/set":
                    q = {k: v[0] for k, v in parse_qs(u.query).items()}
                    if not self.writable() or not self.quota_ok("thumbnail"):
                        return
                    if q.get("videoId") not in mock.broadcasts:
                        return self.error(404, "videoNotFound")
                    ctype = self.headers.get("Content-Type", "")
                    if ctype not in ("image/jpeg", "image/png") or len(raw) > 2 * 1024 * 1024:
                        return self.error(400, "invalidImage", f"{ctype}, {len(raw)} Bytes")
                    if not (raw[:3] == b"\xff\xd8\xff" or raw[:8] == b"\x89PNG\r\n\x1a\n"):
                        return self.error(400, "invalidImage", "kein Bild")
                    entry = {"video": q["videoId"], "bytes": len(raw), "type": ctype}
                    if mock.args.thumb_dir:
                        path = os.path.join(mock.args.thumb_dir, f"vorschaubild-{q['videoId']}.jpg")
                        with open(path, "wb") as f:
                            f.write(raw)
                        entry["file"] = path
                    mock.thumbnails.append(entry)
                    return self.reply(200, {"items": [{"default": {"url": "https://test.invalid/t.jpg"}}]})
                return self.reply(404, {"error": "not found"})

        def do_PUT(self):
            if self.faulty("PUT"):
                return
            u = urlparse(self.path)
            n = int(self.headers.get("Content-Length") or 0)
            raw = self.rfile.read(n) if n else b""
            with mock.lock:
                if u.path != "/youtube/v3/videos":
                    return self.reply(404, {"error": "not found"})
                if not self.writable() or not self.quota_ok("thumbnail"):  # videos.update: 50 units
                    return
                body = json.loads(raw or b"{}")
                snip = body.get("snippet", {})
                if not body.get("id") or not snip.get("title") or not snip.get("categoryId"):
                    return self.error(400, "invalidVideoMetadata", "id/title/categoryId")
                if set(snip) & {"publishedAt", "channelId", "thumbnails"}:
                    return self.error(400, "invalidValue", "read-only snippet fields")
                mock.videos[body["id"]] = snip
                return self.reply(200, body)

        def do_DELETE(self):
            if self.faulty("DELETE"):
                return
            u = urlparse(self.path)
            q = {k: v[0] for k, v in parse_qs(u.query).items()}
            with mock.lock:
                if u.path != "/youtube/v3/liveBroadcasts":
                    return self.reply(404, {"error": "not found"})
                if not self.writable() or not self.quota_ok("live"):
                    return
                if not mock.broadcasts.pop(q.get("id", ""), None):
                    return self.error(404, "liveBroadcastNotFound")
                return self.reply(204)

        def writable(self):
            if not self.authorized():
                return False
            if "force-ssl" not in " ".join(mock.refresh.values()):
                self.error(403, "insufficientPermissions")
                return False
            return True

    return H


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=47510)
    ap.add_argument("--live-after", type=float, default=0, help="Stream erst nach so vielen Sekunden live")
    ap.add_argument("--token-ttl", type=int, default=3600, help="Gültigkeit der Zugangsschlüssel (s)")
    ap.add_argument("--revoke-after", type=float, default=None, help="Refresh ab dann ungültig (invalid_grant)")
    ap.add_argument("--quota", type=int, default=None, help="Kontingent in Einheiten (danach quotaExceeded)")
    ap.add_argument("--end-after", type=float, default=None, help="Chat nach so vielen Sekunden beendet (offlineAt)")
    ap.add_argument("--live-after-bind", type=float, default=2, help="gebundene Übertragung nach so vielen Sekunden live")
    ap.add_argument("--no-autostart", action="store_true",
                    help="gebundene Übertragung startet nie von selbst; Übergänge wie YouTube (ready → testing → live)")
    ap.add_argument("--no-script-video", action="store_true", help="keine feste laufende Übertragung VIDEO1")
    ap.add_argument("--thumb-dir", default=None, help="Vorschaubilder hier speichern")
    ap.add_argument("--slow-insert", type=float, default=0, help="liveBroadcasts.insert antwortet erst nach s Sekunden")
    ap.add_argument("--quiet-chat", action="store_true", help="kein festes Gespräch, nur POST /say")
    ap.add_argument("--refresh-token", default=None, help="diese Anmeldung (mit Schreibrecht) gilt schon")
    args = ap.parse_args()
    server = ThreadingHTTPServer(("127.0.0.1", args.port), handler(Mock(args)))
    print(f"Mock-YouTube auf http://127.0.0.1:{args.port}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
