#!/usr/bin/env python3
"""Feed video return (SPECIFICATION.md F13): the camera of a TalkToMe feed as an MXL flow.

  TTM_IMAGE=<TalkToMe with feed video for bridges> tests/integration/feed_video_return.py <bridge image> [test ...]

Without test names all run: browser file commentary order unassign talktome bridge h264 loss load. "old" checks a TalkToMe that
does not give feed video to bridges (TTM_IMAGE is then such a version) and runs alone.

Needs docker, and for the browser the Playwright image; its npm package comes from PLAYWRIGHT_DIR (a directory
with node_modules/playwright) or is installed into a volume. Everything runs on an internal network.
Environment: PREFIX, SUBNET (a /24), BROWSER_IMAGE, NETEM_IMAGE (an image with tc, else one is built), KEEP=1 (leave the containers), FORMAT,
SEVERAL_PRODUCTIONS=1 (switch them on in TalkToMe; its default is one).
"""
import json
import os
import re
import ssl
import subprocess
import sys
import time
import urllib.error
import urllib.request

IMAGE = sys.argv[1]
ENV = os.environ.get
PREFIX = ENV("PREFIX", "ttb")
NET, TTM, BRIDGE, SENDER, BROWSER, WORK = (f"{PREFIX}-vr-{n}" for n in ("net", "talktome", "bridge", "sender", "browser", "work"))
SUBNET = ENV("SUBNET", "172.30.78.0/24")
TTM_IP, BRIDGE_IP, SENDER_IP, BROWSER_IP = (SUBNET.replace("0/24", n) for n in ("10", "20", "21", "30"))
TTM_IMAGE = ENV("TTM_IMAGE") or sys.exit("TTM_IMAGE is not set")
BROWSER_IMAGE = ENV("BROWSER_IMAGE", "mcr.microsoft.com/playwright:v1.49.1-noble")
FORMAT = ENV("FORMAT", "1080p50")
HERE = os.path.dirname(os.path.abspath(__file__))
KEY, PASSWORD = "ci-test-key", "Video-return-pw-1"
TLS = ssl.create_default_context()
TLS.check_hostname, TLS.verify_mode = False, ssl.CERT_NONE
failed, ids = [], {}
cookie = ""


def docker(*args, check=True, binary=False):
    done = subprocess.run(["docker", *args], check=False, capture_output=True, text=not binary)
    if check and done.returncode != 0:
        raise RuntimeError(f"docker {' '.join(args)}: {done.stderr}")
    return done.stdout if binary else done.stdout.strip()


def http(url, method="GET", body=None, headers=None, seconds=60):
    """Status code (0 = no answer), the JSON body (or text), and the headers."""
    data = None if body is None else json.dumps(body).encode()
    request = urllib.request.Request(url, data, {"Content-Type": "application/json", **(headers or {})}, method=method)
    try:
        with urllib.request.urlopen(request, timeout=seconds, context=TLS if url.startswith("https") else None) as r:
            code, text, head = r.status, r.read().decode(), r.headers
    except urllib.error.HTTPError as e:
        code, text, head = e.code, e.read().decode(), e.headers
    except OSError as e:
        return 0, str(e), {}
    try:
        return code, json.loads(text), head
    except ValueError:
        return code, text, head


def wait(test, seconds, every=0.2):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if test():
            return True
        time.sleep(every)
    return False


def check(ok, what, seen=""):
    print(f"{'ok  ' if ok else 'FAIL'} {what}{f': {seen}' if seen != '' else ''}", flush=True)
    if not ok:
        failed.append(what)
    return ok


def ttm(method, path, body=None):
    code, answer, _ = http(f"https://{TTM_IP}:8443{path}", method, body, {"Cookie": cookie})
    if code >= 400 or code == 0:
        raise RuntimeError(f"{method} {path}: {code} {answer}")
    return answer


