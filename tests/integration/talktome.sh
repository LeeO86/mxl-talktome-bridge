#!/usr/bin/env bash
# Acceptance tests against a TalkToMe container (SPECIFICATION.md §9, tests 1–4 and 7).
#   tests/integration/talktome.sh <bridge image>
# Two TalkToMe users on one bridge: alpha (channel 1, always on) and bravo (channel 2, external),
# both in the conference "crew". A tone into channel 1 must come out of channel 2's return.
set -euo pipefail
IMAGE=${1:?bridge image}
cd "$(dirname "$0")"
. ./lib.sh
BRIDGE=$PREFIX-it-bridge
TTM=$PREFIX-it-talktome
cleanup() {
  local code=$?
  if [ "$code" -ne 0 ]; then
    log "logs of the bridge and TalkToMe:"
    docker logs "$BRIDGE" 2>&1 | grep -v mxl_domain_open | tail -60 || true
    docker logs "$TTM" 2>&1 | tail -30 || true
  fi
  if [ "${KEEP:-0}" != 1 ]; then
    docker rm -f "$BRIDGE" "$TTM" >/dev/null 2>&1 || true
    docker network rm "$NET" >/dev/null 2>&1 || true
  fi
}
trap cleanup EXIT
docker network create --subnet "$SUBNET" "$NET" >/dev/null 2>&1 || true

log "start TalkToMe ($TTM_IMAGE)"
start_talktome "$TTM"
admin_login
ALPHA=$(ttm POST /users '{"name":"alpha","password":"alpha-pw-1"}' | json 'd["id"]')
BRAVO=$(ttm POST /users '{"name":"bravo","password":"bravo-pw-1"}' | json 'd["id"]')
CREW=$(ttm POST /conferences '{"name":"crew"}' | json 'd["id"]')
for u in "$ALPHA" "$BRAVO"; do
  ttm POST "/conferences/$CREW/users/$u" >/dev/null
  ttm POST "/users/$u/targets" "{\"targetType\":\"conference\",\"targetId\":$CREW}" >/dev/null
done
log "users alpha=$ALPHA bravo=$BRAVO, conference crew=$CREW"

log "start the bridge ($IMAGE)"
docker rm -f "$BRIDGE" >/dev/null 2>&1 || true
docker run -d --name "$BRIDGE" --network "$NET" --user 1000:1000 ${BRIDGE_DOCKER_ARGS:-} \
  --tmpfs /Volumes/mxl:size=512m,uid=1000,gid=1000 --tmpfs /config:uid=1000,gid=1000 \
  -p "127.0.0.1:$WEB_HOST:8210" -p "127.0.0.1:$NMOS_HOST:3310" -p "127.0.0.1:$TSL_HOST:8930/udp" \
  -e NMOS_HOST_ADDRESS=10.0.0.5 -e MXL_CLEANUP_ON_EXIT=true -e TSL_ENABLE=true -e CHANNELS=2 \
  -e TALKTOME_URL="http://$TTM_IP:8443" -e TALKTOME_API_KEY="$API_KEY" -e TALKTOME_EVENTS="${EVENTS:-auto}" "$IMAGE" >/dev/null
for _ in $(seq 40); do
  $CURL -s -m 2 "http://127.0.0.1:$WEB_HOST/api/v1/status" | json 'd["announced"]' 2>/dev/null | grep -q True && break
  sleep 0.5
done
BRIDGE_ID=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json 'd["bridge_id"]')
log "bridge announced as $BRIDGE_ID"

measure() { # measure FLOW SECONDS: tone bursts on a flow of the bridge's output domain; fails loudly
  local out err code=0
  err=$(mktemp)
  out=$(docker exec "$BRIDGE" ttb-flow-tool measure "/Volumes/mxl/$OUT_DOMAIN" "$1" "$2" 2>"$err") || code=$?
  if [ "$code" -ne 0 ] || ! echo "$out" | json 'd["bursts"]' >/dev/null 2>&1; then
    log "measure $1 failed (exit $code): $out $(cat "$err")" >&2
    docker ps -a --filter "name=$BRIDGE" --format '{{.Names}} {{.Status}}' >&2
    rm -f "$err"
    return 1
  fi
  rm -f "$err"
  echo "$out"
}

