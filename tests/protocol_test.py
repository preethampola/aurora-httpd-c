#!/usr/bin/env python3
import socket
import sys
import time


HOST = "127.0.0.1"
PORT = int(sys.argv[1])


def read_response(sock, buffered=b""):
    while b"\r\n\r\n" not in buffered:
        chunk = sock.recv(4096)
        if not chunk:
            raise AssertionError("connection closed before response headers")
        buffered += chunk
    headers, buffered = buffered.split(b"\r\n\r\n", 1)
    lines = headers.split(b"\r\n")
    status = int(lines[0].split()[1])
    fields = {}
    for line in lines[1:]:
        name, value = line.split(b":", 1)
        fields[name.strip().lower()] = value.strip()
    length = int(fields.get(b"content-length", b"0"))
    while len(buffered) < length:
        chunk = sock.recv(4096)
        if not chunk:
            raise AssertionError("connection closed before response body")
        buffered += chunk
    body = buffered[:length]
    return status, fields, body, buffered[length:]


def request_once(payload):
    with socket.create_connection((HOST, PORT), timeout=3) as sock:
        sock.sendall(payload)
        status, fields, body, _ = read_response(sock)
        return status, fields, body


with socket.create_connection((HOST, PORT), timeout=3) as sock:
    sock.sendall(
        b"GET /about.html HTTP/1.1\r\nHost: localhost\r\n\r\n"
        b"POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 8\r\n\r\npipeline"
    )
    first = read_response(sock)
    assert first[0] == 200 and b"About Aurora-C" in first[2]
    second = read_response(sock, first[3])
    assert second[0] == 200 and second[2] == b"pipeline"
    assert first[1][b"connection"] == b"keep-alive"

status, _, _ = request_once(
    b"POST /echo HTTP/1.1\r\nHost: localhost\r\n"
    b"Content-Length: 1\r\nContent-Length: 2\r\n\r\nx"
)
assert status == 400

status, _, _ = request_once(
    b"POST /echo HTTP/1.1\r\nHost: localhost\r\n"
    b"Transfer-Encoding: chunked\r\n\r\n0\r\n\r\n"
)
assert status == 501

status, _, _ = request_once(
    b"GET / HTTP/1.1\r\nHost: localhost\r\nX-Large: "
    + b"a" * 8500
    + b"\r\n\r\n"
)
assert status == 431

status, _, _ = request_once(
    b"POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1048577\r\n\r\n"
)
assert status == 413

status, _, _ = request_once(b"GET / HTTP/1.0\r\nHost: localhost\r\n\r\n")
assert status == 400

status, _, _ = request_once(
    b"GET /%2e%2e/etc/passwd HTTP/1.1\r\nHost: localhost\r\n\r\n"
)
assert status == 403

with socket.create_connection((HOST, PORT), timeout=3) as sock:
    sock.sendall(b"GET / HTTP/1.1\r\nHost: localhost\r\n\r\n")
    sock.shutdown(socket.SHUT_WR)
    status, fields, body, _ = read_response(sock)
    assert status == 200 and b"Aurora-C HTTP Server" in body
    assert fields[b"connection"] == b"close"

with socket.create_connection((HOST, PORT), timeout=3) as sock:
    sock.sendall(
        b"GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"
    )
    response = read_response(sock)
    assert response[0] == 200 and response[1][b"connection"] == b"close"
    assert sock.recv(1) == b""

with socket.create_connection((HOST, PORT), timeout=5) as idle_socket:
    time.sleep(3)
    assert idle_socket.recv(1) == b""

print("Raw HTTP protocol tests passed")
