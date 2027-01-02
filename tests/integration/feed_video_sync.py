#!/usr/bin/env python3
"""Feed video return (SPECIFICATION.md F13) against fake_talktome.py: lip sync with exact clocks and different delays,
turned pictures, foreign packets, loss, a refused feed, a server without the feature, and a thread that hangs.

  tests/integration/feed_video_sync.py <bridge image> [server|sync|off|fast|gaps|slow|faults|turned|hang ...]

Needs docker only. One bridge sends the test picture and a beep of ttb-flow-tool as a feed (H.264), a second one takes
it. Environment: PREFIX, SUBNET (a /24), PY_IMAGE, KEEP=1, FORMAT.
"""
import json
import os
import subprocess
import sys
import time

os.environ.setdefault("TTM_IMAGE", "none")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import feed_video_return as lab  # noqa: E402
from feed_video_return import BRIDGE, BRIDGE_IP, SENDER, SENDER_IP, TTM, TTM_IP, check, docker, http, measure, status, video, wait  # noqa: E402

DOMAIN = "10101010-0000-4000-8000-0000000000aa"
PICTURE, SOUND = "aaaaaaaa-0000-4000-8000-0000000000a1", "aaaaaaaa-0000-4000-8000-0000000000a2"


def control(**values):
    http(f"http://{TTM_IP}:8443/control?" + "&".join(f"{k}={v}" for k, v in values.items()))


def bridge(name, container, ip, *more):
    docker("run", "-d", "--name", container, "-m", "1500m", "--network", lab.NET, "--ip", ip, "--user", "1000:1000", "--tmpfs", "/Volumes/mxl:size=768m,uid=1000,gid=1000",
           "--tmpfs", "/config:uid=1000,gid=1000", "-e", f"NMOS_HOST_ADDRESS={ip}", "-e", f"NMOS_SEED={name}", "-e", f"BRIDGE_NAME={name}", "-e", "CHANNELS=1", "-e", "VIDEO_ENCODER=cpu",
           "-e", "MXL_CLEANUP_ON_EXIT=true", "-e", f"TALKTOME_URL=http://{TTM_IP}:8443", "-e", "TALKTOME_API_KEY=x", "-e", "TALKTOME_EVENTS=poll", *more, lab.IMAGE)
    if not wait(lambda: status(ip)["ports"] and status(ip)["ports"][0]["state"] == "ready", 30):
        raise RuntimeError(f"{name}: no session")


def synced(what, limit, seconds=45):
    """Waits until the bridge says so, then measures it."""
    time.sleep(17) # a smaller delay counts after 10 s in the window and 5 s of patience
    wait(lambda: video()["sync"]["active"] and abs(video()["sync"]["error_ms"]) < 5, seconds)
    m = measure(15)
    s = video()["sync"]
    d = m["audio_minus_video_ms"]
    check(d["count"] >= 14 and abs(d["median"]) <= limit and max(abs(d["min"]), abs(d["max"])) <= limit + 10 and m["missing"] == 0, what,
          {"apart": d, "picture": m["video_ms"]["median"], "sound": m["audio_ms"]["median"], "black": m["black"], "status": s})
    return s


def source(*more):
    """(Re)starts the test picture and the beep that the first bridge sends."""
    docker("exec", SENDER, "sh", "-c", "for p in /proc/[0-9]*; do grep -qs [w]rite-av $p/cmdline && kill ${p#/proc/}; done; sleep 1")
    docker("exec", "-d", SENDER, "ttb-flow-tool", "write-av", f"/Volumes/mxl/{DOMAIN}", PICTURE, "3600", SOUND, "1280x720", "50", *more)