def order(what, **values):
    """An order to browser_sender.cjs."""
    query = "&".join(f"{k}={urllib.request.quote(str(v))}" for k, v in values.items())
    code, answer, _ = http(f"http://{BROWSER_IP}:9000/{what}?{query}", seconds=120)
    if code != 200 or "error" in answer:
        raise RuntimeError(f"browser {what}: {code} {answer}")
    return answer


def status(ip=BRIDGE_IP):
    answer = http(f"http://{ip}:8210/api/v1/status")[1]
    return answer if isinstance(answer, dict) else {"channels": [{}], "ports": []}


def video():
    return status()["channels"][0].get("video_return", {})


def feed_audio():
    """The consumer that carries the feed's audio."""
    return next((c for p in status()["ports"] for c in p["consumers"] if c["via"].startswith("feed ")), {})


def tool(*args, ip_name=BRIDGE, binary=False):
    return docker("exec", ip_name, "ttb-flow-tool", *args, binary=binary)


def flows():
    s = status()["channels"][0]
    domain = http(f"http://{BRIDGE_IP}:8210/api/v1/nmos")[1]["domain_id"]
    return f"/Volumes/mxl/{domain}", s["video_return"]["flow_id"], s["return_flow_id"]


def measure(seconds):
    folder, picture, sound = flows()
    return json.loads(tool("measure-av", folder, picture, str(seconds), sound))


class Picture:
    """The newest grain as R'G'B'."""

    def __init__(self):
        folder, flow, _ = flows()
        data = tool("snapshot", folder, flow, "0", binary=True)
        head = re.match(rb"P6\n(\d+) (\d+)\n255\n", data)
        self.width, self.height = int(head[1]), int(head[2])
        self.data = data[head.end():]

    def at(self, x, y):
        """The mean of 5×5 pixels around a place given as a part (0..1) of the picture."""
        px, py = int(x * self.width), int(y * self.height)
        total = [0, 0, 0]
        for row in range(py - 2, py + 3):
            for column in range(px - 2, px + 3):
                i = 3 * (row * self.width + column)
                for c in range(3):
                    total[c] += self.data[i + c]
        return tuple(round(t / 25) for t in total)

    def bright(self, x, y):
        i = 3 * (y * self.width + x)
        return self.data[i + 1] > 128

    def disc(self, x, y, box=(0.0, 1.0)):
        """Width and height in pixels of the white disc around (x, y)."""
        px, py = int(x * self.width), int(y * self.height)
        width = sum(self.bright(i, py) for i in range(int(0.62 * self.width), int(box[1] * self.width)))
        height = sum(self.bright(px, i) for i in range(int(0.52 * self.height), self.height))
        return width, height


BARS = [(255, 255, 255), (255, 255, 0), (0, 255, 255), (0, 255, 0), (255, 0, 255), (255, 0, 0), (0, 0, 255), (128, 128, 128)]


def check_picture(what, tolerance=16, left=0.0, right=1.0):
    """Bars, corner and disc of the test picture, which fills the output from `left` to `right`."""
    p = Picture()
    place = lambda x: left + x * (right - left)
    seen = [p.at(place((i + 0.5) / 8), 0.25) for i in range(8)]
    worst = max(abs(a - b) for s, w in zip(seen, BARS) for a, b in zip(s, w))
    check(worst <= tolerance, f"{what}: colours", f"worst difference {worst} of 255, {seen}")
    corners = [p.at(place(0.05), 0.95), p.at(place(0.95), 0.95), p.at(place(0.05), 0.75)]
    check(corners[0][1] > 230 and max(corners[1]) < 25 and max(corners[2]) < 25, f"{what}: not mirrored, not turned", corners)
    width, height = p.disc(place(0.8), 0.75, (0.0, right))
    check(abs(width - height) <= 4 and abs(height - 0.3 * p.height) <= 6, f"{what}: the disc is round", f"{width}x{height} of {p.width}x{p.height}")
    if left > 0:
        check(max(p.at(left / 2, 0.3)) < 5 and max(p.at(1 - left / 2, 0.3)) < 5, f"{what}: black at the sides")


