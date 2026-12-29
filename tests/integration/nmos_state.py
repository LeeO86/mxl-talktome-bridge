#!/usr/bin/env python3
"""Readiness and NMOS state: /readyz without TalkToMe, before and after the registry, registry lost
and back empty; IS-04 and IS-05 agree, a return sender switched off and on (master_enable), label
changes, and the same state after a kill.

  tests/integration/nmos_state.py <bridge image>

Needs docker only (a fake registry, no TalkToMe). Environment as in lib.sh: CURL, PREFIX, SUBNET (a
/24), WEB_HOST, NMOS_HOST, QUERY_HOST, PY_IMAGE.
"""
import json
import os
import re
import subprocess
import sys
import time

IMAGE = sys.argv[1]
ENV = os.environ.get
CURL, PREFIX = ENV("CURL", "curl"), ENV("PREFIX", "ttb")
NET, REG, BRIDGE, VOL, MXL, KEEP = (f"{PREFIX}-ns-{n}" for n in ("net", "registry", "bridge", "config", "mxl", "keep"))
SUBNET = ENV("SUBNET", "172.30.77.0/24")
REG_IP, TTM_IP = (SUBNET.replace("0/24", n) for n in ("20", "10"))
WEB, NMOS, QUERY = (f"http://127.0.0.1:{ENV(k, d)}" for k, d in (("WEB_HOST", "18210"), ("NMOS_HOST", "13310"), ("QUERY_HOST", "13211")))
DOMAIN = "10101010-0000-4000-8000-000000000010"
FLOW = "aaaaaaaa-0000-4000-8000-000000000001"
SENDER = "cccccccc-0000-4000-8000-000000000001"
failed = []


def docker(*args, check=True):
    return subprocess.run(["docker", *args], check=check, capture_output=True, text=True).stdout.strip()


def http(url, method="GET", body=None):
    """Status code (0 = no answer) and the JSON body (or text)."""
    args = [CURL, "-s", "-m", "4", "-X", method, "-w", "\n%{http_code}"]
    if body is not None:
        args += ["-H", "Content-Type: application/json", "-d", json.dumps(body)]
    text, _, code = subprocess.run([*args, url], capture_output=True, text=True).stdout.rpartition("\n")
    try:
        return int(code), json.loads(text)
    except ValueError:
        return int(code or 0), text


def wait(test, seconds):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if test():
            return True
        time.sleep(0.2)
    return False


def check(ok, what, seen=""):
    print(f"{'ok  ' if ok else 'FAIL'} {what}{'' if ok else f': {seen}'}", flush=True)
    if not ok:
        failed.append(what)


def node(kind, rid):
    return http(f"{NMOS}/x-nmos/node/v1.3/{kind}/{rid}")[1]


def connection(kind, rid, endpoint, body=None):
    return http(f"{NMOS}/x-nmos/connection/v1.2/single/{kind}/{rid}/{endpoint}", "PATCH" if body else "GET", body)


def metric(name):
    lines = http(WEB + "/metrics")[1].splitlines()
    return next((line.split()[-1] for line in lines if line.startswith("mxl_talktome_bridge_" + name + " ")), None)


def cleanup():
    docker("rm", "-f", BRIDGE, REG, KEEP, check=False)
    docker("volume", "rm", VOL, MXL, check=False)
    docker("network", "rm", NET, check=False)


def start_registry():
    here = os.path.dirname(os.path.abspath(__file__))
    docker("rm", "-f", REG, check=False)
    docker("run", "-d", "--name", REG, "--network", NET, "--ip", REG_IP, "--user", "1000:1000", "-p", f"127.0.0.1:{QUERY.rsplit(':', 1)[1]}:3211",
           "-v", f"{here}/fake_registry.py:/fake_registry.py:ro", ENV("PY_IMAGE", "python:3.12-slim"), "python3", "-I", "/fake_registry.py", "3210", "3211")