endpoint() { # endpoint USER CHANNEL MODE
  ttm PUT "/users/$1/bridge-endpoint" "{\"enabled\":true,\"bridgeDevice\":\"$BRIDGE_ID\",\"inputDevice\":\"mxl:$2:in\",\"inputLeftChannel\":1,\"inputRightChannel\":2,\"outputDevice\":\"mxl:$2:out\",\"outputLeftChannel\":1,\"outputRightChannel\":2,\"triggerMode\":\"$3\",\"triggerTargets\":[{\"type\":\"conference\",\"id\":$CREW}],\"triggerThresholdDb\":-45}"
}
endpoint "$ALPHA" 1 always-on
endpoint "$BRAVO" 2 external
for _ in $(seq 60); do
  [ "$($CURL -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$WEB_HOST/readyz")" = 200 ] && break
  sleep 0.5
done
[ "$($CURL -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$WEB_HOST/readyz")" = 200 ] || { docker logs "$BRIDGE" | tail -30; fail "bridge not ready"; }
log "bridge ready: both ports have sessions"

# Test 1: tone bursts into channel 1 (alpha talks into crew) come out of channel 2 (bravo hears crew).
SRC_DOMAIN=11111111-2222-4333-8444-555555555555
SRC_FLOW=aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee
docker exec -d "$BRIDGE" ttb-flow-tool write "/Volumes/mxl/$SRC_DOMAIN" "$SRC_FLOW" 600
sleep 1
RX=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/nmos" | json '[r["id"] for r in d["resources"] if r["channel"]==1 and r["what"]=="talk audio"][0]')
$CURL -s -X PATCH -H "Content-Type: application/json" \
  -d "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"},\"transport_params\":[{\"mxl_domain_id\":\"$SRC_DOMAIN\",\"mxl_flow_id\":\"$SRC_FLOW\"}]}" \
  "http://127.0.0.1:$NMOS_HOST/x-nmos/connection/v1.2/single/receivers/$RX/staged" >/dev/null
OUT_DOMAIN=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/nmos" | json 'd["domain_id"]')
RET2=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json '[c["return_flow_id"] for c in d["channels"] if c["number"]==2][0]')
sleep 4
RESULT=$(measure "$RET2" 20) || fail "measure"
log "test 1 (alpha -> crew -> bravo): $RESULT"
BURSTS=$(echo "$RESULT" | json 'd["bursts"]')
MEDIAN=$(echo "$RESULT" | json 'd["median_delay_ms"]')
GAPS=$(echo "$RESULT" | json 'd["missing_blocks"]')
[ "$BURSTS" -ge 18 ] || fail "test 1: only $BURSTS of 20 bursts arrived"
python3 -I -c "import sys; sys.exit(0 if 0 <= $MEDIAN <= 150 else 1)" || fail "test 1: median delay $MEDIAN ms (target 60-100, limit 150)"
[ "$GAPS" -eq 0 ] || fail "test 1: the return flow had $GAPS missing blocks"

# Test 2: mix-minus: alpha does not hear itself (channel 1's return stays quiet).
RET1=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json '[c["return_flow_id"] for c in d["channels"] if c["number"]==1][0]')
SELF=$(measure "$RET1" 5) || fail "measure"
log "test 2 (alpha's own return): $SELF"
[ "$(echo "$SELF" | json 'd["bursts"]')" -eq 0 ] || fail "test 2: alpha hears itself"