# --- the set-up


def network():
    docker("network", "create", "--internal", "--subnet", SUBNET, NET)


def start_talktome():
    docker("run", "-d", "--name", TTM, "-m", "1g", "--network", NET, "--ip", TTM_IP, "-e", f"PUBLIC_IP={TTM_IP}", "-e", "HTTP_PORT=off", "-e", "MDNS_HOST=off",
           "-e", f"COMPANION_API_KEY={KEY}", TTM_IMAGE)
    talktome_up()


def talktome_up():
    global cookie
    if not wait(lambda: http(f"https://{TTM_IP}:8443/api/v1/health", seconds=2)[0] == 200, 60, 0.5):
        raise RuntimeError("TalkToMe does not answer: " + docker("logs", "--tail", "20", TTM))
    head = http(f"https://{TTM_IP}:8443/admin/login", "POST", {"name": "admin", "password": "talktom3"})[2]
    cookie = head["Set-Cookie"].split(";")[0]


def seed():
    """A bridge user, the comm cam feed it may see, a second feed, and a commentator."""
    for name in ("bridge", "commentator", "producer"):
        ids[name] = ttm("POST", "/users", {"name": name, "password": PASSWORD})["id"]
    for name in ("comm cam", "second cam"):
        ids[name] = ttm("POST", "/feeds", {"name": name, "password": PASSWORD})["id"]
        ttm("PUT", f"/admin/feeds/{ids[name]}/feed-video", {"allowFeedVideo": True})
    assign("comm cam")
    if ENV("SEVERAL_PRODUCTIONS") == "1":
        http(f"https://{TTM_IP}:8443/admin/settings/multiple-productions", "PUT", {"enabled": True}, {"Cookie": cookie})


def assign(target, on=True, user="bridge", kind="feed"):
    production = ids.setdefault("production", ttm("GET", "/admin/productions")[0]["id"])
    path = f"/admin/productions/{production}/users/{ids[user]}/targets"
    if on:
        ttm("POST", path, {"targetType": kind, "targetId": ids[target]})
    else:
        ttm("DELETE", f"{path}/{kind}/{ids[target]}")


def start_bridge(name=BRIDGE, ip=BRIDGE_IP, *more):
    docker("run", "-d", "--name", name, "-m", "1500m", "--network", NET, "--ip", ip, "--user", "1000:1000", "--cap-drop", "ALL", "--security-opt", "no-new-privileges",
           "--tmpfs", "/Volumes/mxl:size=768m,uid=1000,gid=1000", "--tmpfs", "/config:uid=1000,gid=1000",
           "-e", f"NMOS_HOST_ADDRESS={ip}", "-e", f"NMOS_SEED={name}", "-e", f"BRIDGE_NAME={name}", "-e", "NMOS_DNS_SD=false", "-e", "MXL_CLEANUP_ON_EXIT=true",
           "-e", "VIDEO_ENCODER=cpu", "-e", f"TALKTOME_URL=https://{TTM_IP}:8443", "-e", "TALKTOME_TLS_VERIFY=false", "-e", f"TALKTOME_API_KEY={KEY}",
           "-e", "CHANNELS=2", *more, IMAGE)
    if not wait(lambda: status(ip).get("announced"), 30):
        raise RuntimeError("the bridge is not announced")


def assign_bridge():
    ttm("PUT", f"/users/{ids['bridge']}/bridge-endpoint", {
        "enabled": True, "bridgeDevice": status()["bridge_id"], "inputDevice": "mxl:1:in", "inputLeftChannel": 1, "inputRightChannel": 2,
        "outputDevice": "mxl:1:out", "outputLeftChannel": 1, "outputRightChannel": 2, "triggerMode": "external", "triggerTargets": []})
    if not wait(lambda: status()["ports"] and status()["ports"][0]["state"] == "ready", 30):
        raise RuntimeError("the port has no session")


