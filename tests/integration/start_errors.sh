#!/usr/bin/env bash
# A wrong setting ends the start with exit 78 and names the setting. So does an output directory that
# belongs to another domain, and nothing is written there.
#   tests/integration/start_errors.sh <bridge image>
set -euo pipefail
IMAGE=${1:?bridge image}
cd "$(dirname "$0")"
. ./lib.sh
NAME=$PREFIX-se-bridge
trap 'docker rm -f "$NAME" >/dev/null 2>&1 || true' EXIT
OTHER=11111111-2222-4333-8444-555555555555

# expect CODE TEXT [docker args]: the bridge ends with this code and this text in the log. With the code
# "runs" it answers. The container lists the MXL root at the end.
expect() {
  local code=$1 text=$2 out rc=0
  shift 2
  docker rm -f "$NAME" >/dev/null 2>&1 || true
  docker run -d --name "$NAME" --user 1000:1000 --tmpfs /Volumes/mxl:uid=1000,gid=1000 --tmpfs /config:uid=1000,gid=1000 \
    -e NMOS_HOST_ADDRESS=192.0.2.5 "$@" --entrypoint /bin/bash "$IMAGE" -c "
      mkdir /Volumes/mxl/other && echo '{\"id\":\"$OTHER\",\"label\":\"other\"}' >/Volumes/mxl/other/domain_def.json
      mxl-talktome-bridge & P=\$!
      trap 'kill -9 \$P' TERM
      for i in \$(seq 50); do
        kill -0 \$P 2>/dev/null || break
        (exec 3<>/dev/tcp/127.0.0.1/8210) 2>/dev/null && { echo runs; kill -9 \$P; }
        sleep 0.1
      done
      wait \$P; echo \"exit \$?\"; ls -R /Volumes/mxl; cat /Volumes/mxl/other/*" >/dev/null
  timeout 20 docker wait "$NAME" >/dev/null
  out=$(docker logs "$NAME" 2>&1)
  if [ "$code" = runs ]; then grep -qx runs <<<"$out" || rc=1; else grep -qx "exit $code" <<<"$out" || rc=1; fi
  grep -q -- "$text" <<<"$out" || rc=1
  [ "$rc" = 0 ] || { echo "$out" | tail -20; fail "$*: expected $code with '$text'"; }
  if [ "$code" != runs ]; then
    [ "$(grep -c "$OTHER" <<<"$out")" -ge 1 ] || fail "$*: the other domain changed"
    if grep -q 'options.json\|mxl-flow' <<<"$out"; then fail "$*: something was written: $out"; fi
  fi
  log "ok: $* -> $code"
}
expect 78 'MXL_CLEANUP_ON_EXIT: must be' -e MXL_CLEANUP_ON_EXIT=ture
expect 78 'NMOS_DNS_SD: must be' -e NMOS_DNS_SD=enabled
expect 78 'LOG_LEVEL: must be' -e LOG_LEVEL=verbose
expect 78 'MXL_HISTORY_DURATION_NS and MXL_HISTORY_DURATION' -e MXL_HISTORY_DURATION_NS=300000000 -e MXL_HISTORY_DURATION=200
expect 78 'STATE_DIR and CONFIG_DIR' -e STATE_DIR=/state -e CONFIG_DIR=/config
expect 78 'VIDEO_RETURN_CHANNELS: must be' -e VIDEO_RETURN_CHANNELS=1,5
expect 78 'VIDEO_RETURN_FORMAT: must be one of' -e VIDEO_RETURN_CHANNELS=1 -e VIDEO_RETURN_FORMAT=1080i50
expect 78 "already has id $OTHER" -e MXL_OUTPUT_DOMAIN_DIR=/Volumes/mxl/other -e MXL_OUTPUT_DOMAIN_ID=99999999-2222-4333-8444-555555555555 -e MXL_CLEANUP_ON_EXIT=true
expect runs '"event":"ready_to_serve"' -e MXL_CLEANUP_ON_EXIT=Yes -e NMOS_DNS_SD=0 -e LOG_LEVEL=INFO -e STATE_DIR=/config -e MXL_HISTORY_DURATION_NS=200000000
log "PASS"
