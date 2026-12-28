"""The cases of reopen.sh: reopen_cases.py <bridge container> <curl> <web url> <nmos url>.

Every writer has its own audio level, and the feed's picture counter only counts pictures read from
MXL at the current time. So "back" means: read from the new flow, not left over from the old one.
"""
import json
import subprocess
import sys
import time

BRIDGE, CURL, WEB, NMOS = sys.argv[1:]
LIMIT_S = 3.0
ROOT = "/Volumes/mxl"
CAM10 = ("cam10", "10101010-0000-4000-8000-000000000010")
CAM1 = ("cam1", "10101010-0000-4000-8000-000000000001")
STAGE = ("stage", "10101010-0000-4000-8000-0000000000ff")
AUDIO = "aaaaaaaa-0000-4000-8000-000000000001"
VIDEO = "bbbbbbbb-0000-4000-8000-000000000001"
level = -20.0
failed = []


def sh(script):
    subprocess.run(["docker", "exec", BRIDGE, "sh", "-c", script], check=True)


def curl(*args):
    return json.loads(subprocess.run([CURL, "-s", "-m", "3", *args], check=True, capture_output=True).stdout or "{}")


def status():
    ports = curl(WEB + "/api/v1/status")["ports"]
    user = next(p for p in ports if p["kind"] == "user")
    video = next(p for p in ports if p["kind"] == "feed")["video"]
    return user["input_db"], video


def opens():
    log = subprocess.run(["docker", "logs", BRIDGE], capture_output=True, text=True)
    return sum("_input_open" in line for line in (log.stdout + log.stderr).splitlines())


def domain(which, extra=""):
    path = f"{ROOT}/{which[0]}"
    sh(f"mkdir -p {path}; [ -e {path}/domain_def.json ] || echo '{{\"id\":\"{which[1]}\",\"label\":\"\",\"description\":\"\",\"tags\":{{}}{extra}}}' >{path}/domain_def.json")


def start(which, first=":", size="1920x1080", fps=50, channels=2):
    """Start both writers (after the shell command `first`), with a new audio level."""
    global level
    level = -32.0 if level > -26 else -20.0
    domain(which)
    path = f"{ROOT}/{which[0]}"
    tools = {
        "a": f"ttb-flow-tool write {path} {AUDIO} 600 1000 {channels} {level}",
        "v": f"ttb-flow-tool write-video {path} {VIDEO} 600 {size} {fps}",
    }
    for name, tool in tools.items():
        script = f"{first.replace('@', name)}; echo $$ >/tmp/{name}.pid; exec {tool}"
        subprocess.run(["docker", "exec", "-d", BRIDGE, "sh", "-c", script], check=True)


def end(sig, name="@"):
    """Shell: signal the writer and wait until it is gone."""
    return f"p=$(cat /tmp/{name}.pid); kill -{sig} $p; while kill -0 $p 2>/dev/null; do :; done"


def stop(sig="TERM"):
    for name in "av":
        sh(end(sig, name))


def patch(what, which, enable=True):
    ids = {r["what"]: r["id"] for r in curl(WEB + "/api/v1/nmos")["resources"]}
    params = {"mxl_domain_id": which[1], "mxl_flow_id": AUDIO if what == "talk audio" else VIDEO}
    body = {"master_enable": enable, "activation": {"mode": "activate_immediate"}, "transport_params": [params]}
    curl("-X", "PATCH", "-H", "Content-Type: application/json", "-d", json.dumps(body), f"{NMOS}/x-nmos/connection/v1.2/single/receivers/{ids[what]}/staged")


def route(which, enable=True):
    patch("talk audio", which, enable)
    patch("feed video", which, enable)


def back(name, source="1080p50"):
    """Wait until the new audio level and at least 5 new pictures of the right format arrived."""
    begin = time.monotonic()
    _, video = status()
    pictures, audio_s, video_s = video["frames"], None, None
    while time.monotonic() - begin < 3 * LIMIT_S and (audio_s is None or video_s is None):
        db, video = status()
        now = time.monotonic() - begin
        if audio_s is None and abs(db - level) < 1:
            audio_s = now
        if video_s is None and video["state"] == "running" and video["source"] == source and video["frames"] >= pictures + 5:
            video_s = now
        time.sleep(0.03)
    ok = audio_s is not None and video_s is not None and max(audio_s, video_s) <= LIMIT_S
    text = ", ".join(f"{what} {'never' if s is None else f'{s:.1f} s'}" for what, s in (("audio", audio_s), ("picture", video_s)))
    print(f"{'ok  ' if ok else 'FAIL'} {name}: {text}", flush=True)
    if not ok:
        failed.append(name)
        # A clean start for the next case.
        route(CAM10, False)
        time.sleep(1)
        route(CAM10)
        time.sleep(2)