# Test 3: REST talk on bravo's port (external trigger) and off again.
$CURL -s -X POST -H "Content-Type: application/json" -d '{"action":"latch"}' "http://127.0.0.1:$WEB_HOST/api/v1/ports/2/talk" >/dev/null
sleep 1.5
TALK=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json '[p["talking"] for p in d["ports"] if p["input_channel"]==2][0]')
[ "$TALK" = True ] || fail "test 3: REST latch did not start talking"
$CURL -s -X POST -H "Content-Type: application/json" -d '{"action":"off"}' "http://127.0.0.1:$WEB_HOST/api/v1/ports/2/talk" >/dev/null
sleep 1.5
TALK=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json '[p["talking"] for p in d["ports"] if p["input_channel"]==2][0]')
[ "$TALK" = False ] || fail "test 3: REST off did not stop talking"
log "test 3: REST talk latch/off ok"
# TalkToMe's external trigger (companion API) on bravo: press, then release.
$CURL -s -X POST -H "Content-Type: application/json" -H "x-api-key: $API_KEY" -d "{\"action\":\"press\",\"targetType\":\"conference\",\"targetId\":$CREW}" \
  "http://127.0.0.1:$TTM_PORT_HOST/api/v1/companion/users/$BRAVO/talk" >/dev/null
TALK=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json '[p["talking"] for p in d["ports"] if p["input_channel"]==2][0]')
[ "$TALK" = True ] || fail "test 3: TalkToMe's external press did not start talking"
$CURL -s -X POST -H "Content-Type: application/json" -H "x-api-key: $API_KEY" -d "{\"action\":\"release\",\"targetType\":\"conference\",\"targetId\":$CREW}" \
  "http://127.0.0.1:$TTM_PORT_HOST/api/v1/companion/users/$BRAVO/talk" >/dev/null
sleep 1
TALK=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json '[p["talking"] for p in d["ports"] if p["input_channel"]==2][0]')
[ "$TALK" = False ] || fail "test 3: TalkToMe's external release did not stop talking"
log "test 3: external trigger press/release ok"

# Volume (as TalkToMe's bridge client): bravo hears alpha through the conference crew, so the
# conference's volume applies: default 0.9; TalkToMe's volume-down for crew on bravo's port gives
# 0.8, mute-toggle 0. A volume of the user alpha does not apply to talk through the conference.
VIA=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json '[c["via"] for p in d["ports"] if p["input_channel"]==2 for c in p["consumers"]][0]')
[ "$VIA" = "conference $CREW" ] || fail "volume: alpha reaches bravo via '$VIA', expected 'conference $CREW'"
gain() { $CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json '"%.2f" % [c["gain"] for p in d["ports"] if p["input_channel"]==2 for c in p["consumers"]][0]'; }
[ "$(gain)" = 0.90 ] || fail "volume: default gain $(gain), expected 0.9"
volume() { $CURL -s -X POST -H "Content-Type: application/json" -H "x-api-key: $API_KEY" -d "{\"action\":\"$1\",\"targetType\":\"$2\",\"targetId\":$3,\"step\":0.1}" \
  "http://127.0.0.1:$TTM_PORT_HOST/api/v1/companion/users/$BRAVO/target-audio" >/dev/null; sleep 0.5; }
volume volume-down user "$ALPHA"
[ "$(gain)" = 0.90 ] || fail "volume: alpha's user volume changed conference talk ($(gain))"
volume volume-down conference "$CREW"
[ "$(gain)" = 0.80 ] || fail "volume: after volume-down on crew $(gain), expected 0.8"
volume mute-toggle conference "$CREW"
[ "$(gain)" = 0.00 ] || fail "volume: after mute-toggle $(gain), expected 0"
volume mute-toggle conference "$CREW"
log "volume: via conference $CREW: default 0.9, volume-down 0.8, mute 0; the user volume does not apply"