def setup():
    lab.network()
    docker("run", "-d", "--name", TTM, "-m", "256m", "--network", lab.NET, "--ip", TTM_IP, "-v", f"{lab.HERE}/fake_talktome.py:/fake_talktome.py:ro",
           os.environ.get("PY_IMAGE", "python:3.12-slim"), "python3", "-I", "/fake_talktome.py", TTM_IP)
    if not wait(lambda: http(f"http://{TTM_IP}:8443/api/v1/health")[0] == 200, 20):
        raise RuntimeError("the fake TalkToMe does not start: " + docker("logs", TTM))
    bridge("sender", SENDER, SENDER_IP)
    source()
    for r in http(f"http://{SENDER_IP}:8210/api/v1/nmos")[1]["resources"]:
        if r["kind"] == "receiver":
            http(f"http://{SENDER_IP}:3310/x-nmos/connection/v1.2/single/receivers/{r['id']}/staged", "PATCH",
                 {"master_enable": True, "activation": {"mode": "activate_immediate"},
                  "transport_params": [{"mxl_domain_id": DOMAIN, "mxl_flow_id": SOUND if r["what"] == "talk audio" else PICTURE}]})
    wait(lambda: status(SENDER_IP)["ports"][0].get("video", {}).get("state") == "running", 20)
    bridge("receiver", BRIDGE, BRIDGE_IP, "-e", "VIDEO_RETURN_CHANNELS=1", "-e", f"VIDEO_RETURN_FORMAT={lab.FORMAT}")
    lab.running(10)


def test_server():
    print("- a server without the feature, then a feed that is refused")
    control(support=0)
    docker("restart", "-t", "15", BRIDGE)
    wait(lambda: video().get("state") == "unsupported", 20)
    check(video()["state"] == "unsupported" and "too old" in video()["reason"], "too old", video()["reason"])
    control(support=1, refuse=1)
    docker("restart", "-t", "15", BRIDGE)
    check(wait(lambda: video().get("state") == "refused", 20), "refused", video().get("reason"))
    sessions = status()["ports"][0]["sessions_created"]
    time.sleep(3)
    s = status()
    check(s["token_set"] and s["ports"][0]["sessions_created"] == sessions and s["ports"][0]["state"] == "ready" and s["ports"][0]["consumers"], "the token, the session and the audio stay")
    control(refuse=0, announced=0)
    control(announced=1)
    check(lab.running(10), "it is announced again when it is allowed")
    time.sleep(2)
    lab.check_picture("picture", 12)


def test_sync():
    print("- lip sync")
    synced("both with the same delay, over the 32-bit wrap of the RTP time", 15)
    control(video_delay=150)
    s = synced("the picture 150 ms later: the sound waits", 15)
    check(120 < s["audio_delay_ms"] < 220 and not s["limited"], "by this much", s["audio_delay_ms"])
    control(video_delay=0, audio_delay=150)
    s = synced("the sound 150 ms later: the picture waits", 15)
    check(50 < s["video_delay_ms"] < 200, "by this much", s["video_delay_ms"])
    control(audio_delay=0, video_delay=650)
    wait(lambda: video()["sync"]["limited"] and video()["sync"]["audio_delay_ms"] > 395, 60)
    time.sleep(3)
    m = measure(5)
    s = video()["sync"]
    check(s["limited"] and 390 < s["audio_delay_ms"] < 430 and -350 < s["error_ms"] < -200, "650 ms later: the sound waits 400 ms and no more", (s, m["video_ms"], m["audio_ms"]))
    control(video_delay=0)
    synced("back again", 15, 60)


def switch(on):
    """IS-05 master_enable of the feed video return."""
    sender = next(r["id"] for r in http(f"http://{BRIDGE_IP}:8210/api/v1/nmos")[1]["resources"] if r["what"] == "feed video return")
    return http(f"http://{BRIDGE_IP}:3310/x-nmos/connection/v1.2/single/senders/{sender}/staged", "PATCH", {"master_enable": on, "activation": {"mode": "activate_immediate"}})[0]


def sound_delay():
    """How long after the full second the beep comes out of the return audio (median of 5)."""
    nmos = http(f"http://{BRIDGE_IP}:8210/api/v1/nmos")[1]
    flow = next(r["id"] for r in nmos["resources"] if r["what"] == "return audio flow")
    return json.loads(lab.tool("measure", f"/Volumes/mxl/{nmos['domain_id']}", flow, "5"))["median_delay_ms"]


