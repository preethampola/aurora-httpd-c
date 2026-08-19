#!/usr/bin/env bash
set -euo pipefail

server=${1:-./build-release/aurora_httpd_c}
duration=${2:-15s}
port=${AURORA_BENCH_PORT:-18183}
threads=${AURORA_BENCH_THREADS:-4}
connections=${AURORA_BENCH_CONNECTIONS:-100}
log_file=$(mktemp)
server_pid=""

cleanup() {
  if [[ -n "$server_pid" ]] && kill -0 "$server_pid" 2>/dev/null; then
    kill -INT "$server_pid" 2>/dev/null || true
    wait "$server_pid" 2>/dev/null || true
  fi
  rm -f "$log_file"
}
trap cleanup EXIT

if ! command -v wrk >/dev/null 2>&1; then
  echo "wrk is required: sudo apt install wrk" >&2
  exit 1
fi

"$server" --port "$port" --workers "$threads" --quiet >"$log_file" 2>&1 &
server_pid=$!
for ((attempt=0; attempt<80; ++attempt)); do
  if curl --silent --fail "http://127.0.0.1:${port}/" >/dev/null 2>&1; then
    break
  fi
  sleep 0.1
done
if ! kill -0 "$server_pid" 2>/dev/null; then
  cat "$log_file" >&2
  exit 1
fi

echo "Aurora-C benchmark: threads=${threads} connections=${connections} duration=${duration}"
wrk -t"$threads" -c"$connections" -d"$duration" "http://127.0.0.1:${port}/"
