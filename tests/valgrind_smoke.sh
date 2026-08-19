#!/usr/bin/env bash
set -euo pipefail

server=$1
port=18184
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

valgrind \
  --leak-check=full \
  --show-leak-kinds=all \
  --track-fds=yes \
  --error-exitcode=99 \
  "$server" --port "$port" --workers 2 --quiet >"$log_file" 2>&1 &
server_pid=$!

for ((attempt=0; attempt<120; ++attempt)); do
  if curl --silent --fail "http://127.0.0.1:${port}/" >/dev/null 2>&1; then
    break
  fi
  sleep 0.1
done
curl --silent --fail "http://127.0.0.1:${port}/about.html" >/dev/null
[[ "$(curl --silent -X POST "http://127.0.0.1:${port}/echo" --data 'valgrind')" == valgrind ]]

kill -INT "$server_pid"
set +e
wait "$server_pid"
result=$?
set -e
server_pid=""

cat "$log_file"
[[ "$result" == 0 ]]
grep -q 'All heap blocks were freed -- no leaks are possible' "$log_file"
grep -q 'ERROR SUMMARY: 0 errors from 0 contexts' "$log_file"

echo "Aurora-C Valgrind smoke test passed"
