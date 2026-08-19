# Aurora-C HTTP Server

Aurora-C is a high-performance HTTP/1.1 server written from scratch in C17 for
Linux. It combines non-blocking sockets, `epoll`, a bounded POSIX thread pool,
`eventfd` worker notifications, and zero-copy `sendfile` transfers without a
web framework.

This is an independent C implementation. 

## Highlights

- level-triggered Linux `epoll` event loop with non-blocking TCP sockets;
- HTTP/1.1 GET, HEAD, and POST parsing with keep-alive and pipelining;
- bounded `pthread` worker pool and fixed-capacity task ring buffer;
- mutex-protected completion queue with `eventfd` wakeups;
- zero-copy static-file delivery using non-blocking `sendfile`;
- MIME detection, query stripping, percent decoding, and document-root checks;
- raw and percent-encoded `..` traversal prevention;
- header and body limits, duplicate `Content-Length` rejection, and explicit
  rejection of unsupported transfer encodings;
- generation IDs that discard stale worker results after descriptor reuse;
- configurable idle timeout, maximum connection count, worker count, root, and
  access logging;
- graceful SIGINT/SIGTERM shutdown with complete descriptor and heap cleanup;
- strict warnings-as-errors builds, ASan/UBSan, Valgrind, process integration
  tests, concurrent keep-alive stress tests, Docker, and GitHub Actions CI.

## Architecture

```text
HTTP clients
     |
     v
non-blocking sockets
     |
     v
single epoll I/O thread ---- complete request ----> bounded pthread pool
     ^                                                   |
     |                                                   | prepared response
     +-------------- eventfd + completion queue <--------+
     |
     +---- send headers + sendfile body ----> client
```

Only the event-loop thread reads from or writes to client sockets. Workers own
request copies while parsing routes and opening static files, then transfer the
prepared response back through the completion queue. See
[the architecture document](docs/ARCHITECTURE.md) for the ownership and error
model.

## Project layout

| Path | Responsibility |
|---|---|
| `src/server.c` | listener, connection table, `epoll`, partial I/O, timeouts, shutdown |
| `src/http.c` | parser, routing, MIME types, traversal checks, response preparation |
| `src/thread_pool.c` | bounded task ring, `pthread` workers, coordinated shutdown |
| `src/completion_queue.c` | worker-result list and `eventfd` notification |
| `src/buffer.c` | overflow-checked dynamic connection buffer |
| `include/aurora/` | C interfaces for each subsystem |
| `tests/` | unit, raw-protocol, security, sendfile, timeout, and concurrency tests |
| `benchmarks/run_wrk.sh` | reproducible Release benchmark harness |
| `public/` | sample static website |
| `Dockerfile`, `compose.yaml` | non-root container deployment |

## Quick start with Docker

Docker is the only dependency for this path:

```bash
docker compose up --build -d
curl -i http://127.0.0.1:8080/
docker compose down
```

The container runs as an unprivileged user. Compose uses a read-only filesystem,
drops all Linux capabilities, and enables `no-new-privileges`.

## Build locally

Requirements: Linux (or WSL2), GCC/Clang with C17 support, CMake 3.20+, Ninja,
POSIX threads, Python 3, and curl.

Ubuntu 24.04 dependencies:

```bash
sudo apt update
sudo apt install -y build-essential cmake ninja-build curl python3
```

Configure, compile, and test:

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DAURORA_WARNINGS_AS_ERRORS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

## Run

```bash
./build/aurora_httpd_c
```

All options:

```text
--port PORT                 listening port (default: 8080)
--root DIRECTORY            static document root (default: public)
--workers COUNT             worker threads (default: 4)
--idle-timeout SECONDS      keep-alive idle timeout (default: 30)
--max-connections COUNT     simultaneous connection limit (default: 10000)
--quiet                     disable per-request logging
--help                      print usage
```

Example:

```bash
./build/aurora_httpd_c \
  --port 8081 \
  --root public \
  --workers 4 \
  --idle-timeout 30
```

## HTTP behavior

| Request | Result |
|---|---|
| `GET /` | serves `public/index.html` through `sendfile` |
| `GET /about.html?source=demo` | serves a static file after removing the query |
| `HEAD /` | returns GET-equivalent headers without a body |
| `POST /echo` | returns the request body |
| missing resource | `404 Not Found` |
| path traversal | `403 Forbidden` |
| unsupported method | `405 Method Not Allowed` |
| transfer encoding | `501 Not Implemented`, then closes |
| oversized body | `413 Payload Too Large` |
| oversized headers | `431 Request Header Fields Too Large` |
| malformed request | `400 Bad Request`, then closes |

Aurora-C supports multiple sequential or pipelined requests on one HTTP/1.1
connection. A client half-close is handled after its complete request and forces
the corresponding response to close the connection.

## Tests and memory safety

```bash
ctest --test-dir build --output-on-failure
```

The three CTest suites cover parser units and real processes, including:

- GET, HEAD, POST echo, MIME types, query strings, 404 and 405 responses;
- keep-alive and two-request HTTP pipelining;
- duplicate/overflowing `Content-Length`, HTTP/1.0, and chunked requests;
- raw and percent-encoded traversal attempts;
- header/body limits and incomplete requests;
- client half-close and server-side idle timeout;
- a 2 MiB zero-copy static transfer;
- 2,400 mixed requests across 24 concurrent persistent clients;
- graceful signal shutdown and access-log output.

Run AddressSanitizer and UndefinedBehaviorSanitizer:

```bash
cmake -S . -B build-sanitize -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DAURORA_WARNINGS_AS_ERRORS=ON \
  -DAURORA_ENABLE_SANITIZERS=ON
cmake --build build-sanitize
ctest --test-dir build-sanitize --output-on-failure
```

Run Valgrind manually:

```bash
valgrind --leak-check=full --show-leak-kinds=all --track-fds=yes \
  ./build/aurora_httpd_c --port 8082 --workers 2
```

Or run the checked-in smoke workflow, which starts the server, exercises GET
and POST, requests graceful shutdown, and asserts a zero-error summary:

```bash
bash tests/valgrind_smoke.sh ./build-debug/aurora_httpd_c
```

## Benchmark

Install `wrk`, build Release, and run the checked-in harness:

```bash
sudo apt install -y wrk
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release
bash benchmarks/run_wrk.sh ./build-release/aurora_httpd_c 15s
```

Environment variables `AURORA_BENCH_THREADS`, `AURORA_BENCH_CONNECTIONS`, and
`AURORA_BENCH_PORT` customize the run. See
[the benchmark report](docs/BENCHMARK.md) for measured results and limitations.

Measured on the development WSL2 machine with four `wrk` threads and 100
persistent connections:

| Metric | Result |
|---|---:|
| Throughput | 90,801.24 requests/sec |
| Requests completed | 1,463,706 |
| Average latency | 32.51 ms |
| Transfer rate | 51.78 MB/sec |

## Deliberate limitations

Aurora-C implements a focused HTTP/1.1 subset for systems-programming study. It
does not implement TLS, HTTP/2 or HTTP/3, chunked request bodies, range requests,
CGI, or dynamic application routing. It is Linux-specific because it directly
uses `epoll`, `eventfd`, `accept4`, and `sendfile`.

## License

MIT — see [LICENSE](LICENSE).
