#!/usr/bin/env bash
# /livez is 200 without TalkToMe, inputs or a registry, and 503 with the thread's name when the audio
# thread has not moved for 10 s; 200 again when it moves. The thread is held for real: it opens the
# domain of a talk input, whose options.json is a FIFO that nobody writes.
#   tests/integration/liveness.sh <bridge image>
set -euo pipefail
IMAGE=${1:?bridge image}
cd "$(dirname "$0")"
. ./lib.sh
BRIDGE=$PREFIX-lv-bridge
trap 'docker rm -f "$BRIDGE" >/dev/null 2>&1 || true' EXIT
ID=10101010-0000-4000-8000-000000000001
FLOW=aaaaaaaa-0000-4000-8000-000000000001
docker run -d --name "$BRIDGE" --user 1000:1000 --tmpfs /Volumes/mxl:size=256m,uid=1000,gid=1000 --tmpfs /config:uid=1000,gid=1000 \
  -p "127.0.0.1:$WEB_HOST:8210" -p "127.0.0.1:$NMOS_HOST:3310" -e NMOS_HOST_ADDRESS=192.0.2.5 -e CHANNELS=1 \
  -e NMOS_REGISTRY_ADDRESS=192.0.2.9 -e NMOS_REGISTRY_PORT=3210 -e TALKTOME_URL=http://192.0.2.10:8443 -e TALKTOME_API_KEY=x "$IMAGE" >/dev/null
livez() { $CURL -s -m 3 -w ' %{http_code}' "http://127.0.0.1:$WEB_HOST/livez" || true; }
wait_livez() { # wait_livez SECONDS TEXT
  local answer=""
  for _ in $(seq $(($1 * 4))); do
    answer=$(livez)
    case "$answer" in *"$2"*) return 0 ;; esac
    sleep 0.25
  done
  docker logs "$BRIDGE" 2>&1 | tail -10
  fail "/livez: expected '$2', got: $answer"
}
wait_livez 15 " 200"
for _ in $(seq 13); do
  case "$(livez)" in *" 200") ;; *) fail "/livez is not 200 without anything outside: $(livez)" ;; esac
  sleep 1
done
log "ok: 200 without TalkToMe, inputs and registry"

docker exec "$BRIDGE" bash -c "D=/Volumes/mxl/$ID; mkdir \$D; echo '{\"id\":\"$ID\",\"label\":\"\",\"description\":\"\",\"tags\":{}}' >\$D/domain_def.json
  ttb-flow-tool write \$D $FLOW 600 & sleep 1; kill -9 \$!; cd \$D; mv options.json saved.json; mkfifo options.json"
RX=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/nmos" | json 'next(r["id"] for r in d["resources"] if r["what"] == "talk audio")')
$CURL -s -o /dev/null -X PATCH -H 'Content-Type: application/json' "http://127.0.0.1:$NMOS_HOST/x-nmos/connection/v1.2/single/receivers/$RX/staged" \
  -d "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"},\"transport_params\":[{\"mxl_domain_id\":\"$ID\",\"mxl_flow_id\":\"$FLOW\"}]}"
sleep 5
case "$(livez)" in *" 200") ;; *) fail "/livez failed before 10 s: $(livez)" ;; esac
wait_livez 10 " 503"
case "$(livez)" in *audio*) ;; *) fail "/livez does not name the thread: $(livez)" ;; esac
sleep 1
docker logs "$BRIDGE" 2>&1 | grep -q '"event":"media_thread_stalled","thread":"audio"' || fail "no media_thread_stalled in the log"
log "ok: 503 with the thread's name"

# The thread reads what is written now.
docker exec "$BRIDGE" bash -c "cd /Volumes/mxl/$ID && cat saved.json >options.json"
wait_livez 10 " 200"
log "ok: 200 again"

# A look-up that hangs in another domain (no signal: the bridge looks for the flow elsewhere) does not
# hold up a return sender.
docker exec "$BRIDGE" bash -c "mkdir /Volumes/mxl/other; mkfifo /Volumes/mxl/other/domain_def.json"
sleep 3
TX=$($CURL -s "http://127.0.0.1:$WEB_HOST/api/v1/nmos" | json 'next(r["id"] for r in d["resources"] if r["what"] == "return audio")')
flows() { docker exec "$BRIDGE" sh -c 'ls /Volumes/mxl/*/domain_def.json /Volumes/mxl/*/*.mxl-flow/data 2>/dev/null | grep -vc "domain_def\|$1"' sh "$FLOW" || true; }
switch() { # switch true|false FLOWS
  $CURL -s -o /dev/null -X PATCH -H 'Content-Type: application/json' "http://127.0.0.1:$NMOS_HOST/x-nmos/connection/v1.2/single/senders/$TX/staged" \
    -d "{\"master_enable\":$1,\"activation\":{\"mode\":\"activate_immediate\"}}"
  for _ in $(seq 12); do [ "$(flows)" = "$2" ] && return 0; sleep 0.25; done
  fail "master_enable $1 while a look-up hangs: $(flows) return flows, expected $2"
}
[ "$(flows)" = 1 ] || fail "no return flow: $(flows)"
switch false 0
switch true 1
case "$(livez)" in *" 200") ;; *) fail "/livez with a look-up that hangs: $(livez)" ;; esac
log "PASS: sender off and on while a look-up hangs"