# Test 4: TalkToMe restarted: the bridge re-announces, sessions come back, NMOS ids unchanged, the
# return kept running.
IDS_BEFORE=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/nmos" | json 'sorted(r["id"] for r in d["resources"])')
docker restart "$TTM" >/dev/null
DURING=$(measure "$RET2" 6) || fail "measure"
log "test 4 (return while TalkToMe restarts): $DURING"
[ "$(echo "$DURING" | json 'd["missing_blocks"]')" -eq 0 ] || fail "test 4: the return flow stalled"
log "test 4: TalkToMe is back; the users exist again only in its data (tmpfs): re-seed"
admin_login
ALPHA=$(ttm POST /users '{"name":"alpha","password":"alpha-pw-1"}' | json 'd["id"]')
BRAVO=$(ttm POST /users '{"name":"bravo","password":"bravo-pw-1"}' | json 'd["id"]')
CREW=$(ttm POST /conferences '{"name":"crew"}' | json 'd["id"]')
for u in "$ALPHA" "$BRAVO"; do
  ttm POST "/conferences/$CREW/users/$u" >/dev/null
  ttm POST "/users/$u/targets" "{\"targetType\":\"conference\",\"targetId\":$CREW}" >/dev/null
done
endpoint "$ALPHA" 1 always-on
endpoint "$BRAVO" 2 external
for _ in $(seq 80); do
  [ "$($CURL -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$WEB_HOST/readyz")" = 200 ] && break
  sleep 0.5
done
[ "$($CURL -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$WEB_HOST/readyz")" = 200 ] || { docker logs "$BRIDGE" | tail -30; fail "test 4: bridge not ready after the restart"; }
IDS_AFTER=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/nmos" | json 'sorted(r["id"] for r in d["resources"])')
[ "$IDS_BEFORE" = "$IDS_AFTER" ] || fail "test 4: NMOS ids changed"
AGAIN=$(measure "$RET2" 8) || fail "measure"
log "test 4 (audio after the restart): $AGAIN"
[ "$(echo "$AGAIN" | json 'd["bursts"]')" -ge 6 ] || fail "test 4: no audio after the restart"

# Test 5: 2 % loss and 50 ms jitter on the RTP path (TalkToMe -> bridge). netem needs NET_ADMIN in
# a helper container that runs as root, so it only runs with NETEM=1 (CI does).
if [ "${NETEM:-0}" = 1 ]; then
  docker run --rm --network "container:$TTM" --cap-add NET_ADMIN "${NETEM_IMAGE:-alpine:3.20}" sh -c \
    "apk add -q iproute2-tc >/dev/null && tc qdisc add dev eth0 root netem loss 2% delay 25ms 25ms distribution normal"
  sleep 3
  LOSSY=$(measure "$RET2" 20) || fail "measure"
  log "test 5 (2 % loss, 50 ms jitter): $LOSSY"
  docker run --rm --network "container:$TTM" --cap-add NET_ADMIN "${NETEM_IMAGE:-alpine:3.20}" sh -c "apk add -q iproute2-tc >/dev/null && tc qdisc del dev eth0 root"
  [ "$(echo "$LOSSY" | json 'd["missing_blocks"]')" -eq 0 ] || fail "test 5: the return flow stalled"
  [ "$(echo "$LOSSY" | json 'd["bursts"]')" -ge 18 ] || fail "test 5: audio not continuous"
  CONCEAL=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json 'sum(c["concealed"] for p in d["ports"] for c in p["consumers"])')
  [ "$CONCEAL" -gt 0 ] || fail "test 5: no concealment counted under loss"
  log "test 5: continuous under loss and jitter, $CONCEAL frames concealed"
else
  log "test 5: skipped (NETEM=1 runs it; needs a root helper container with NET_ADMIN)"
fi

