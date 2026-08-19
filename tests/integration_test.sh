#!/usr/bin/env bash
set -euo pipefail

server=$1
port=18181
base_url="http://127.0.0.1:${port}"
log_file=$(mktemp)
test_root=$(mktemp -d)
download_file=$(mktemp)
server_pid=""

cleanup() {
  if [[ -n "$server_pid" ]] && kill -0 "$server_pid" 2>/dev/null; then
    kill -INT "$server_pid" 2>/dev/null || true
    wait "$server_pid" 2>/dev/null || true
  fi
  rm -f "$log_file"
  rm -f "$download_file"
  rm -rf "$test_root"
}
trap cleanup EXIT

cp -R public/. "$test_root/"
truncate -s 2097152 "$test_root/large.bin"

"$server" --port "$port" --root "$test_root" --workers 3 --idle-timeout 2 \
  >"$log_file" 2>&1 &
server_pid=$!

for ((attempt=0; attempt<80; ++attempt)); do
  if curl --silent --fail "${base_url}/" >/dev/null 2>&1; then
    break
  fi
  sleep 0.1
done
if ! kill -0 "$server_pid" 2>/dev/null; then
  cat "$log_file" >&2
  exit 1
fi

status() {
  curl --silent --output /dev/null --write-out '%{http_code}' "$@"
}

[[ "$(status "${base_url}/")" == 200 ]]
[[ "$(status "${base_url}/about.html?source=test")" == 200 ]]
[[ "$(status "${base_url}/style.css")" == 200 ]]
[[ "$(status "${base_url}/missing.html")" == 404 ]]
[[ "$(status --path-as-is "${base_url}/../../etc/passwd")" == 403 ]]
[[ "$(status --path-as-is "${base_url}/%2e%2e/etc/passwd")" == 403 ]]
[[ "$(status -X PUT "${base_url}/")" == 405 ]]
[[ "$(status -X POST "${base_url}/unknown" --data test)" == 404 ]]

expected_length=$(wc -c < public/index.html | tr -d ' ')
head_response=$(curl --silent --head "${base_url}/" | tr -d '\r')
grep -q '^HTTP/1.1 200 OK$' <<<"$head_response"
grep -q "^Content-Length: ${expected_length}$" <<<"$head_response"

post_body=$(curl --silent -X POST "${base_url}/echo" --data-binary 'C worker pool echo')
[[ "$post_body" == 'C worker pool echo' ]]

connection_header=$(curl --silent --include "${base_url}/" | tr -d '\r' | grep '^Connection:')
[[ "$connection_header" == 'Connection: keep-alive' ]]
content_type=$(curl --silent --head "${base_url}/style.css" | tr -d '\r' | grep '^Content-Type:')
[[ "$content_type" == 'Content-Type: text/css; charset=utf-8' ]]

curl --silent --fail "${base_url}/large.bin" --output "$download_file"
[[ "$(wc -c < "$download_file" | tr -d ' ')" == 2097152 ]]

python3 tests/protocol_test.py "$port"

kill -INT "$server_pid"
wait "$server_pid"
server_pid=""
grep -q 'Shutdown requested; closing active connections.' "$log_file"
grep -q 'request method=GET target=/ status=200' "$log_file"

echo "Aurora-C integration tests passed"