def start_browser():
    modules = ENV("PLAYWRIGHT_DIR")
    if not modules:
        docker("volume", "create", WORK)
        docker("run", "--rm", "-m", "1g", "-v", f"{WORK}:/w", "-w", "/w", BROWSER_IMAGE, "sh", "-c", "npm init -y && npm i --no-audit --no-fund playwright@1.49.1")
    docker("run", "-d", "--init", "--name", BROWSER, "-m", "3g", "--shm-size", "512m", "--network", NET, "--ip", BROWSER_IP, "-v", f"{modules or WORK}:/w:ro",
           "-v", f"{HERE}/browser_sender.cjs:/app/browser_sender.cjs:ro", "-e", "NODE_PATH=/w/node_modules", "-e", f"TALKTOME_URL=https://{TTM_IP}:8443",
           "-e", "CAMERA_FILE=/tmp/camera.mjpeg", BROWSER_IMAGE, "node", "/app/browser_sender.cjs")
    if not wait(lambda: http(f"http://{BROWSER_IP}:9000/state", seconds=2)[0] == 200, 30):
        raise RuntimeError("the browser does not start: " + docker("logs", BROWSER))


def running(seconds=20):
    return wait(lambda: video().get("state") == "running", seconds)


def cleanup():
    if ENV("KEEP") == "1":
        return
    docker("rm", "-f", "-v", BRIDGE, SENDER, BROWSER, TTM, check=False)
    docker("volume", "rm", WORK, check=False)
    docker("network", "rm", NET, check=False)


# --- the tests


def test_browser():
    print("- a feed from the browser (VP8)")
    folder, flow, _ = flows()
    check(video()["state"] == "waiting", "no camera yet", video()["reason"])
    idle = measure(2)
    check(idle["missing"] == 0 and idle["black"] == idle["grains"] > 40, "black is written on the grid without a camera", idle)
    began = time.monotonic()
    order("open", name="comm cam", password=PASSWORD)
    check(running(), "a camera started after the bridge", f"{time.monotonic() - began:.1f} s after the log-in began, {video()['codec']} {video()['source']}")
    time.sleep(3)
    check_picture("VP8 1280x720")
    s = video()
    check(s["feed_id"] == ids["comm cam"] and s["feeds"] == [{"id": ids["comm cam"], "name": s["feed"]}], "the status names the feed", (s["feed_id"], s["feed"]))
    m = measure(20)
    check(m["missing"] == 0 and m["black"] == 0, "no grain is missing or black", m)
    check(s["packets_lost"] == 0 and s["decoder_errors"] == 0, "nothing lost", {k: s[k] for k in ("packets", "packets_lost", "decoder_errors", "keyframe_requests", "fps")})
    print("- lip sync")
    wait(lambda: video()["sync"]["active"] and abs(video()["sync"]["error_ms"]) < 6, 40)
    s = video()
    check(s["sync"]["active"] and abs(s["sync"]["error_ms"]) < 10, "the audio follows the video", (s["sync"], {k: feed_audio()[k] for k in ("jitter_ms", "target_ms", "sync_delay_ms") if feed_audio()}))
    m = measure(30)
    check(m["audio_minus_video_ms"]["count"] >= 25 and abs(m["audio_minus_video_ms"]["median"]) <= 40, "a white field and a tone of the same moment", m)
    print("- another size during the stream")
    for width, height, left in ((640, 360, 0.0), (640, 480, 0.125), (1280, 720, 0.0)):
        order("resize", width=width, height=height)
        want = f"{width}x{height}"
        check(wait(lambda: video()["source"] == want, 10), f"the decoder follows to {want}")
        time.sleep(1.5)
        check_picture(want, 24, left, 1 - left)
    print("- camera off and on")
    order("camera", on=0)
    check(wait(lambda: video()["state"] != "running", 5), "the state shows it", (video()["state"], video()["reason"]))
    time.sleep(2)
    m = measure(2)
    check(m["black"] == m["grains"] and m["missing"] == 0, "black after the hold, still on the grid", m)
    order("camera", on=1)
    check(running(), "on again")
    time.sleep(2)
    check_picture("on again")
    errors = order("state")["errors"]
    check(not errors, "no script errors in the browser", errors)
    order("close")


