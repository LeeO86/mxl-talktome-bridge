#!/usr/bin/env bash
# The talk audio and feed video readers when their source flows pause, go away or are replaced
# (same flow id each time). Audio and picture must be back within 3 s, without any IS-05 call; while
# the source is away the talk path is silent and the feed shows the slate, not the last picture.
#   tests/integration/reopen.sh <bridge image>
set -euo pipefail
IMAGE=${1:?bridge image}
cd "$(dirname "$0")"
. ./lib.sh
BRIDGE=$PREFIX-ro-bridge
TTM=$PREFIX-ro-talktome
cleanup() {
  local code=$?
  [ "$code" -eq 0 ] || docker logs "$BRIDGE" 2>&1 | tail -40 || true
  if [ "${KEEP:-0}" != 1 ]; then
    docker rm -f "$BRIDGE" "$TTM" >/dev/null 2>&1 || true
    docker network rm "$NET" >/dev/null 2>&1 || true
  fi
}
trap cleanup EXIT
docker network create --subnet "$SUBNET" "$NET" >/dev/null 2>&1 || true
start_talktome "$TTM"
admin_login
docker run -d --name "$BRIDGE" --network "$NET" --user 1000:1000 ${BRIDGE_DOCKER_ARGS:-} \
  --tmpfs /Volumes/mxl:size=1g,uid=1000,gid=1000 --tmpfs /config:uid=1000,gid=1000 \
  -p "127.0.0.1:$WEB_HOST:8210" -p "127.0.0.1:$NMOS_HOST:3310" \
  -e NMOS_HOST_ADDRESS=10.0.0.5 -e CHANNELS=1 -e VIDEO_ENCODER=cpu \
  -e TALKTOME_URL="http://$TTM_IP:8443" -e TALKTOME_API_KEY="$API_KEY" "$IMAGE" >/dev/null
status() { $CURL -s -m 2 "http://127.0.0.1:$WEB_HOST/api/v1/status"; }
for _ in $(seq 40); do
  status | json 'd["announced"]' 2>/dev/null | grep -q True && break
  sleep 0.5
done
BRIDGE_ID=$(status | json 'd["bridge_id"]')
VSRC=$(status | json 'd["channels"][0]["video_source_id"]')

# One user port (always on) and one feed port, both on channel 1.
CREW=$(ttm POST /conferences '{"name":"crew"}' | json 'd["id"]')
ALPHA=$(ttm POST /users '{"name":"alpha","password":"alpha-pw-1"}' | json 'd["id"]')
ttm POST "/conferences/$CREW/users/$ALPHA" >/dev/null
ttm POST "/users/$ALPHA/targets" "{\"targetType\":\"conference\",\"targetId\":$CREW}" >/dev/null
ttm PUT "/users/$ALPHA/bridge-endpoint" "{\"enabled\":true,\"bridgeDevice\":\"$BRIDGE_ID\",\"inputDevice\":\"mxl:1:in\",\"inputLeftChannel\":1,\"inputRightChannel\":2,\"outputDevice\":\"mxl:1:out\",\"outputLeftChannel\":1,\"outputRightChannel\":2,\"triggerMode\":\"always-on\",\"triggerTargets\":[{\"type\":\"conference\",\"id\":$CREW}],\"triggerThresholdDb\":-45}" >/dev/null
FEED=$(ttm POST /feeds '{"name":"pgm","password":"pgm-feed-pw-1"}' | json 'd["id"]')
ttm PUT "/admin/feeds/$FEED/feed-video" '{"allowFeedVideo":true}' >/dev/null
ttm PUT "/feeds/$FEED/bridge-endpoint" "{\"enabled\":true,\"bridgeDevice\":\"$BRIDGE_ID\",\"inputDevice\":\"mxl:1:in\",\"inputLeftChannel\":1,\"inputRightChannel\":2,\"videoSource\":\"$VSRC\"}" >/dev/null
for _ in $(seq 40); do
  [ "$(status | json 'len(d["ports"]) == 2 and all(p["state"] == "ready" for p in d["ports"])')" = True ] && break
  sleep 0.5
done

python3 -I reopen_cases.py "$BRIDGE" "$CURL" "http://127.0.0.1:$WEB_HOST" "http://127.0.0.1:$NMOS_HOST"
log "PASS"