# Test 6: feed video. A feed "pgm" on this bridge with channel 1's video source; MXL 1080p50 into
# channel 1's video receiver; the bridge sends 25 fps H.264 and TalkToMe receives the RTP.
# (Decoding 720p25 in a browser client is not part of this script.)
# The settings arrive one by one, as an admin sets them: first no input, then the input (the bridge
# replaces the port; its audio RTP must flow), then the video source during the session.
FEED=$(ttm POST /feeds '{"name":"pgm","password":"pgm-feed-pw-1"}' | json 'd["id"]')
ttm PUT "/admin/feeds/$FEED/feed-video" '{"allowFeedVideo":true}' >/dev/null
VSRC=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json '[c["video_source_id"] for c in d["channels"] if c["number"]==1][0]')
feed_endpoint() { # feed_endpoint INPUT_DEVICE VIDEO_SOURCE
  ttm PUT "/feeds/$FEED/bridge-endpoint" "{\"enabled\":true,\"bridgeDevice\":\"$BRIDGE_ID\",\"inputDevice\":\"$1\",\"inputLeftChannel\":1,\"inputRightChannel\":2,\"videoSource\":\"$2\"}" >/dev/null
}
feed_port() { # feed_port FIELD: a field of the feed port in /api/v1/status ("" while there is none)
  $CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json '([p.get("'"$1"'") for p in d["ports"] if p["kind"]=="feed"] or [""])[0]'
}
wait_feed_ready() {
  for _ in $(seq 40); do
    [ "$(feed_port state)" = ready ] && return 0
    sleep 0.5
  done
  fail "test 6: feed port not ready"
}
feed_endpoint bridge:none ""
wait_feed_ready
feed_endpoint mxl:1:in ""
sleep 3 # the bridge reads its config every 2 s
wait_feed_ready
SENT1=$(feed_port rtp_sent)
sleep 2
SENT2=$(feed_port rtp_sent)
log "test 6 (port replaced): feed audio rtp_sent $SENT1 -> $SENT2"
python3 -I -c "import sys; a,b=map(float,sys.argv[1:]); sys.exit(0 if b-a >= 50 else 1)" "$SENT1" "$SENT2" \
  || fail "test 6: feed sends no audio RTP after its input changed"
feed_endpoint mxl:1:in "$VSRC"
VID_FLOW=bbbbbbbb-cccc-4ddd-8eee-ffffffffffff
docker exec -d "$BRIDGE" ttb-flow-tool write-video "/Volumes/mxl/$SRC_DOMAIN" "$VID_FLOW" 600
sleep 1
VRX=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/nmos" | json '[r["id"] for r in d["resources"] if r["channel"]==1 and r["what"]=="feed video"][0]')
$CURL -s -X PATCH -H "Content-Type: application/json" \
  -d "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"},\"transport_params\":[{\"mxl_domain_id\":\"$SRC_DOMAIN\",\"mxl_flow_id\":\"$VID_FLOW\"}]}" \
  "http://127.0.0.1:$NMOS_HOST/x-nmos/connection/v1.2/single/receivers/$VRX/staged" >/dev/null
VIDEO='{}'
for _ in $(seq 40); do
  VIDEO=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json 'json.dumps(([p.get("video",{}) for p in d["ports"] if p["kind"]=="feed"] or [{}])[0])')
  [ "$(echo "$VIDEO" | json 'd.get("state")')" = running ] && [ "$(echo "$VIDEO" | json 'd.get("fps",0) > 0')" = True ] && break
  sleep 0.5
done
sleep 4
VIDEO=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json 'json.dumps(([p.get("video",{}) for p in d["ports"] if p["kind"]=="feed"] or [{}])[0])')
log "test 6 (bridge side): $VIDEO"
[ "$(echo "$VIDEO" | json 'd.get("state")')" = running ] || fail "test 6: feed video not running"
echo "$VIDEO" | json '1 if 22 <= d.get("fps",0) <= 28 else sys.exit("fps %s" % d.get("fps"))' >/dev/null || fail "test 6: not about 25 fps"
[ "$(echo "$VIDEO" | json 'd.get("source")')" = 1080p50 ] || fail "test 6: source format"
FEEDSTATE=$(ttm GET /admin/status | json 'json.dumps([{k: f.get(k) for k in ("online","missingRtp","mediaPorts")} for f in d.get("feeds",[]) if f.get("id")=='"$FEED"'])')
log "test 6 (TalkToMe side): $FEEDSTATE"
echo "$FEEDSTATE" | json '1 if d and d[0]["online"] and any(m["kind"]=="video" for m in d[0]["mediaPorts"]) and "video" not in d[0]["missingRtp"] else sys.exit(1)' >/dev/null \
  || fail "test 6: TalkToMe has no live video RTP for the feed"
