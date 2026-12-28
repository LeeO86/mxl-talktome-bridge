#!/usr/bin/env python3
"""Bad and idle HTTP clients: http_flood.py <host> <web port>.

A web UI page (WebSocket) stays open and gets its updates, and /livez and /readyz answer within 3 s,
while 1100 other connections send nothing or only half a request. Use the container's address: a
published port ends in Docker's proxy, which can hide the connections from the bridge.
"""
import resource
import socket
import sys
import time

HOST, PORT = sys.argv[1], int(sys.argv[2])
COUNT = 1100
soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
resource.setrlimit(resource.RLIMIT_NOFILE, (min(hard, 4096), hard))


def connect():
    return socket.create_connection((HOST, PORT), timeout=3)


def request(method, path, body=b""):
    """The status line's code; 0 without an answer in 3 s."""
    try:
        with connect() as s:
            s.sendall(f"{method} {path} HTTP/1.1\r\nHost: x\r\nContent-Length: {len(body)}\r\n\r\n".encode() + body)
            return int((s.recv(64).split() or [b"", b"0"])[1])
    except OSError:
        return 0


def threads():
    with connect() as s:
        s.sendall(b"GET /metrics HTTP/1.1\r\nHost: x\r\n\r\n")
        text = b"".join(iter(lambda: s.recv(65536), b"")).decode()
    return int(float(text.split("\nmxl_talktome_bridge_process_threads ")[1].split()[0]))


def check(ok, what, seen=""):
    print(f"{'ok  ' if ok else 'FAIL'} {what} {'' if ok else seen}", flush=True)
    if not ok:
        sys.exit(1)


code = request("POST", "/api/v1/ports/1/talk", b"[" * 100_000)
check(code == 400 and request("GET", "/livez") == 200, "100 kB of nested JSON", code)

page = connect()
page.sendall(b"GET /api/v1/events HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nSec-WebSocket-Key: dGVzdA==\r\n\r\n")
check(b" 101 " in page.recv(4096), "a web UI page connects")

before = threads()
idle = []
for i in range(COUNT):
    try:
        idle.append(connect())
        if i % 2:
            idle[-1].sendall(b"PUT /api/v1/settings HTTP/1.1\r\nContent-Length: 1000\r\n\r\n{")
    except OSError:
        break
check(len(idle) == COUNT, f"{COUNT} idle connections", len(idle))
extra = threads() - before
check(extra <= 128, f"{extra} more threads")
slowest, begin = 0.0, time.monotonic()
while time.monotonic() - begin < 8:
    start = time.monotonic()
    codes = request("GET", "/livez"), request("GET", "/readyz")
    slowest = max(slowest, time.monotonic() - start)
    if codes[0] != 200 or codes[1] == 0:
        check(False, "health endpoints with idle connections", codes)
    time.sleep(0.2)
check(True, f"health endpoints with idle connections, slowest pair {slowest * 1000:.0f} ms")

# Only updates that are sent from now on count.
page.settimeout(0.01)
try:
    while page.recv(65536):
        pass
except TimeoutError:
    pass
page.settimeout(3)
try:
    alive = len(page.recv(4096)) > 0
except OSError:
    alive = False
check(alive, "the page still gets updates")
