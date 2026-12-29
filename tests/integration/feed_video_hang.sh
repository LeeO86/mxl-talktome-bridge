#!/usr/bin/env bash
# A feed video thread that hangs: /livez is 503 with its name and stays 503 when TalkToMe switches the
# feed video off. The thread is held as in liveness.sh: options.json of its input domain is a FIFO.
#   tests/integration/feed_video_hang.sh <bridge image>
set -euo pipefail
IMAGE=${1:?bridge image}
cd "$(dirname "$0")"
. ./lib.sh
TTM=$PREFIX-fh-talktome
BRIDGE=$PREFIX-fh-bridge
ID=10101010-0000-4000-8000-000000000001
FLOW=aaaaaaaa-0000-4000-8000-000000000001
cleanup() {
  docker rm -f "$BRIDGE" "$TTM" >/dev/null 2>&1 || true
  docker network rm "$NET" >/dev/null 2>&1 || true
}
trap cleanup EXIT
docker network create --subnet "$SUBNET" "$NET" >/dev/null 2>&1 || true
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

docker run -d --name "$BRIDGE" --network "$NET" --user 1000:1000 --tmpfs /Volumes/mxl:size=256m,uid=1000,gid=1000 --tmpfs /config:uid=1000,gid=1000 \
  -p "127.0.0.1:$WEB_HOST:8210" -p "127.0.0.1:$NMOS_HOST:3310" -e NMOS_HOST_ADDRESS=192.0.2.5 -e NMOS_DNS_SD=false -e CHANNELS=1 -e VIDEO_ENCODER=cpu \
  -e TALKTOME_URL="http://$TTM_IP:8443" -e TALKTOME_API_KEY="$API_KEY" "$IMAGE" >/dev/null
until_is 30 True status 'd["announced"]'
FEED=$(ttm POST /feeds '{"name":"pgm","password":"pgm-feed-pw-1"}' | json 'd["id"]')
ttm PUT "/admin/feeds/$FEED/feed-video" '{"allowFeedVideo":true}' >/dev/null
ttm PUT "/feeds/$FEED/bridge-endpoint" "{\"enabled\":true,\"bridgeDevice\":\"$(status 'd["bridge_id"]')\",\"inputDevice\":\"mxl:1:in\",\"inputLeftChannel\":1,\"inputRightChannel\":2,\"videoSource\":\"$(status 'd["channels"][0]["video_source_id"]')\"}" >/dev/null
until_is 40 True status 'any(p.get("video", {}).get("slate_frames", 0) > 0 for p in d["ports"])'

# The flow is there before the domain can be found.
docker exec "$BRIDGE" bash -c "D=/Volumes/mxl/$ID; mkdir \$D; ttb-flow-tool write \$D $FLOW 600 & sleep 1; kill -9 \$!
  cd /Volumes/mxl/$ID; mv options.json saved.json; mkfifo options.json; echo '{\"id\":\"$ID\",\"label\":\"\",\"description\":\"\",\"tags\":{}}' >domain_def.json" >/dev/null 2>&1
RX=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/nmos" | json 'next(r["id"] for r in d["resources"] if r["what"] == "feed video")')
$CURL -s -o /dev/null -X PATCH -H 'Content-Type: application/json' "http://127.0.0.1:$NMOS_HOST/x-nmos/connection/v1.2/single/receivers/$RX/staged" \
  -d "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"},\"transport_params\":[{\"mxl_domain_id\":\"$ID\",\"mxl_flow_id\":\"$FLOW\"}]}"
until_is 20 503 code /livez
$CURL -s "http://127.0.0.1:$WEB_HOST/livez" | grep -q 'feed video of feed-' || fail "/livez does not name the thread"
log "ok: 503 with the thread's name"

ttm PUT "/admin/feeds/$FEED/feed-video" '{"allowFeedVideo":false}' >/dev/null
for _ in $(seq 8); do
  sleep 1
  [ "$(code /livez)" = 503 ] || fail "feed video switched off in TalkToMe: /livez is $(code /livez), the thread still hangs"
done
log "PASS: 503 also after the feed video was switched off"
