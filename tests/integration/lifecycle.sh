#!/usr/bin/env bash
# Platform lifecycle (SPECIFICATION.md §9 test 8, §11.4): start -> ready (announced, registered) ->
# SIGTERM -> exit 143, node deregistered, own MXL domain removed, nothing left behind.
#   tests/integration/lifecycle.sh <bridge image>
set -euo pipefail
IMAGE=${1:?bridge image}
cd "$(dirname "$0")"
. ./lib.sh
REG=$PREFIX-lc-registry
TTM=$PREFIX-lc-talktome
BRIDGE=$PREFIX-lc-bridge
VOL=$PREFIX-lc-mxl
REG_IP=172.30.77.20
BRIDGE_IP=172.30.77.30
QUERY_HOST=${QUERY_HOST:-13211}
PY_IMAGE=${PY_IMAGE:-python:3.12-slim}
cleanup() {
  docker rm -f "$BRIDGE" "$TTM" "$REG" >/dev/null 2>&1 || true
  docker volume rm "$VOL" >/dev/null 2>&1 || true
  docker network rm "$NET" >/dev/null 2>&1 || true
}
trap cleanup EXIT
docker network create --subnet "$SUBNET" "$NET" >/dev/null 2>&1 || true
# A tmpfs volume, so the domain can be checked after the bridge has exited.
docker volume create --driver local --opt type=tmpfs --opt device=tmpfs --opt o=size=256m,uid=1000,gid=1000 "$VOL" >/dev/null

log "start the fake registry and TalkToMe"
docker run -d --name "$REG" --network "$NET" --ip "$REG_IP" --user 1000:1000 -p "127.0.0.1:$QUERY_HOST:3211" \
  -v "$PWD/fake_registry.py:/fake_registry.py:ro" "$PY_IMAGE" python3 -I /fake_registry.py 3210 3211 >/dev/null
start_talktome "$TTM"

log "start the bridge"
docker run -d --name "$BRIDGE" --network "$NET" --ip "$BRIDGE_IP" --user 1000:1000 --stop-timeout 20 \
  -v "$VOL:/Volumes/mxl" --tmpfs /config:uid=1000,gid=1000 -p "127.0.0.1:$WEB_HOST:8210" \
  -e NMOS_HOST_ADDRESS="$BRIDGE_IP" -e NMOS_SEED=lifecycle-test -e NMOS_REGISTRY_ADDRESS="$REG_IP" -e NMOS_REGISTRY_PORT=3210 \
  -e NMOS_QUERY_ADDRESS="$REG_IP" -e NMOS_QUERY_PORT=3211 -e NMOS_DNS_SD=false -e MXL_CLEANUP_ON_EXIT=true -e SHUTDOWN_TIMEOUT_S=10 \
  -e TALKTOME_URL="http://$TTM_IP:8443" -e TALKTOME_API_KEY="$API_KEY" "$IMAGE" >/dev/null
for _ in $(seq 60); do
  [ "$($CURL -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$WEB_HOST/readyz")" = 200 ] && break
  sleep 0.5
done
[ "$($CURL -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$WEB_HOST/readyz")" = 200 ] || { docker logs "$BRIDGE" | tail -20; fail "not ready"; }
NODE=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/nmos" | json 'd["node_id"]')
DOMAIN=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/nmos" | json 'd["domain_id"]')
HREF=$($CURL -s "http://127.0.0.1:$QUERY_HOST/x-nmos/query/v1.3/nodes/$NODE" | json 'd["href"]')
log "ready: node $NODE registered (href $HREF), domain $DOMAIN"
case "$HREF" in "http://$BRIDGE_IP:"*) ;; *) fail "the node href is not the pod IP: $HREF" ;; esac
docker run --rm --user 1000:1000 --entrypoint /bin/ls -v "$VOL:/mxl" "$IMAGE" "/mxl/$DOMAIN" >/dev/null || fail "own domain missing while running"

log "bad requests do not end the process"
$CURL -s -m 3 -o /dev/null -H 'Content-Length: abc' "http://127.0.0.1:$WEB_HOST/livez" || true
STATUS=$($CURL -s -m 3 -o /dev/null -w '%{http_code}' -X POST -H 'Content-Type: application/json' -d '{"action":"on"}' \
  "http://127.0.0.1:$WEB_HOST/api/v1/ports/99999999999999999999/talk" || true)
[ "$STATUS" = 404 ] || fail "talk on an unknown port number: $STATUS, expected 404"
[ "$($CURL -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$WEB_HOST/livez")" = 200 ] || fail "the bridge died of a bad request"
python3 -I http_flood.py "$BRIDGE_IP" 8210 || fail "bad or idle HTTP clients"

