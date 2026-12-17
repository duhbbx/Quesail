#!/usr/bin/env sh
set -eu

DATA_DIR="${QUESAIL_DATA_DIR:-/var/lib/quesail/data}"
DRIVERS_DIR="${QUESAIL_DRIVERS_DIR:-/var/lib/quesail/drivers}"
mkdir -p "$DATA_DIR" "$DRIVERS_DIR"

if [ -z "${QUESAIL_JWT_SECRET:-}" ]; then
  JWT_SECRET_FILE="${DATA_DIR}/.jwt_secret"
  if [ -s "$JWT_SECRET_FILE" ]; then
    QUESAIL_JWT_SECRET="$(cat "$JWT_SECRET_FILE")"
  else
    QUESAIL_JWT_SECRET="$(od -An -tx1 -N 32 /dev/urandom | tr -d ' \n')"
    printf '%s' "$QUESAIL_JWT_SECRET" > "$JWT_SECRET_FILE"
    chmod 0600 "$JWT_SECRET_FILE"
  fi
  export QUESAIL_JWT_SECRET
fi

if [ -z "${QUESAIL_MASTER_KEY:-}" ] && [ -z "${QUESAIL_MASTER_KEY_FILE:-}" ]; then
  MASTER_KEY_FILE="${DATA_DIR}/.master_key"
  if [ -s "$MASTER_KEY_FILE" ]; then
    QUESAIL_MASTER_KEY="$(cat "$MASTER_KEY_FILE")"
  else
    QUESAIL_MASTER_KEY="$(od -An -tx1 -N 32 /dev/urandom | tr -d ' \n')"
    printf '%s' "$QUESAIL_MASTER_KEY" > "$MASTER_KEY_FILE"
    chmod 0600 "$MASTER_KEY_FILE"
  fi
  export QUESAIL_MASTER_KEY
fi

SOCKET_PATH="${QUESAIL_WORKER_SOCKET:-/run/quesail/worker.sock}"
SOCKET_DIR="$(dirname "$SOCKET_PATH")"
mkdir -p "$SOCKET_DIR"
chmod 0700 "$SOCKET_DIR"
rm -f "$SOCKET_PATH"

/usr/local/bin/quesail-worker \
  --socket "$SOCKET_PATH" \
  --pool-idle-sec "${QUESAIL_WORKER_IDLE_TIMEOUT:-300}" \
  --max-pool-connections "${QUESAIL_WORKER_MAX_CONNS:-64}" &
WORKER_PID=$!

trap 'kill -TERM "$WORKER_PID" 2>/dev/null || true; exit 0' TERM INT

i=0
while [ ! -S "$SOCKET_PATH" ] && [ "$i" -lt 50 ]; do
  sleep 0.1
  i=$((i + 1))
done

chmod 0600 "$SOCKET_PATH" 2>/dev/null || true

exec /usr/local/bin/quesail-web \
  -listen "${QUESAIL_LISTEN_ADDR:-:8080}" \
  -web-dir "${QUESAIL_WEB_DIR:-/opt/quesail/web}" \
  -worker-socket "$SOCKET_PATH" \
  -drivers-dir "$DRIVERS_DIR"
