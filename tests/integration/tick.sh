#!/usr/bin/env bash
# The 10 ms audio tick does not wait for the look-up of flows: every channel is routed to a flow whose
# files lie dead in two domains with the same id, among 30 other domains, so the bridge looks for a
# live copy all the time. The return flow must stay in time.
#   tests/integration/tick.sh <bridge image> [channels] [seconds] [late blocks allowed]
set -euo pipefail
IMAGE=${1:?bridge image}
CHANNELS=${2:-16}
SECONDS_=${3:-20}
ALLOWED=${4:-0}
cd "$(dirname "$0")"
. ./lib.sh
BRIDGE=$PREFIX-tick-bridge
trap 'docker rm -f "$BRIDGE" >/dev/null 2>&1 || true' EXIT
ID=10101010-0000-4000-8000-000000000001
FLOW=aaaaaaaa-0000-4000-8000-000000000001
docker run -d --name "$BRIDGE" --user 1000:1000 --tmpfs /Volumes/mxl:size=512m,uid=1000,gid=1000 --tmpfs /config:uid=1000,gid=1000 \
  -p "127.0.0.1:$WEB_HOST:8210" -e NMOS_HOST_ADDRESS=10.0.0.5 -e CHANNELS="$CHANNELS" -e ID="$ID" -e FLOW="$FLOW" \
  --entrypoint /bin/bash "$IMAGE" -c '
    domain() { mkdir -p /Volumes/mxl/$1; echo "{\"id\":\"$2\",\"label\":\"\",\"description\":\"\",\"tags\":{}$3}" >/Volumes/mxl/$1/domain_def.json; }
    for i in $(seq 10 39); do domain other$i 20202020-0000-4000-8000-0000000000$i; done
    domain origin $ID; domain mirror $ID ",\"x-mxl-fabrics-agent\":{}"
    for d in origin mirror; do ttb-flow-tool write /Volumes/mxl/$d $FLOW 600 & sleep 1; kill -9 $!; done
    for n in $(seq $CHANNELS); do c="$c${c:+,}{\"number\":$n,\"audio_domain_id\":\"$ID\",\"audio_flow_id\":\"$FLOW\"}"; done
    echo "{\"channels\":[$c]}" >/config/bridge.json
    exec mxl-talktome-bridge' >/dev/null
status() { $CURL -s -m 2 "http://127.0.0.1:$WEB_HOST/api/v1/status" | json "$1" 2>/dev/null || true; }
for _ in $(seq 60); do [ "$(status 'sum(c["input_open"] for c in d["channels"])')" = "$CHANNELS" ] && break; sleep 0.5; done
[ "$(status 'sum(c["input_open"] for c in d["channels"])')" = "$CHANNELS" ] || { docker logs "$BRIDGE" 2>&1 | tail -20; fail "the inputs are not open"; }
sleep 3
DOMAIN=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/nmos" | json 'd["domain_id"]')
RESULT=$(docker exec "$BRIDGE" ttb-flow-tool lag "/Volumes/mxl/$DOMAIN" "$(status 'd["channels"][0]["return_flow_id"]')" "$SECONDS_")
log "$CHANNELS channels: $RESULT, ticks later than 40 ms: $(status 'd["media_ticks_late"]')"
[ "$(echo "$RESULT" | json "d['late_blocks'] <= $ALLOWED")" = True ] || fail "the look-up delays the audio"
log "PASS"