def away(name, seconds):
    """The source is away: silence and the slate at the latest after 2 s, until the end."""
    time.sleep(2)
    begin = time.monotonic()
    wrong = set()
    while time.monotonic() - begin < seconds - 2:
        db, video = status()
        if db > -100:
            wrong.add(f"audio {db:.0f} dB")
        if video["state"] != "slate":
            wrong.add("feed video " + video["state"])
        time.sleep(0.1)
    if wrong:
        print(f"FAIL {name}, while the source is away: {', '.join(sorted(wrong))}", flush=True)
        failed.append(name + " (away)")


domain(CAM10)
start(CAM10)
route(CAM10)
back("first connection")

for sig, seconds in (("STOP", 5),):
    sh(f"kill -{sig} $(cat /tmp/a.pid) $(cat /tmp/v.pid)")
    away("writer paused 5 s", seconds)
    sh("kill -CONT $(cat /tmp/a.pid) $(cat /tmp/v.pid)")
    back("writer paused 5 s")

for seconds in (5, 10):
    name = f"writer stopped, flow deleted, back after {seconds} s"
    stop()
    away(name, seconds)
    start(CAM10)
    back(name)

start(CAM10, end("TERM"))
back("replaced at once")
start(CAM10, end("TERM"))
back("replaced at once again")
start(CAM10, end("TERM"), channels=8)
back("replaced, 8 audio channels")
start(CAM10, end("TERM"), channels=1, size="1280x720")
back("replaced, 1 audio channel, 720p50", "720p50")
start(CAM10, end("TERM"), fps=25)
back("replaced, 2 audio channels, 1080p25", "1080p25")
start(CAM10, end("TERM"))
back("replaced, 1080p50 again")

sh("kill -USR1 $(cat /tmp/v.pid)")
time.sleep(0.5)
start(CAM10, end("TERM"))
back("replaced while the last picture was invalid")

name = "writer killed, files left, new writer after 4 s"
stop("KILL")
away(name, 4)
start(CAM10)
back(name)

for seconds in (5, 10):
    name = f"whole domain gone, back after {seconds} s"
    stop()
    # MXL leaves a .mxl-tmp-* folder when a writer takes over the audio files of a killed one.
    sh(f"cd {ROOT}/cam10 && rm -f domain_def.json options.json .mxl-tmp-*/* && for d in .mxl-tmp-*; do [ ! -d $d ] || rmdir $d; done && cd .. && rmdir cam10")
    away(name, seconds)
    start(CAM10)
    back(name)

# As a mirror does it: the new flow is written elsewhere, then renamed into place.
sh("cp /tmp/a.pid /tmp/olda.pid; cp /tmp/v.pid /tmp/oldv.pid")
start(STAGE)
time.sleep(1)
sh(f"cd {ROOT}; mkdir -p old; for f in {AUDIO} {VIDEO}; do mv cam10/$f.mxl-flow old/; mv stage/$f.mxl-flow cam10/; done")
back("replaced by rename")
for name in ("olda", "oldv"):
    sh(end("KILL", name))

start(CAM10, end("KILL"))
time.sleep(0.3)
route(CAM10)
back("replaced, then an unchanged IS-05 activation")

route(CAM10, False)
time.sleep(1)
db, video = status()
if db > -100 or video["state"] != "slate":
    failed.append("master_enable false")
    print(f"FAIL master_enable false: audio {db:.0f} dB, feed video {video['state']}")
route(CAM10)
back("master_enable false, then true")

# The same flow ids in another domain, whose name is the beginning of the current one's.
sh("mv /tmp/a.pid /tmp/olda.pid; mv /tmp/v.pid /tmp/oldv.pid")
start(CAM1, size="1280x720")
time.sleep(1)
route(CAM1)
back("new route cam10 -> cam1, same flow ids", "720p50")
for name in ("olda", "oldv"):
    sh(end("TERM", name))

# A mirror domain can carry the id of its origin; here it does not have the flow.
for name in ("aaa", "zzz"):
    domain((name, CAM1[1]), ",\"x-mxl-fabrics-agent\":{}")
start(CAM1, end("TERM"))
route(CAM1)
back("a second domain with the same id, without the flow")

# The source moves between two domains with the same id, without a new route. The writer of the old
# one is killed: its files stay, but nothing is written into them.
for name, which in (
    ("origin dead, flow live in the mirror", ("aaa", CAM1[1])),
    ("mirror dead, flow live in the origin again", CAM1),
    ("origin and first mirror dead, flow live in the second mirror", ("zzz", CAM1[1])),
):
    stop("KILL")
    opened = opens()
    away(name, 4)
    if opens() != opened:
        print(f"FAIL {name}: changed between dead copies")
        failed.append(name + " (dead copies)")
    start(which)
    back(name)
late = curl(WEB + "/api/v1/status")["media_ticks_late"]
print(f"     late media ticks in all cases: {late:.0f}")

print(f"{len(failed)} failed" if failed else "all cases passed")
sys.exit(1 if failed else 0)