log "test 6: feed video ok (bridge 25 fps; TalkToMe receives the video RTP)"

# Test 7: tally. Map TSL index 0 -> alpha, 1 -> bravo; TSL 5.0 over UDP; TalkToMe must show them.
# The web UI's pickers: TalkToMe's productions and users through the bridge (companion API key).
DIR=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/talktome/directory?production_id=0")
log "test 7 (directory): $DIR"
echo "$DIR" | json '1 if d["available"] and {"alpha","bravo"} <= {u["name"] for u in d["users"]} else sys.exit(1)' >/dev/null \
  || fail "test 7: the directory does not list alpha and bravo"
$CURL -s -X PUT -H "Content-Type: application/json" -d '{"tally":{"production_id":0,"mappings":[{"index":0,"user":"alpha"},{"index":1,"user":"bravo"}]}}' \
  "http://127.0.0.1:$WEB_HOST/api/v1/settings" >/dev/null
tsl() { # tsl "INDEX:RH ..." — one TSL 5.0 packet (RH: 0 off, 1 red/PGM, 2 green/PRV) to the bridge
  python3 -I - "$TSL_HOST" "$@" <<'PY'
import socket, struct, sys
port = int(sys.argv[1])
body = struct.pack("<BBH", 0, 0, 0)
for item in sys.argv[2:]:
    index, rh = (int(v) for v in item.split(":"))
    text = b"cam"
    body += struct.pack("<HHH", index, rh & 3, len(text)) + text
packet = struct.pack("<H", len(body)) + body
socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(packet, ("127.0.0.1", port))
PY
}
state() { $CURL -s -H "x-api-key: $API_KEY" "http://127.0.0.1:$TTM_PORT_HOST/api/v1/companion/state" | json "(d.get('cutCameraUser') or '-') + ' ' + (d.get('previewCameraUser') or '-')"; }
expect_state() { # expect_state "PGM PRV" WHAT [SECONDS]
  for _ in $(seq $((${3:-5} * 4))); do [ "$(state)" = "$1" ] && return 0; sleep 0.25; done
  fail "test 7 ($2): TalkToMe shows '$(state)', expected '$1'"
}
tsl 0:1 1:2
expect_state "alpha bravo" "alpha PGM, bravo PRV"
tsl 0:1 1:1
expect_state "alpha -" "both red: first mapping wins PGM, bravo is not PRV"
tsl 0:0 1:2
expect_state "- bravo" "alpha cleared"
docker restart "$TTM" >/dev/null
start_talktome_wait() { for _ in $(seq 60); do $CURL -s -m 2 "http://127.0.0.1:$TTM_PORT_HOST/api/v1/health" | grep -q '"ok":true' && return 0; sleep 0.5; done; fail "TalkToMe did not come back"; }
start_talktome_wait
admin_login
ttm POST /users '{"name":"alpha","password":"alpha-pw-1"}' >/dev/null
ttm POST /users '{"name":"bravo","password":"bravo-pw-1"}' >/dev/null
# The bridge resends both buses after it re-announced; the users came back later, so the refused
# send is retried (10 s).
expect_state "- bravo" "after a TalkToMe restart both buses are sent again" 25
log "test 7: tally ok"

# Two TalkToMe restarts (tests 4 and 7) end every port's event stream at once; that is not a
# cutting proxy, so the bridge must still read events from the stream (auto mode).
MODE=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/status" | json 'd["events_mode"] + " " + (d["events_mode_reason"] or "-")')
[ "${EVENTS:-auto}" != auto ] || [ "$MODE" = "auto -" ] || fail "events mode after two TalkToMe restarts: $MODE (expected auto, no fallback)"

log "PASS"
