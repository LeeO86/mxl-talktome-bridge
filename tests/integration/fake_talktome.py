#!/usr/bin/env python3
"""The part of TalkToMe's Bridge API that two bridges need so that the feed of one is seen by the other, with exact
clocks and with faults on demand (feed_video_sync.py). HTTP on port 8443, RTP and RTCP on UDP ports from 40000 on.

A bridge with the name "sender" gets a feed port, one with the name "receiver" a user port that has this feed. RTP
goes from the first to the second as in mediasoup: another SSRC, a key frame first, NACK answered with RTX, a sender
report every second. The feed port's RTP times are MXL times (audio: sample index, video: grain time), so the reports
say exactly when each picture and sample belongs, and the lip sync can be checked to the millisecond.

GET /control?name=value sets: video_delay, audio_delay (ms), rotation (0, 90, 180, 270), loss and damage (percent of the video
packets that are lost, or have wrong bytes),
rtx (0: lost packets are never sent again), fast (the
video goes on as a recording of its last second with so many pictures per second, 0 = live), probes (1: packets with foreign SSRCs and
garbage), refuse (1: 403 on the video consumer), support (0: no feedVideo
in the answers), announced (0: the video producer is gone).
"""
import heapq
import json
import random
import re
import select
import socket
import struct
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qsl, urlparse

IP = sys.argv[1]
TAI_NOW = lambda: time.clock_gettime(time.CLOCK_TAI)
control = dict(video_delay=0, audio_delay=0, rotation=0, loss=0, damage=0, rtx=1, fast=0, probes=0, refuse=0, support=1, announced=1)
lock = threading.RLock()
bridges, events = {}, {}
AUDIO, VIDEO = "audio-producer", "video-producer"


