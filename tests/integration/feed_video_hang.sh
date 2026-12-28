#!/usr/bin/env bash
# A feed video thread that hangs: /livez is 503 with its name and stays 503 when TalkToMe switches the
# feed video off. The status and the metrics go on, and SIGTERM still takes the node off the registry.
# The threads are held for real: files of an MXL domain are FIFOs that nobody writes.
#   tests/integration/feed_video_hang.sh <bridge image>
set -euo pipefail
IMAGE=${1:?bridge image}
cd "$(dirname "$0")"
. ./lib.sh
TTM=$PREFIX-fh-talktome
BRIDGE=$PREFIX-fh-bridge
REG=$PREFIX-fh-registry
REG_IP=172.30.77.20
QUERY_HOST=${QUERY_HOST:-13211}
PY_IMAGE=${PY_IMAGE:-python:3.12-slim}
ID=10101010-0000-4000-8000-000000000001
FLOW=aaaaaaaa-0000-4000-8000-000000000001
cleanup() {
  docker rm -f "$BRIDGE" "$TTM" "$REG" >/dev/null 2>&1 || true
  docker network rm "$NET" >/dev/null 2>&1 || true
}
trap cleanup EXIT
docker network create --subnet "$SUBNET" "$NET" >/dev/null 2>&1 || true
docker run -d --name "$REG" --network "$NET" --ip "$REG_IP" --user 1000:1000 -p "127.0.0.1:$QUERY_HOST:3211" \
  -v "$PWD/fake_registry.py:/fake_registry.py:ro" "$PY_IMAGE" python3 -I /fake_registry.py 3210 3211 >/dev/null
start_talktome "$TTM"
admin_login
code() { $CURL -s -m 3 -o /dev/null -w '%{http_code}' "http://127.0.0.1:$WEB_HOST$1" || true; }
status() { $CURL -s -m 3 "http://127.0.0.1:$WEB_HOST/api/v1/status" | json "$1" 2>/dev/null || true; }
until_is() { # until_is SECONDS VALUE COMMAND...
  local n=$(($1 * 2)) want=$2 got=""
  shift 2
  for _ in $(seq "$n"); do
    got=$("$@")
    [ "$got" = "$want" ] && return 0
    sleep 0.5
  done
  docker logs "$BRIDGE" 2>&1 | tail -15
  fail "$*: got '$got', expected '$want'"
}

start_bridge() {
  docker run -d --name "$BRIDGE" --network "$NET" --user 1000:1000 --tmpfs /Volumes/mxl:size=256m,uid=1000,gid=1000 --tmpfs /config:uid=1000,gid=1000 \
    -p "127.0.0.1:$WEB_HOST:8210" -p "127.0.0.1:$NMOS_HOST:3310" -e NMOS_HOST_ADDRESS=192.0.2.5 -e NMOS_DNS_SD=false -e NMOS_REGISTRY_ADDRESS="$REG_IP" -e NMOS_REGISTRY_PORT=3210 -e CHANNELS=1 -e VIDEO_ENCODER=cpu \
    -e TALKTOME_URL="http://$TTM_IP:8443" -e TALKTOME_API_KEY="$API_KEY" "$IMAGE" >/dev/null
  until_is 30 True status 'd["announced"]'
  ttm PUT "/feeds/$FEED/bridge-endpoint" "{\"enabled\":true,\"bridgeDevice\":\"$(status 'd["bridge_id"]')\",\"inputDevice\":\"mxl:1:in\",\"inputLeftChannel\":1,\"inputRightChannel\":2,\"videoSource\":\"$(status 'd["channels"][0]["video_source_id"]')\"}" >/dev/null
  until_is 40 True status 'any(p.get("video", {}).get("slate_frames", 0) > 0 for p in d["ports"])'
  NODE=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/nmos" | json 'd["node_id"]')
  until_is 20 200 registered
}
registered() { $CURL -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$QUERY_HOST/x-nmos/query/v1.3/nodes/$NODE"; }
connect() { # connect WHAT: the receiver of channel 1 gets the test flow
  local rx
  rx=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/nmos" | json "next(r['id'] for r in d['resources'] if r['what'] == '$1')")
  $CURL -s -o /dev/null -X PATCH -H 'Content-Type: application/json' "http://127.0.0.1:$NMOS_HOST/x-nmos/connection/v1.2/single/receivers/$rx/staged" \
    -d "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"},\"transport_params\":[{\"mxl_domain_id\":\"$ID\",\"mxl_flow_id\":\"$FLOW\"}]}"
}
stopped() { # SIGTERM ends the bridge in time and takes the node off the registry
  docker stop -t 20 "$BRIDGE" >/dev/null
  local rc
  rc=$(docker inspect -f '{{.State.ExitCode}}' "$BRIDGE")
  [ "$rc" = 143 ] || fail "exit code $rc, expected 143"
  docker logs "$BRIDGE" 2>&1 | grep -q '"event":"nmos_deregister","status":"204"' || fail "no NMOS DELETE"
  [ "$(registered)" = 404 ] || fail "the node is still registered after SIGTERM"
}

FEED=$(ttm POST /feeds '{"name":"pgm","password":"pgm-feed-pw-1"}' | json 'd["id"]')
ttm PUT "/admin/feeds/$FEED/feed-video" '{"allowFeedVideo":true}' >/dev/null
start_bridge
# The flow is there before the domain can be found.
docker exec "$BRIDGE" bash -c "D=/Volumes/mxl/$ID; mkdir \$D; ttb-flow-tool write \$D $FLOW 600 & sleep 1; kill -9 \$!
  cd /Volumes/mxl/$ID; mv options.json saved.json; mkfifo options.json; echo '{\"id\":\"$ID\",\"label\":\"\",\"description\":\"\",\"tags\":{}}' >domain_def.json" >/dev/null 2>&1
connect "feed video"
until_is 20 503 code /livez
$CURL -s "http://127.0.0.1:$WEB_HOST/livez" | grep -q 'feed video of feed-' || fail "/livez does not name the thread"
log "ok: 503 with the thread's name"

ttm PUT "/admin/feeds/$FEED/feed-video" '{"allowFeedVideo":false}' >/dev/null
for _ in $(seq 8); do
  sleep 1
  [ "$(code /livez)" = 503 ] || fail "feed video switched off in TalkToMe: /livez is $(code /livez), the thread still hangs"
  [ "$(code /api/v1/status) $(code /metrics)" = "200 200" ] || fail "the status or the metrics do not answer"
done
stopped
log "ok: 503 also after the feed video was switched off, status and metrics answer, a clean end"

ttm PUT "/admin/feeds/$FEED/feed-video" '{"allowFeedVideo":true}' >/dev/null
docker rm "$BRIDGE" >/dev/null
start_bridge
docker exec "$BRIDGE" bash -c "mkdir /Volumes/mxl/other; mkfifo /Volumes/mxl/other/domain_def.json"
connect "feed video"
connect "talk audio"
sleep 3
stopped
log "PASS: SIGTERM while the feed video and the look-up for the audio hang"
