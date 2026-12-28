#!/usr/bin/env bash
# Two instances with the same settings overlap (old and new pod) and share the own MXL domain. The
# second one stops, or ends with 75 because its web port is in use: the domain of the running one stays.
#   tests/integration/own_domain_overlap.sh <bridge image>
set -euo pipefail
IMAGE=${1:?bridge image}
cd "$(dirname "$0")"
. ./lib.sh
A=$PREFIX-ov-a
B=$PREFIX-ov-b
C=$PREFIX-ov-c
VOL=$PREFIX-ov-mxl
cleanup() {
  docker rm -f "$A" "$B" "$C" >/dev/null 2>&1 || true
  docker volume rm "$VOL" >/dev/null 2>&1 || true
}
trap cleanup EXIT
docker volume create --driver local --opt type=tmpfs --opt device=tmpfs --opt o=size=256m,uid=1000,gid=1000 "$VOL" >/dev/null

run() { # run NAME [docker args]
  local name=$1
  shift
  docker run -d --name "$name" --user 1000:1000 -v "$VOL:/Volumes/mxl" --tmpfs /config:uid=1000,gid=1000 "$@" \
    -e NMOS_SEED=overlap-test -e NMOS_DNS_SD=false -e MXL_CLEANUP_ON_EXIT=true "$IMAGE" >/dev/null
}
# The domain's files with their inodes: a flow that was made again has another one.
files() { docker exec "$A" sh -c 'cd /Volumes/mxl && ls -di */domain_def.json */*.mxl-flow/data 2>/dev/null' || true; }
run "$A"
for _ in $(seq 40); do files | grep -q mxl-flow && break; sleep 0.5; done
sleep 1 # all channels
BEFORE=$(files)
grep -q mxl-flow <<<"$BEFORE" || fail "the first instance has no flow: $BEFORE"

run "$B"
sleep 4
docker stop -t 20 "$B" >/dev/null
CODE=$(docker inspect -f '{{.State.ExitCode}}' "$B")
[ "$CODE" = 143 ] || fail "second instance: exit code $CODE, expected 143"
[ "$(files)" = "$BEFORE" ] || fail "the second instance stopped and changed the domain: $(files)"
docker logs "$B" 2>&1 | grep -q domain_cleanup_skipped || fail "no domain_cleanup_skipped in the log"
log "ok: the second instance stopped, the domain is the same"

run "$C" --network "container:$A"
CODE=$(timeout 30 docker wait "$C")
[ "$CODE" = 75 ] || fail "web port in use: exit code $CODE, expected 75"
[ "$(files)" = "$BEFORE" ] || fail "the failed start changed the domain: $(files)"
log "ok: a start with a used port ended with 75, the domain is the same"

docker stop -t 20 "$A" >/dev/null
LEFT=$(docker run --rm --user 1000:1000 --entrypoint /bin/sh -v "$VOL:/mxl" "$IMAGE" -c 'ls -A /mxl')
[ -z "$LEFT" ] || fail "the last instance left behind: $LEFT"
log "PASS: the domain goes only with the last instance"