def main():
    docker("network", "create", "--subnet", SUBNET, NET)
    docker("volume", "create", VOL)
    # The MXL root stays when the bridge is killed: a second container holds the tmpfs volume.
    docker("volume", "create", "--driver", "local", "--opt", "type=tmpfs", "--opt", "device=tmpfs", "--opt", "o=size=256m,uid=1000,gid=1000", MXL)
    docker("run", "-d", "--name", KEEP, "--network", "none", "--user", "1000:1000", "-v", f"{MXL}:/mxl", "--entrypoint", "/bin/sleep", IMAGE, "infinity")
    # Nobody listens on TALKTOME_URL. The volume takes the owner of the image's /config.
    docker("run", "-d", "--name", BRIDGE, "--network", NET, "--user", "1000:1000", "--cap-drop", "ALL", "--security-opt", "no-new-privileges", "--read-only",
           "-v", f"{MXL}:/Volumes/mxl", "-v", f"{VOL}:/config",
           "-p", f"127.0.0.1:{WEB.rsplit(':', 1)[1]}:8210", "-p", f"127.0.0.1:{NMOS.rsplit(':', 1)[1]}:3310",
           "-e", "NMOS_HOST_ADDRESS=192.0.2.5", "-e", "NMOS_SEED=state-test", "-e", 'NMOS_TAGS={"urn:x-example:production":["demo"]}', "-e", "CHANNELS=2",
           "-e", f"NMOS_REGISTRY_ADDRESS={REG_IP}", "-e", "NMOS_REGISTRY_PORT=3210", "-e", f"TALKTOME_URL=http://{TTM_IP}:8443", "-e", "TALKTOME_API_KEY=x", IMAGE)

    print("- readiness")
    wait(lambda: http(WEB + "/livez")[0] == 200, 10)
    code, body = http(WEB + "/readyz")
    check(code == 503 and body.get("nmos_registered") is False and "NMOS" in str(body.get("reason")), "503 with the reason before the first registration", (code, body))
    start_registry()
    check(wait(lambda: http(WEB + "/readyz")[0] == 200, 20), "200 after the registration, without TalkToMe", http(WEB + "/readyz"))
    body = http(WEB + "/readyz")[1]
    check(body.get("nmos_registered") is True and body.get("announced") is False, "the body shows the registry and TalkToMe", body)
    check(metric("nmos_registered") == "1" and metric("talktome_reachable") == "0", "the metrics show both", (metric("nmos_registered"), metric("talktome_reachable")))

    info = http(WEB + "/api/v1/nmos")[1]
    ids = {(r["what"], r["channel"]): r["id"] for r in info["resources"]}
    audio, video, sender = ids["talk audio", 1], ids["feed video", 1], ids["return audio", 1]

    print("- IS-04 and IS-05")
    for what, item in (("node", http(NMOS + "/x-nmos/node/v1.3/self")[1]), ("device", node("devices", info["device_id"]))):
        check(item["tags"].get("urn:x-example:production") == ["demo"], f"NMOS_TAGS on the {what}", item["tags"])
    domain_label = json.loads(docker("exec", BRIDGE, "cat", f"/Volumes/mxl/{info['domain_id']}/domain_def.json"))["label"]
    check(domain_label == "mxl-talktome-bridge", "label of the own MXL domain", domain_label)

    def data_file(n):
        return f"/Volumes/mxl/{info['domain_id']}/{ids['return audio flow', n]}.mxl-flow/data"

    def senders(when, off=()):
        """IS-05, IS-04, the disk, the status and the metric say the same about every return sender. None has a signal."""
        def wrong():
            found = []
            for n in (1, 2):
                rid, flow = ids["return audio", n], ids["return audio flow", n]
                active, staged = (connection("senders", rid, e)[1] for e in ("active", "staged"))
                channel = http(WEB + "/api/v1/status")[1]["channels"][n - 1]
                on = {"active": active["master_enable"], "staged": staged["master_enable"], "IS-04": node("senders", rid)["subscription"]["active"],
                      "disk": subprocess.run(["docker", "exec", BRIDGE, "test", "-e", data_file(n)]).returncode == 0,
                      "status": channel.get("return_enabled"), "metric": metric(f'sender_enabled{{channel="{n}",sender="return"}}') == "1"}
                leg = {"mxl_domain_id": info["domain_id"], "mxl_flow_id": flow}
                if set(on.values()) != {n not in off} or active["transport_params"] != [leg] or node("flows", flow).get("id") != flow:
                    found.append((n, on, active["transport_params"]))
            return found
        wait(lambda: not wrong(), 2)
        check(not wrong(), f"return senders agree {when}", wrong())
        check(http(WEB + "/readyz")[0] == 200, f"ready {when}", http(WEB + "/readyz"))

    def switch(n, on, **more):
        return connection("senders", ids["return audio", n], "staged", {"master_enable": on, "activation": {"mode": "activate_immediate"}, **more})[0]

    def tool(*args):
        return subprocess.Popen(["docker", "exec", BRIDGE, "ttb-flow-tool", *args], stdout=subprocess.PIPE, text=True)

    def events(name):
        log = subprocess.run(["docker", "logs", BRIDGE], capture_output=True, text=True).stderr
        return [line for line in log.splitlines() if f'"event":"{name}"' in line and '"client"' in line]

    senders("at the start")
    for value in (None, "auto"):
        switch(1, True, transport_params=[{"mxl_domain_id": value, "mxl_flow_id": value}])
        senders(f"after a PATCH with {json.dumps(value)}")

    print("- a return sender off and on")
    domain = f"/Volumes/mxl/{info['domain_id']}"
    readers = [tool("measure", domain, ids["return audio flow", 1], "3") for _ in range(2)]
    other = tool("lag", domain, ids["return audio flow", 2], "6")
    time.sleep(1)
    check(switch(1, False) == 200, "PATCH master_enable false")
    senders("with 1 off", off=[1])
    line = events("sender_disabled")
    check(len(line) == 1 and sender in line[0] and re.search(r'"client":"\d+\.\d+\.\d+\.\d+"', line[0]), "the log names the sender and the client", line)
    check(switch(1, False) == 200, "the same PATCH again")
    senders("with 1 off twice", off=[1])
    switch(1, False, transport_params=[{"mxl_domain_id": None, "mxl_flow_id": None}])
    senders("with 1 off and null ids", off=[1])
    check(len(events("sender_disabled")) == 1, "logged once")
    check([r.wait() for r in readers] == [0, 0], "two readers had the flow open")
    def blocks():
        return http(WEB + "/api/v1/status")[1]["channels"][0].get("return_blocks", 0)

    before = blocks()
    time.sleep(0.5)
    check(blocks() == before, "nothing is written while it is off", (before, blocks()))
    begin = time.monotonic()
    switch(1, True)
    on = wait(lambda: blocks() > before, 3)
    check(on and time.monotonic() - begin < 1, "the first block within 1 s", time.monotonic() - begin)
    senders("with 1 on again")
    lag = json.loads(tool("lag", domain, ids["return audio flow", 1], "1").communicate()[0])
    check(lag.get("max_lag_ms", 1000) < 100, "the same flow is written", lag)
    lag = json.loads(other.communicate()[0])
    check(lag["max_lag_ms"] < 40, "the other return had no gap", lag)
    check(len(events("sender_enabled")) == 1, "the log has it", events("sender_enabled"))
    for on in (False, True, False):
        switch(2, on)
    senders("after off, on, off at once", off=[2])

    params = {"mxl_domain_id": DOMAIN, "mxl_flow_id": FLOW}
    connection("receivers", audio, "staged", {"master_enable": True, "sender_id": SENDER, "activation": {"mode": "activate_immediate"}, "transport_params": [params]})
    connection("receivers", video, "staged", {"master_enable": True, "activation": {"mode": "activate_immediate"}, "transport_params": [params]})

    def receivers(when):
        for what, rid, sid in (("with a sender id", audio, SENDER), ("without a sender id", video, None)):
            active = connection("receivers", rid, "active")[1]
            staged = connection("receivers", rid, "staged")[1]
            sub = node("receivers", rid)["subscription"]
            seen = (active["master_enable"], active["sender_id"], active["transport_params"][0], sub)
            check(seen == (True, sid, params, {"active": True, "sender_id": sid}), f"receiver {what} agrees {when}", seen)
            check(staged["transport_params"][0] == params, f"receiver {what}: staged {when}", staged["transport_params"][0])

    receivers("after a PATCH")

    http(WEB + "/api/v1/settings", "PUT", {"channels": [{"number": 1, "label": "IFB 1"}]})
    want = "IFB 1 to TalkToMe (audio)"
    check(wait(lambda: node("receivers", audio)["label"] == want, 2), "a new channel label reaches the node", node("receivers", audio)["label"])
    check(wait(lambda: http(f"{QUERY}/x-nmos/query/v1.3/receivers/{audio}")[1].get("label") == want, 3), "and the registry")
    check(node("receivers", audio)["tags"]["urn:x-nmos:tag:grouphint/v1.0"] == ["IFB 1:Talk"], "with its group hint", node("receivers", audio)["tags"])

    http(WEB + "/api/v1/settings", "PUT", {"channels": [{"number": 2, "label": "IFB 2"}]})
    wait(lambda: node("senders", ids["return audio", 2])["label"] == "IFB 2 TalkToMe return", 2)
    senders("after a new label while 2 is off", off=[2])
    exported = http(WEB + "/api/v1/config/export")[1]
    http(WEB + "/api/v1/config/import", "POST", exported)
    exported["settings"]["channels"][1]["return_enabled"] = True
    http(WEB + "/api/v1/config/import", "POST", exported)
    senders("after an import (it does not switch a sender)", off=[2])

    print("- channel names")
    def rename(first, second, path="/api/v1/settings", method="PUT", wrap=lambda s: s):
        return http(WEB + path, method, wrap({"channels": [{"number": 1, "label": first}, {"number": 2, "label": second}]}))

    def names():
        return [c["label"] for c in http(WEB + "/api/v1/settings")[1]["channels"]]

    check(rename("IFB 1", "IFB 2")[0] == 200, "two names")
    for code, body in (rename("IFB 1", "IFB 1"), rename("Channel 2", "")):
        check(code == 400 and "already has the name" in str(body), "a name that another channel has is refused", (code, body))
    check(names() == ["IFB 1", "IFB 2"], "and nothing changed", names())
    check(rename("IFB 2", "IFB 1")[0] == 200 and rename("IFB 1", "IFB 2")[0] == 200, "two names can be swapped")
    http(WEB + "/api/v1/settings", "PUT", {"channels": [{"number": 1, "label": "IFB 1b"}]})
    check(names() == ["IFB 1b", "IFB 2"], "a channel that is not in the request stays as it is", names())
    docker("exec", BRIDGE, "mkdir", "/config/bridge.json.tmp")
    code, body = rename("IFB 1", "IFB 2")
    check(code == 500 and names() == ["IFB 1b", "IFB 2"], "500 and no change when it cannot be saved", (code, body, names()))
    docker("exec", BRIDGE, "rmdir", "/config/bridge.json.tmp")

    def warned():
        log = subprocess.run(["docker", "logs", BRIDGE], capture_output=True, text=True).stderr
        return log.count('"channel_name_duplicate","channels":"1, 2: IFB 2"')

    code, body = rename("IFB 2", "IFB 2", "/api/v1/config/import", "POST", lambda s: {"settings": s})
    check(code == 200 and names() == ["IFB 2", "IFB 2"] and warned() == 1, "an import with a name twice is taken over with a warning", (code, body, warned()))

    print("- killed and started again, with the same name twice")
    # As if it was killed after 1 went off in the file and before the flow was removed.
    docker("exec", BRIDGE, "sed", "-i", '0,/"return_enabled": true/s//"return_enabled": false/', "/config/bridge.json")
    docker("kill", "-s", "KILL", BRIDGE)
    left = docker("exec", KEEP, "ls", f"/mxl/{info['domain_id']}")
    check(ids["return audio flow", 1] in left, "the killed bridge left the flow of 1", left)
    docker("start", BRIDGE)
    wait(lambda: http(WEB + "/readyz")[0] == 200, 20)
    again = {(r["what"], r["channel"]): r["id"] for r in http(WEB + "/api/v1/nmos")[1]["resources"]}
    check(again == ids, "all ids are the same")
    check(names() == ["IFB 2", "IFB 2"], "the same names twice still start", names())
    check(warned() == 2, "with a warning", warned())
    check(rename("IFB 2", "IFB 2")[0] == 200, "other settings can be changed")
    check(rename("IFB 1", "IFB 2")[0] == 200, "and one of the names")
    receivers("after a kill")
    senders("after a kill, both off", off=[1, 2])
    switch(1, True)
    switch(2, True)
    senders("on after the kill")
    flow_def = json.loads(docker("exec", BRIDGE, "cat", data_file(2).replace("/data", "/flow_def.json")))
    check(flow_def["label"] == "IFB 2 TalkToMe return", "with the new label", flow_def["label"])

    print("- registry lost and back")
    docker("rm", "-f", REG)
    check(wait(lambda: metric("nmos_registered") == "0", 10), "the metric shows the lost registry", metric("nmos_registered"))
    code, body = http(WEB + "/readyz")
    check(code == 200 and body.get("nmos_registered") is False, "/readyz stays 200 and shows it", (code, body))
    start_registry()
    check(wait(lambda: metric("nmos_registered") == "1", 30), "registered again in an empty registry", metric("nmos_registered"))


cleanup()
try:
    main()
finally:
    if failed or sys.exc_info()[0]:
        print(subprocess.run(["docker", "logs", "--tail", "20", BRIDGE], capture_output=True, text=True).stderr)
    cleanup()
print(f"{len(failed)} failed" if failed else "PASS")
sys.exit(1 if failed else 0)