class Recording:
    """The H.264 pictures since the last key frame but one, given out again with another rate and new times."""

    def __init__(self):
        self.pictures, self.open, self.start, self.sent = [], [], None, 0

    def add(self, data):
        if self.start is not None:
            return
        if not self.open and is_key(data[12:]) and len(self.pictures) >= 25:
            self.pictures = []
        self.open.append(data)
        if data[1] & 0x80:
            if self.pictures or is_key(self.open[0][12:]):
                self.pictures.append(self.open)
            self.open = []

    def due(self):
        """Packets whose time has come, with RTP times on a grid of the rate."""
        out, rate = [], control["fast"]
        if self.start is None:
            if len(self.pictures) < 20:
                return out
            self.start = int(TAI_NOW() * rate)
        while self.start + self.sent <= TAI_NOW() * rate:
            stamp = ((self.start + self.sent) * 90000 // rate) % 2**32
            out += [p[:4] + struct.pack("!I", stamp) + p[8:] for p in self.pictures[self.sent % len(self.pictures)]]
            self.sent += 1
        return out


class Stream:
    """One producer and its consumer."""

    def __init__(self, port, clock, payload, name):
        self.name, self.clock, self.payload = name, clock, payload
        self.inside, self.outside = socket.socket(type=socket.SOCK_DGRAM), socket.socket(type=socket.SOCK_DGRAM)
        self.inside.bind(("0.0.0.0", port))
        self.outside.bind(("0.0.0.0", port + 1))
        self.sender = self.receiver = None
        self.running = False
        self.ssrc = self.rtx = 0
        # The RTP time jumps over the 32-bit wrap 25 s after the start.
        self.offset = (-int((TAI_NOW() + 25) * clock)) % 2**32
        self.sequence, self.rtx_sequence, self.waiting_for_key = 65000, 0, True
        self.last = None
        self.sent = {}

    def consume(self):
        self.ssrc, self.rtx = random.getrandbits(31), random.getrandbits(31)
        self.receiver, self.running, self.waiting_for_key = None, False, True


streams = {AUDIO: Stream(40000, 48000, 100, "audio"), VIDEO: Stream(40002, 90000, 107, "video")}


def is_key(payload):
    """An SPS or IDR slice, alone, in a STAP-A or at the start of a FU-A."""
    kind = payload[0] & 31
    return kind in (5, 7) or (kind == 24 and payload[3] & 31 in (5, 7)) or (kind == 28 and payload[1] & 0x80 and payload[1] & 31 in (5, 7))


def pli(stream):
    if stream.sender:
        stream.inside.sendto(struct.pack("!BBHII", 0x81, 206, 2, 1, 1), stream.sender)


def relay():
    queue, count, recording = [], 0, Recording()
    next_report = 0
    while True:
        idle = 0.005 if control["fast"] else 0.05
        wait = max(0, min(idle, queue[0][0] - time.monotonic())) if queue else idle
        sockets = {s.inside: (s, True) for s in streams.values()} | {s.outside: (s, False) for s in streams.values()}
        for ready in select.select(list(sockets), [], [], wait)[0]:
            stream, inside = sockets[ready]
            data, address = ready.recvfrom(2048)
            if inside:
                stream.sender = address
                if len(data) > 12 and not 192 <= data[1] <= 223:
                    arrived = [data]
                    if stream.name == "video":
                        recording.add(data)
                        arrived = [] if control["fast"] else arrived
                    for packet in arrived:
                        count += 1
                        heapq.heappush(queue, (time.monotonic() + control[f"{stream.name}_delay"] / 1000, count, stream, packet))
            else:
                stream.receiver = address
                from_receiver(stream, data)
        for packet in recording.due() if control["fast"] else []:
            count += 1
            heapq.heappush(queue, (time.monotonic() + control["video_delay"] / 1000, count, streams[VIDEO], packet))
        if not control["fast"] and recording.start is not None:
            recording = Recording() # live again
        while queue and queue[0][0] <= time.monotonic():
            _, _, stream, data = heapq.heappop(queue)
            forward(stream, data)
        if time.monotonic() >= next_report:
            next_report = time.monotonic() + 1
            for stream in streams.values():
                report(stream)
        if control["probes"] and streams[VIDEO].receiver:
            v = streams[VIDEO]
            v.outside.sendto(struct.pack("!BBHII", 0x80, 127, random.getrandbits(16), 0, 1234) + bytes(200), v.receiver)
            v.outside.sendto(struct.pack("!BBHII", 0x80, v.payload, random.getrandbits(16), 0, random.getrandbits(32)) + bytes(50), v.receiver)
            v.outside.sendto(random.randbytes(random.randrange(100)), v.receiver)


def from_receiver(stream, data):
    at = 0
    while at + 4 <= len(data):
        size = 4 * (struct.unpack_from("!H", data, at + 2)[0] + 1)
        kind, form = data[at + 1], data[at] & 31
        if kind == 206 and form == 1:
            pli(stream)
        if kind == 205 and form == 1 and control["rtx"]:
            for i in range(at + 12, at + size, 4):
                first, mask = struct.unpack_from("!HH", data, i)
                for number in [first] + [(first + 1 + b) % 65536 for b in range(16) if mask >> b & 1]:
                    packet = stream.sent.get(number)
                    if packet and stream.receiver:
                        # RFC 4588: its own payload type, numbers and SSRC, and the number of the packet first.
                        start = 12 + (8 if packet[0] & 0x10 else 0)
                        head = packet[:1] + bytes([packet[1] & 0x80 | 108]) + struct.pack("!H", stream.rtx_sequence) + packet[4:8] + struct.pack("!I", stream.rtx) + packet[12:start]
                        stream.rtx_sequence = (stream.rtx_sequence + 1) % 65536
                        stream.outside.sendto(head + packet[2:4] + packet[start:], stream.receiver)
        at += size


def forward(stream, data):
    if not (stream.running and stream.receiver):
        return
    marker, timestamp, payload = data[1] & 0x80, struct.unpack_from("!I", data, 4)[0], data[12:]
    if stream.name == "video" and stream.waiting_for_key:
        if not is_key(payload):
            return
        stream.waiting_for_key = False
    # The time that this RTP time stands for, near now.
    ticks = int(TAI_NOW() * stream.clock)
    media = ticks + ((timestamp - ticks + 2**31) % 2**32 - 2**31)
    if stream.last is None or media > stream.last:
        stream.last = media
    if stream.name == "video" and random.random() * 100 < control["damage"]:
        payload = bytearray(payload)
        for _ in range(random.randrange(1, 20)):
            payload[random.randrange(len(payload))] = random.getrandbits(8)
        payload = bytes(payload)
    head = struct.pack("!BBHII", 0x80, marker | stream.payload, stream.sequence, (timestamp + stream.offset) % 2**32, stream.ssrc)
    if stream.name == "video" and marker:
        # urn:3gpp:video-orientation, id 8, on the last packet of a picture.
        head = bytes([0x90]) + head[1:] + bytes([0xBE, 0xDE, 0, 1, 0x80, control["rotation"] // 90, 0, 0])
    stream.sent[stream.sequence] = head + payload
    stream.sent.pop((stream.sequence - 500) % 65536, None)
    stream.sequence = (stream.sequence + 1) % 65536
    if stream.name == "video" and random.random() * 100 < control["loss"]:
        return
    stream.outside.sendto(head + payload, stream.receiver)


def report(stream):
    if stream.running and stream.receiver and stream.last is not None:
        seconds, part = divmod(stream.last, stream.clock)
        ntp = struct.pack("!II", (seconds + 2208988800) % 2**32, part * 2**32 // stream.clock)
        stream.outside.sendto(struct.pack("!BBHI", 0x80, 200, 6, stream.ssrc) + ntp + struct.pack("!III", (stream.last + stream.offset) % 2**32, 0, 0), stream.receiver)


def port_of(bridge):
    if bridge["name"] == "sender":
        return {"id": "feed-3", "kind": "feed", "feedId": 3, "userId": None, "label": "Comm cam", "enabled": True, "videoAllowed": True,
                "input": {"deviceId": "mxl:1:in", "leftChannel": 1, "rightChannel": 2}, "output": None, "videoSource": bridge["inventory"]["videoSources"][0]["id"]}
    return {"id": "user-2", "kind": "user", "userId": 2, "feedId": None, "label": "Bridge user", "enabled": True, "input": {"deviceId": "bridge:none"},
            "output": {"deviceId": "mxl:1:out", "leftChannel": 1, "rightChannel": 2}, "trigger": {"mode": "external", "targets": []}}


def producers():
    app = {"type": "feed", "id": 3}
    entry = lambda pid, kind, data: {"peerId": "p1", "producerId": pid, "kind": kind, "appData": data, "speakerUserId": None, "speakerName": "Comm cam", "speakerKind": "feed"}
    out = [entry(AUDIO, "audio", app)] if streams[AUDIO].sender else []
    if control["announced"] and control["support"] and streams[VIDEO].sender:
        out.append(entry(VIDEO, "video", {**app, "mediaKind": "video"}))
    return out


def answer(method, path, body):
    """(status, JSON) of a call."""
    if path == "/api/v1/health":
        return 200, {"ok": True, "appVersion": "1.6.10"}
    if path == "/api/v1/bridge/announce":
        bridges[body["bridgeId"]] = body
        return 200, {"bridgeToken": "token", "appVersion": "1.6.10", "config": {"revision": "1", "ports": [port_of(body)]}}
    if found := re.fullmatch(r"/api/v1/bridge/([^/]+)/(config|status|disconnect)", path):
        return (200, {"revision": "1", "ports": [port_of(bridges[found[1]])]}) if found[1] in bridges else (404, {})
    if path == "/api/v1/bridge/sessions":
        events[body["portId"]] = [{"id": f"e{i}", "event": "new-producer", "payload": p} for i, p in enumerate(producers())]
        return 200, {"sessionId": body["portId"], **({"feedVideo": body.get("feedVideo") is True} if control["support"] else {})}
    if not (found := re.fullmatch(r"/api/v1/bridge/sessions/([^/]+)(/.*)?", path)):
        return 404, {}
    session, rest = found[1], found[2] or ""
    if session not in events:
        return 404, {}
    if rest == "/events":
        out, events[session] = events[session], []
        return 200, {"events": out}
    if rest == "/active-producers":
        return 200, {"producers": producers()}
    if rest == "/plain-send-transport":
        return 200, {"ip": IP, "port": 40000, "payloadType": 100, "ssrc": 11}
    if rest == "/video-send-transport":
        return 200, {"ip": IP, "port": 40002, "payloadType": 102, "ssrc": 12}
    if rest in ("/producers", "/video-producer"):
        return 200, {"id": AUDIO if rest == "/producers" else VIDEO}
    if rest == "/consumers" and method == "POST":
        name = body["producerId"]
        if name == VIDEO and control["refuse"]:
            return 403, {"error": "Feed video is not available to this Bridge user"}
        stream = streams[name]
        stream.consume()
        if name == AUDIO:
            rtp = {"codecs": [{"mimeType": "audio/opus", "payloadType": 100, "clockRate": 48000, "channels": 2}], "encodings": [{"ssrc": stream.ssrc}]}
        else:
            rtp = {"codecs": [{"mimeType": "video/H264", "payloadType": 107, "clockRate": 90000, "parameters": {"packetization-mode": 1}},
                              {"mimeType": "video/rtx", "payloadType": 108, "clockRate": 90000, "parameters": {"apt": 107}}],
                   "headerExtensions": [{"uri": "urn:3gpp:video-orientation", "id": 8}], "encodings": [{"ssrc": stream.ssrc, "rtx": {"ssrc": stream.rtx}}]}
        return 200, {"id": "consumer-" + name, "producerId": name, "kind": stream.name, "rtpParameters": rtp, "transport": {"ip": IP, "port": stream.outside.getsockname()[1]}}
    if found := re.fullmatch(r"/consumers/consumer-([^/]+)(/resume)?", rest):
        stream = streams[found[1]]
        stream.running = method == "POST"
        if stream.name == "video" and stream.running:
            pli(stream)
        return 200, {"ok": True}
    return 200, {"ok": True}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def handle_any(self):
        url = urlparse(self.path)
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length") or 0)) or b"{}")
        with lock:
            if url.path == "/control":
                before = control["announced"]
                control.update({k: int(v) for k, v in parse_qsl(url.query)})
                if control["announced"] != before and "user-2" in events:
                    name = "new-producer" if control["announced"] else "producer-closed"
                    payload = next((p for p in producers() if p["kind"] == "video"), {"producerId": VIDEO})
                    events["user-2"].append({"id": f"c{time.monotonic()}", "event": name, "payload": payload})
                status, out = 200, control
            else:
                status, out = answer(self.command, url.path, body)
        data = json.dumps(out).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    do_GET = do_POST = do_PUT = do_DELETE = handle_any

    def log_message(self, *_):
        pass


threading.Thread(target=relay, daemon=True).start()
ThreadingHTTPServer(("0.0.0.0", 8443), Handler).serve_forever()
