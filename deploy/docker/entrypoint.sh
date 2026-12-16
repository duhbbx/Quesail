#!/usr/bin/env sh
set -eu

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
  -worker-socket "$SOCKET_PATH"