def test_file():
    print("- Chromium reads the camera from a file")
    order("record", file="/tmp/camera.mjpeg")
    order("open", name="comm cam", password=PASSWORD, source="file")
    check(running(), "the camera runs", video()["source"])
    time.sleep(3)
    check_picture("file", 24)
    order("close")


def test_commentary():
    print("- the comm cam of a commentary user")
    if http(f"https://{TTM_IP}:8443/users/{ids['commentator']}/commentary", "PUT", {}, {"Cookie": cookie})[0] == 404:
        print("     skipped: this TalkToMe has no commentary mode")
        return
    assign("producer", user="commentator", kind="user")
    ttm("PUT", f"/users/{ids['commentator']}/commentary", {
        "enabled": True, "pictureFeedId": ids["second cam"], "extraFeedId": None, "camFeedId": ids["comm cam"], "camAudio": "mic",
        "onAirATarget": {"type": "user", "id": ids["producer"]}, "onAirALabel": "On air", "allowLatch": False})
    order("open", name="commentator", password=PASSWORD, kind="commentary")
    if check(running(30), "the camera runs", (video()["state"], video()["reason"])):
        time.sleep(3)
        check_picture("comm cam", 24)
        wait(lambda: video()["sync"]["active"] and abs(video()["sync"]["error_ms"]) < 6, 40)
        m = measure(20)
        # The page sends a processed copy of the microphone here, which adds about 25 ms before the RTP.
        check(m["missing"] == 0 and abs(m["audio_minus_video_ms"]["median"]) <= 60 and m["audio_minus_video_ms"]["count"] >= 15, "with its sound", m)
    order("close")
    ttm("PUT", f"/users/{ids['commentator']}/commentary", {"enabled": False}) # the feed is free for a bridge again


def test_order():
    print("- the camera runs before the bridge starts")
    order("open", name="comm cam", password=PASSWORD)
    running()
    docker("restart", "-t", "15", BRIDGE)
    wait(lambda: status().get("announced"), 30)
    assign_bridge()
    began = time.monotonic()
    check(running(), "the picture comes", f"{time.monotonic() - began:.1f} s after the session")
    time.sleep(2)
    check_picture("before the bridge")
    print("- two feeds: the first one stays, the settings can choose the other")
    start_bridge_sender("second cam", "1280x720")
    assign("second cam")
    check(wait(lambda: len(video()["feeds"]) == 2, 10), "both are listed", video()["feeds"])
    check(video()["feed_id"] == ids["comm cam"], "the first one stays")
    choose = lambda feed: http(f"http://{BRIDGE_IP}:8210/api/v1/settings", "PUT", {"channels": [{"number": 1, "video_return_feed_id": feed}]})[0]
    check(choose(ids["second cam"]) == 200 and wait(lambda: video()["feed_id"] == ids["second cam"] and video()["state"] == "running", 10), "the other one after a setting", video()["codec"])
    time.sleep(2)
    check_picture("the other feed")
    check(choose(999) == 200 and wait(lambda: video()["state"] == "waiting", 5), "a feed that is not there", video()["reason"])
    choose(0)
    check(running(), "any feed again", video()["feed"])
    assign("second cam", False)
    docker("rm", "-f", "-v", SENDER)
    order("close")