log "SIGTERM"
docker stop -t 20 "$BRIDGE" >/dev/null
CODE=$(docker inspect -f '{{.State.ExitCode}}' "$BRIDGE")
[ "$CODE" = 143 ] || { docker logs "$BRIDGE" | tail -20; fail "exit code $CODE, expected 143"; }
STATUS=$($CURL -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$QUERY_HOST/x-nmos/query/v1.3/nodes/$NODE")
[ "$STATUS" = 404 ] || fail "node still registered after SIGTERM ($STATUS)"
LEFT=$(docker run --rm --user 1000:1000 --entrypoint /bin/sh -v "$VOL:/mxl" "$IMAGE" -c 'ls -A /mxl')
[ -z "$LEFT" ] || fail "left behind in the MXL root: $LEFT"
docker logs "$BRIDGE" 2>&1 | grep -q '"event":"stopped"' || fail "no clean stop in the log"

log "once more, with sessions and a TalkToMe that does not answer any more"
docker start "$BRIDGE" >/dev/null
status() { $CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json "$1" 2>/dev/null || true; }
for _ in $(seq 60); do [ "$(status 'd["announced"]')" = True ] && break; sleep 0.5; done
admin_login
for n in 1 2; do
  U=$(ttm POST /users "{\"name\":\"user$n\",\"password\":\"user-pw-$n\"}" | json 'd["id"]')
  ttm PUT "/users/$U/bridge-endpoint" "{\"enabled\":true,\"bridgeDevice\":\"$(status 'd["bridge_id"]')\",\"inputDevice\":\"mxl:$n:in\",\"inputLeftChannel\":1,\"inputRightChannel\":2,\"outputDevice\":\"mxl:$n:out\",\"outputLeftChannel\":1,\"outputRightChannel\":2,\"triggerMode\":\"external\",\"triggerTargets\":[]}" >/dev/null
done
# A feed with video: its MXL reader has to be closed before the node goes.
FEED=$(ttm POST /feeds '{"name":"pgm","password":"pgm-feed-pw-1"}' | json 'd["id"]')
ttm PUT "/admin/feeds/$FEED/feed-video" '{"allowFeedVideo":true}' >/dev/null
ttm PUT "/feeds/$FEED/bridge-endpoint" "{\"enabled\":true,\"bridgeDevice\":\"$(status 'd["bridge_id"]')\",\"inputDevice\":\"mxl:1:in\",\"inputLeftChannel\":1,\"inputRightChannel\":2,\"videoSource\":\"$(status 'd["channels"][0]["video_source_id"]')\"}" >/dev/null
for _ in $(seq 60); do [ "$(status 'sum(p["sessions_created"] > 0 for p in d["ports"])')" = 3 ] && break; sleep 0.5; done
[ "$(status 'sum(p["sessions_created"] > 0 for p in d["ports"])')" = 3 ] || fail "the three ports have no sessions"
FRAMES='sum(p.get("video", {}).get("slate_frames", 0) > 0 for p in d["ports"])'
for _ in $(seq 20); do [ "$(status "$FRAMES")" = 1 ] && break; sleep 0.5; done
[ "$(status "$FRAMES")" = 1 ] || fail "the feed sends no video"
docker pause "$TTM" >/dev/null
docker kill -s TERM "$BRIDGE" >/dev/null
STATUS=$($CURL -s -m 3 -o /dev/null -w '%{http_code}' -X PUT -d '{}' "http://127.0.0.1:$WEB_HOST/api/v1/settings" || true)
[ "$STATUS" = 503 ] || fail "a change after SIGTERM got $STATUS, expected 503"
docker stop -t 20 "$BRIDGE" >/dev/null
docker unpause "$TTM" >/dev/null
CODE=$(docker inspect -f '{{.State.ExitCode}}' "$BRIDGE")
[ "$CODE" = 143 ] || fail "TalkToMe silent: exit code $CODE, expected 143"
ORDER=$(docker logs "$BRIDGE" 2>&1 | grep -oE '"event":"(feed_video_released|nmos_deregister)"' | tail -2 | cut -d'"' -f4 | xargs)
[ "$ORDER" = "feed_video_released nmos_deregister" ] || fail "the feed video was not released before the NMOS DELETE: $ORDER"
STATUS=$($CURL -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$QUERY_HOST/x-nmos/query/v1.3/nodes/$NODE")
[ "$STATUS" = 404 ] || fail "TalkToMe silent: node still registered after SIGTERM ($STATUS)"
LEFT=$(docker run --rm --user 1000:1000 --entrypoint /bin/sh -v "$VOL:/mxl" "$IMAGE" -c 'ls -A /mxl')
[ -z "$LEFT" ] || fail "TalkToMe silent: left behind in the MXL root: $LEFT"
log "PASS: exit 143, deregistered, domain removed, also with a silent TalkToMe"