def test_off():
    print("- the sender is switched off while the sound waits for the picture")
    control(video_delay=300)
    check(wait(lambda: video()["sync"]["audio_delay_ms"] > 250, 30), "the sound waits", video()["sync"])
    time.sleep(3)
    before = sound_delay()
    switch(False)
    ended = wait(lambda: video()["state"] == "off", 3)
    time.sleep(8)
    s, after = video(), sound_delay()
    check(after < before - 200 and s["sync"]["audio_delay_ms"] == 0, "switched off: the sound does not wait any more", {"before": before, "after": after, "status": s["sync"]})
    check(ended and s["reason"], "the state says it", (s["state"], s["reason"]))
    packets = s["packets"], s["pictures"]
    time.sleep(2)
    s = video()
    check((s["packets"], s["pictures"]) == packets, "nothing is received or decoded", packets)
    switch(True)
    check(lab.running(3), "on again: the picture comes back")
    control(video_delay=0)


def test_fast():
    print("- 50 pictures per second that wait 400 ms for the sound")
    time.sleep(4) # the recording must not have the black pictures in it that a feed starts with
    control(audio_delay=550, fast=50)
    time.sleep(15)
    before = video()
    m = measure(10)
    s = video()
    check(s["fps"] > 45, "50 pictures per second come", s["fps"])
    check(s["state"] == "running" and m["black"] == 0 and m["changed"] > 0 and s["sync"]["video_delay_ms"] > 390, "they are shown", (s["state"], s["sync"], {"black": m["black"], "changed": m["changed"]}))
    check(s["pictures_late"] - before["pictures_late"] <= 5, "in time", s["pictures_late"] - before["pictures_late"])
    control(fast=0)
    time.sleep(2)
    control(fast=120)
    time.sleep(10)
    m = measure(5)
    check(video()["fps"] > 100 and m["black"] == 0, "120 per second: more than can wait, and still shown", (video()["fps"], {"black": m["black"], "changed": m["changed"]}))
    control(audio_delay=0, fast=0)
    lab.running(5)


def test_gaps():
    print("- many lost packets that never come again")
    control(fast=50)
    time.sleep(3)
    before = video()
    control(loss=20, rtx=0)
    time.sleep(10)
    control(loss=0)
    # Every gap has been seen by now: the last one is given up one wait later.
    end = last = time.monotonic()
    lost = video()["packets_lost"]
    while time.monotonic() < end + 15:
        now = video()["packets_lost"]
        if now != lost:
            lost, last = now, time.monotonic()
        time.sleep(0.02)
    s = video()
    check(last - end < 0.4, "the waits do not add up", {"last packet given up after s": round(last - end, 2), "lost": lost - before["packets_lost"], "packets": s["packets"] - before["packets"]})
    control(rtx=1, fast=0)
    check(lab.running(5), "the picture comes back")


def test_slow():
    print("- more pictures than the decoder can take")
    memory = lambda: next(float(line.split()[-1]) / 1e6 for line in http(f"http://{BRIDGE_IP}:8210/metrics")[1].splitlines()
                          if line.startswith("mxl_talktome_bridge_process_resident_memory_bytes "))
    source("busy")
    time.sleep(8)
    lab.running(5)
    control(fast=int(os.environ.get("FLOOD", "1500")))
    time.sleep(10) # the pictures that wait for their grain have their memory by now
    before, start = video(), memory()
    time.sleep(30)
    s, end = video(), memory()
    used = {k: s.get(k, 0) - before.get(k, 0) for k in ("pictures", "pictures_skipped", "overflows", "frames_dropped", "grains_picture", "grains_black", "packets")}
    if used["overflows"] == 0:
        print("     this computer decodes them all: the limit of the queue is only in the unit test", used)
    check(end - start < 40, "the memory does not grow", f"{start:.0f} -> {end:.0f} MB")
    check(used["grains_black"] < 100 and used["pictures"] > 60, "pictures are still shown", used)
    check(status()["media_ticks_late"] <= 1, "the audio tick is not held up", status()["media_ticks_late"])
    control(fast=0)
    check(wait(lambda: video()["state"] == "running" and video()["delay_ms"] < 100, 40), "back to normal", video()["delay_ms"])
    source()
    time.sleep(5)