def test_unassign():
    print("- the feed is taken from the bridge user, and feed video is switched off")
    order("open", name="comm cam", password=PASSWORD)
    running()
    before = status()["ports"][0]["sessions_created"]
    assign("comm cam", False)
    check(wait(lambda: video()["state"] == "waiting", 10), "unassigned: no feed", video()["reason"])
    time.sleep(2)
    m = measure(2)
    check(m["black"] == m["grains"], "black", m)
    assign("comm cam")
    check(running(), "assigned again")
    ttm("PUT", f"/admin/feeds/{ids['comm cam']}/feed-video", {"allowFeedVideo": False})
    check(wait(lambda: video()["state"] != "running", 10), "feed video not allowed", (video()["state"], video()["reason"]))
    ttm("PUT", f"/admin/feeds/{ids['comm cam']}/feed-video", {"allowFeedVideo": True})
    check(running(30), "allowed again")
    check(status()["ports"][0]["sessions_created"] == before, "the session was never lost")
    order("close")


def test_talktome():
    print("- TalkToMe restarts")
    order("open", name="comm cam", password=PASSWORD)
    running()
    folder, picture, sound = flows()
    reader = subprocess.Popen(["docker", "exec", BRIDGE, "ttb-flow-tool", "measure-av", folder, picture, "25", sound], stdout=subprocess.PIPE, text=True)
    docker("restart", "-t", "3", TTM)
    talktome_up()
    m = json.loads(reader.communicate()[0])
    check(m["missing"] == 0 and m["black"] > 0, "every grain was written meanwhile", m)
    check(wait(lambda: status()["ports"] and status()["ports"][0]["state"] == "ready", 40), "the port is back")
    if not running(20):
        order("open", name="comm cam", password=PASSWORD) # the page did not reconnect its feed by itself
    check(running(30), "the picture is back", (video()["state"], video()["reason"]))
    order("close")


def test_bridge():
    print("- the bridge restarts, and its sender goes off and on")
    order("open", name="comm cam", password=PASSWORD)
    running()
    before = flows()
    docker("restart", "-t", "15", BRIDGE)
    wait(lambda: status().get("announced"), 30)
    assign_bridge()
    check(running(), "the picture is back")
    check(flows() == before, "the same ids")
    ids_ = {(r["what"], r["kind"]): r for r in http(f"http://{BRIDGE_IP}:8210/api/v1/nmos")[1]["resources"] if r["channel"] == 1}
    sender = ids_["feed video return", "sender"]["id"]
    node = f"http://{BRIDGE_IP}:3310/x-nmos"
    resource = lambda kind, rid: http(f"{node}/node/v1.3/{kind}/{rid}")[1]
    s, f = resource("senders", sender), resource("flows", before[1])
    check(s["label"] == "Channel 1 TalkToMe feed video return" and s["flow_id"] == before[1] and s["tags"]["urn:x-nmos:tag:grouphint/v1.0"] == ["Channel 1:Feed video return"],
          "IS-04 sender", (s["label"], s["tags"]))
    raster = (f["media_type"], f["frame_width"], f["frame_height"], f["interlace_mode"], f["grain_rate"], f["colorspace"], f["transfer_characteristic"])
    definition = json.loads(docker("exec", BRIDGE, "cat", f"{before[0]}/{before[1]}.mxl-flow/flow_def.json"))
    check(f["media_type"] == "video/v210" and definition["frame_width"] == f["frame_width"] and definition["grain_rate"]["numerator"] == f["grain_rate"]["numerator"], "IS-04 flow", raster)

    def switch(on):
        code = http(f"{node}/connection/v1.2/single/senders/{sender}/staged", "PATCH", {"master_enable": on, "activation": {"mode": "activate_immediate"}})[0]
        there = lambda: subprocess.run(["docker", "exec", BRIDGE, "test", "-e", f"{before[0]}/{before[1]}.mxl-flow/data"]).returncode == 0
        check(code == 200 and wait(lambda: there() == on, 3), f"master_enable {on}: the flow is {'there' if on else 'gone'}")
        check(resource("senders", sender)["subscription"]["active"] == on and video()["enabled"] == on and http(f"http://{BRIDGE_IP}:8210/readyz")[0] == 200,
              "IS-04, the status and /readyz agree")

    switch(False)
    check(feed_audio().get("active"), "the audio goes on")
    switch(True)
    began = time.monotonic()
    check(running(3), "the picture follows, black until then", f"{time.monotonic() - began:.1f} s after the flow")
    m = measure(3)
    check(m["black"] == 0 and m["missing"] == 0, "with the picture", m)
    order("close")


