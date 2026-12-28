# Shared helpers for the integration tests. CURL can point at a restricted curl wrapper.
CURL=${CURL:-curl}
TTM_IMAGE=${TTM_IMAGE:-ghcr.io/thepoison606/talktome:v1.6.9@sha256:8be0e0bf437179d01298d790fcc7ddbf53380c03122803e8310c360942d6b44f}
PREFIX=${PREFIX:-ttb} # of the container names
NET=${NET:-ttbnet}
SUBNET=${SUBNET:-172.30.77.0/24}
TTM_IP=${TTM_IP:-172.30.77.10}
TTM_PORT_HOST=${TTM_PORT_HOST:-18443}
WEB_HOST=${WEB_HOST:-18210}
NMOS_HOST=${NMOS_HOST:-13310}
TSL_HOST=${TSL_HOST:-18930}
API_KEY=${API_KEY:-ci-test-key}

log() { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*"; }
fail() { log "FAIL: $*"; exit 1; }

# mxl_volume NAME IMAGE: a tmpfs volume that keeps its files when the bridge ends: the container
# NAME-keep holds it. Without that, the next container that mounts it gets an empty one.
mxl_volume() {
  docker volume create --driver local --opt type=tmpfs --opt device=tmpfs --opt o=size=256m,uid=1000,gid=1000 "$1" >/dev/null
  docker run -d --name "$1-keep" --network none --user 1000:1000 -v "$1:/mxl" --entrypoint /bin/sleep "$2" infinity >/dev/null
}
mxl_left() { docker exec "$1-keep" ls -A /mxl; }

# json <python expression on `d`> — reads JSON on stdin (python -I: no local imports).
json() { python3 -I -c "import json,sys; d=json.load(sys.stdin); print($1)"; }

ttm() { # ttm METHOD PATH [BODY]: TalkToMe admin call with the admin cookie
  local method=$1 path=$2 body=${3:-}
  if [ -n "$body" ]; then
    $CURL -s -X "$method" -H "Content-Type: application/json" -H "Cookie: admin_session=$ADMIN" -d "$body" "http://127.0.0.1:$TTM_PORT_HOST$path"
  else
    $CURL -s -X "$method" -H "Cookie: admin_session=$ADMIN" "http://127.0.0.1:$TTM_PORT_HOST$path"
  fi
}

start_talktome() { # start_talktome NAME
  docker rm -f "$1" >/dev/null 2>&1 || true
  # /data needs exec: TalkToMe copies its native SQLite binding there at start.
  docker run -d --name "$1" --network "$NET" --ip "$TTM_IP" --user 1000:1000 --tmpfs /data:uid=1000,gid=1000,exec \
    -p "127.0.0.1:$TTM_PORT_HOST:8443" -e COMPANION_API_KEY="$API_KEY" -e TALKTOME_TLS_MODE=proxy -e PORT=8443 -e HTTP_PORT=off \
    -e PUBLIC_IP="${TTM_PUBLIC_IP:-$TTM_IP}" -e TALKTOME_RTC_PORT_START=40000 -e TALKTOME_RTC_PORT_COUNT=200 -e MDNS_HOST=off "$TTM_IMAGE" >/dev/null
  for _ in $(seq 60); do
    $CURL -s -m 2 "http://127.0.0.1:$TTM_PORT_HOST/api/v1/health" | grep -q '"ok":true' && return 0
    sleep 0.5
  done
  docker logs "$1" | tail -20
  fail "TalkToMe did not start"
}

admin_login() {
  ADMIN=$($CURL -s -i -X POST -H "Content-Type: application/json" -d '{"name":"admin","password":"talktom3"}' "http://127.0.0.1:$TTM_PORT_HOST/admin/login" \
    | tr -d '\r' | sed -n 's/^[Ss]et-[Cc]ookie: admin_session=\([^;]*\).*/\1/p')
  [ -n "$ADMIN" ] || fail "admin login"
}
