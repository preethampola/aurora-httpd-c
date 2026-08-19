#!/usr/bin/env bash
set -euo pipefail

server=$1
port=18182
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

"$server" --port "$port" --workers 4 --idle-timeout 5 --quiet >"$log_file" 2>&1 &
server_pid=$!
for ((attempt=0; attempt<80; ++attempt)); do
  if curl --silent --fail "http://127.0.0.1:${port}/" >/dev/null 2>&1; then
    break
  fi
  sleep 0.1
done

python3 tests/concurrency_client.py "$port" 24 100

kill -INT "$server_pid"
wait "$server_pid"
server_pid=""
grep -q 'Shutdown requested; closing active connections.' "$log_file"

echo "Aurora-C concurrency test passed"