def start_bridge_sender(feed, size, fps="50", busy=""):
    """A second bridge that sends the test picture and the tone as a feed: H.264, 25 fps."""
    start_bridge(SENDER, SENDER_IP)
    domain, picture, sound = "/Volumes/mxl/10101010-0000-4000-8000-0000000000aa", "aaaaaaaa-0000-4000-8000-0000000000a1", "aaaaaaaa-0000-4000-8000-0000000000a2"
    docker("exec", "-d", SENDER, "ttb-flow-tool", "write-av", domain, picture, "3600", sound, size, fps, *([busy] if busy else []))
    s = status(SENDER_IP)
    ttm("PUT", f"/feeds/{ids[feed]}/bridge-endpoint", {"enabled": True, "bridgeDevice": s["bridge_id"], "inputDevice": "mxl:1:in", "inputLeftChannel": 1, "inputRightChannel": 2,
                                                       "videoSource": s["channels"][0]["video_source_id"]})
    resources = http(f"http://{SENDER_IP}:8210/api/v1/nmos")[1]["resources"]
    for what, flow in (("talk audio", sound), ("feed video", picture)):
        rid = next(r["id"] for r in resources if r["channel"] == 1 and r["what"] == what)
        http(f"http://{SENDER_IP}:3310/x-nmos/connection/v1.2/single/receivers/{rid}/staged", "PATCH",
             {"master_enable": True, "activation": {"mode": "activate_immediate"}, "transport_params": [{"mxl_domain_id": domain.rsplit("/", 1)[1], "mxl_flow_id": flow}]})
    if not wait(lambda: any(p.get("video", {}).get("state") == "running" for p in status(SENDER_IP)["ports"]), 30):
        raise RuntimeError("the second bridge sends no feed video")


def test_h264():
    print("- a feed from another bridge (H.264), MXL to MXL")
    start_bridge_sender("comm cam", "1920x1080")
    check(running(), "the picture comes", (video()["codec"], video()["source"], video()["reason"]))
    time.sleep(3)
    check_picture("H264 1280x720", 12)
    wait(lambda: video()["sync"]["active"] and abs(video()["sync"]["error_ms"]) < 6, 40)
    m = measure(30)
    # Both signals begin at the full second, so these are the delays through both bridges and TalkToMe.
    check(m["missing"] == 0 and m["black"] == 0 and m["audio_minus_video_ms"]["count"] >= 28, "every grain and every beep", m)
    check(abs(m["audio_minus_video_ms"]["median"]) <= 40, "lip sync", (m["audio_minus_video_ms"], video()["sync"]))
    s = video()
    check(s["packets_lost"] == 0 and s["fps"] > 24, "nothing lost", {k: s[k] for k in ("fps", "delay_ms", "decode_ms", "pictures_late", "pictures_skipped", "packets_lost")})


def test_loss():
    print("- packet loss from TalkToMe to the bridge")
    if video().get("codec") != "H264":
        start_bridge_sender("comm cam", "1920x1080")
        running()

    image = ENV("NETEM_IMAGE")
    if not image:
        image = f"{PREFIX}-vr-netem"
        subprocess.run(["docker", "build", "-q", "-t", image, "-"], input="FROM alpine:3.20\nRUN apk add -q iproute2-tc\n", text=True, check=True, capture_output=True)

    def netem(command):
        docker("run", "--rm", "-m", "64m", "--network", f"container:{TTM}", "--cap-add", "NET_ADMIN", "--entrypoint", "sh", image, "-c", command)

    counters = ("packets", "packets_lost", "packets_recovered", "packets_retransmitted", "frames_dropped", "keyframe_requests", "decoder_errors", "pictures")
    for loss in ("2%", "10%"):
        netem(f"tc qdisc replace dev eth0 root netem loss {loss} delay 10ms 5ms")
        time.sleep(3)
        before = video()
        m = measure(20)
        after = video()
        used = {k: after[k] - before[k] for k in counters}
        check(m["missing"] == 0 and used["pictures"] >= (450 if loss == "2%" else 250), f"{loss} loss: the flow goes on", (used, m["black"], m["audio_minus_video_ms"]))
    netem("tc qdisc del dev eth0 root")
    time.sleep(3)
    check(running(5), "without loss again")
    check_picture("after the loss", 12)