def test_faults():
    print("- foreign packets, garbage and loss")
    control(probes=1, loss=3)
    time.sleep(1)
    before = video()
    m = measure(15)
    s = video()
    lost = s["packets_lost"] - before["packets_lost"]
    check(m["missing"] == 0 and m["black"] == 0 and s["pictures"] - before["pictures"] > 360 and s["packets_retransmitted"] > before["packets_retransmitted"], "the picture goes on",
          {"pictures": s["pictures"] - before["pictures"], "sent again": s["packets_retransmitted"] - before["packets_retransmitted"], "lost": lost, "malformed": s["packets_malformed"]})
    control(probes=0, loss=0, damage=10)
    before = video()
    m = measure(20)
    s = video()
    errors = s["decoder_errors"] + s["packets_malformed"] - before["decoder_errors"] - before["packets_malformed"]
    check(m["missing"] == 0 and errors > 0 and s["keyframe_requests"] > before["keyframe_requests"], "damaged packets: the flow goes on",
          {"refused": errors, "pictures": s["pictures"] - before["pictures"], "key frames asked for": s["keyframe_requests"] - before["keyframe_requests"], "black": m["black"]})
    control(damage=0)
    time.sleep(3)
    lab.check_picture("after it", 12)


def test_turned():
    print("- turned pictures")
    control(rotation=90)
    check(wait(lambda: video()["rotation"] == 90, 5), "90 degrees")
    time.sleep(1)
    p = lab.Picture()
    # A quarter clockwise: the place (x, y) of the picture goes to (1 − y, x) of an upright one, 9 to 16.
    half = 0.5 * 9 / 16 * 9 / 16
    turned = lambda x, y: p.at(0.5 - half + (1 - y) * 2 * half, x)
    seen = [turned((i + 0.5) / 8, 0.25) for i in range(8)]
    worst = max(abs(a - b) for got, want in zip(seen, lab.BARS) for a, b in zip(got, want))
    check(worst <= 12 and turned(0.05, 0.95)[1] > 230 and turned(0.8, 0.75)[1] > 230 and max(p.at(0.2, 0.2)) < 5, "upright, black at the sides", (worst, turned(0.05, 0.95)))
    control(rotation=180)
    wait(lambda: video()["rotation"] == 180, 5)
    time.sleep(1)
    p = lab.Picture()
    seen = [p.at(1 - (i + 0.5) / 8, 0.75) for i in range(8)]
    check(max(abs(a - b) for got, want in zip(seen, lab.BARS) for a, b in zip(got, want)) <= 12, "180 degrees", seen)
    control(rotation=0)


def test_hang():
    print("- the write thread hangs")
    nmos = http(f"http://{BRIDGE_IP}:8210/api/v1/nmos")[1]
    switch(False)
    time.sleep(1)
    # A file that it reads before it makes the flow is a FIFO that nobody writes.
    docker("exec", BRIDGE, "sh", "-c", f"cd /Volumes/mxl/{nmos['domain_id']} && mv domain_def.json saved && mkfifo domain_def.json")
    switch(True)
    livez = lambda: http(f"http://{BRIDGE_IP}:8210/livez", seconds=3)
    check(wait(lambda: livez()[0] == 503, 20) and "feed video return writer of channel 1" in livez()[1], "/livez names it", livez())
    before = status()["channels"][0]["return_blocks"]
    time.sleep(1)
    check(status()["channels"][0]["return_blocks"] - before > 80, "the audio goes on")
    check(http(f"http://{BRIDGE_IP}:8210/readyz")[0] == 503, "/readyz: the flow is missing")
    began = time.monotonic()
    docker("stop", "-t", "20", BRIDGE)
    code = docker("inspect", "-f", "{{.State.ExitCode}}", BRIDGE)
    log = subprocess.run(["docker", "logs", BRIDGE], capture_output=True, text=True).stderr
    check(code == "143" and time.monotonic() - began < 12 and "feed_video_return_hangs" in log, "SIGTERM still ends it", (code, round(time.monotonic() - began, 1)))


def main():
    setup()
    for name in sys.argv[2:] or ["server", "sync", "off", "fast", "gaps", "slow", "faults", "turned", "hang"]:
        globals()["test_" + name]()


if __name__ == "__main__":
    docker("rm", "-f", "-v", BRIDGE, SENDER, TTM, check=False)
    docker("network", "rm", lab.NET, check=False)
    try:
        main()
    finally:
        if lab.failed or sys.exc_info()[0]:
            print(subprocess.run(["docker", "logs", "--tail", "30", BRIDGE], capture_output=True, text=True).stderr)
        lab.cleanup()
    print(f"{len(lab.failed)} failed" if lab.failed else "PASS")
    sys.exit(1 if lab.failed else 0)