def test_load():
    print("- load, with a picture that has work in it")
    docker("rm", "-f", "-v", SENDER, check=False)
    start_bridge_sender("comm cam", "1280x720", busy="busy")
    running()
    time.sleep(3)

    def cpu():
        lines = http(f"http://{BRIDGE_IP}:8210/metrics")[1].splitlines()
        value = lambda name: float(next(line.split()[-1] for line in lines if line.startswith("mxl_talktome_bridge_" + name + " ")))
        return value("process_cpu_seconds_total"), value("process_resident_memory_bytes") / 1e6, value("media_ticks_late_total")

    before, begin = cpu(), time.monotonic()
    time.sleep(20)
    after = cpu()
    shm = int(docker("exec", BRIDGE, "du", "-sB1", flows()[0]).split()[0]) / 1e6
    s = video()
    print(f"     {s['format']} from {s['source']} at {s['fps']:.1f} fps: CPU {100 * (after[0] - before[0]) / (time.monotonic() - begin):.0f} % of one core, "
          f"resident {after[1]:.0f} MB, MXL domain {shm:.0f} MB, decode and convert {s['decode_ms']:.1f} ms, delay {s['delay_ms']:.0f} ms")
    check(after[2] == before[2], "no late audio tick")


def test_old():
    print("- a TalkToMe without feed video for bridges")
    check(wait(lambda: video()["state"] == "unsupported", 10), "the state says so", (video()["state"], video()["reason"]))
    check("feed_video_return_unsupported" in subprocess.run(["docker", "logs", BRIDGE], capture_output=True, text=True).stderr, "and the log")
    m = measure(3)
    check(m["black"] == m["grains"] > 0 and m["missing"] == 0, "black is written", m)
    check(http(f"http://{BRIDGE_IP}:8210/readyz")[0] == 200 and status()["ports"][0]["state"] == "ready", "ready, and the port has its session")


def main():
    names = sys.argv[2:] or ["browser", "file", "commentary", "order", "unassign", "talktome", "bridge", "h264", "loss", "load"]
    network()
    start_talktome()
    seed()
    start_bridge(BRIDGE, BRIDGE_IP, "-e", "VIDEO_RETURN_CHANNELS=1", "-e", f"VIDEO_RETURN_FORMAT={FORMAT}")
    assign_bridge()
    if set(names) & {"browser", "file", "commentary", "order", "unassign", "talktome", "bridge"}:
        start_browser()
    for name in names:
        globals()["test_" + name]()
    stalled = http(f"http://{BRIDGE_IP}:8210/livez")
    check(stalled[0] == 200, "/livez at the end", stalled[1].strip())
    docker("stop", "-t", "15", BRIDGE)
    code = docker("inspect", "-f", "{{.State.ExitCode}}", BRIDGE)
    check(code == "143", "a clean end", code)


if __name__ == "__main__":
    docker("rm", "-f", "-v", BRIDGE, SENDER, BROWSER, TTM, check=False)
    docker("network", "rm", NET, check=False)
    try:
        main()
    finally:
        if failed or sys.exc_info()[0]:
            print(subprocess.run(["docker", "logs", "--tail", "30", BRIDGE], capture_output=True, text=True).stderr)
        cleanup()
    print(f"{len(failed)} failed" if failed else "PASS")
    sys.exit(1 if failed else 0)
