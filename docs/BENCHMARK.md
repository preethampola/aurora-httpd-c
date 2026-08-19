# Aurora-C benchmark

## Method

The checked-in `benchmarks/run_wrk.sh` harness starts a quiet Release server,
waits until it is ready, runs `wrk`, and always terminates the process. The
default workload uses four load-generator threads, 100 persistent connections,
and a 15-second GET `/` run.

```bash
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release
bash benchmarks/run_wrk.sh ./build-release/aurora_httpd_c 15s
```

## Environment

- Ubuntu 24.04 under WSL2
- GCC 13.3.0, C17, CMake Release configuration
- server source and document root on the native WSL ext4 filesystem
- four Aurora-C workers
- four `wrk` threads and 100 persistent connections

## Result

Command:

```bash
bash benchmarks/run_wrk.sh ./build/aurora_httpd_c 15s
```

| Metric | Result |
|---|---:|
| Throughput | 90,801.24 requests/sec |
| Requests completed | 1,463,706 |
| Average latency | 32.51 ms |
| Maximum latency | 1.07 s |
| Transfer rate | 51.78 MB/sec |
| Reported elapsed time | 16.12 s |
| Errors | 0 |

The `wrk` per-thread rate averaged 24.28k requests/sec. Results from a
Windows-mounted `/mnt/c` staging path are intentionally excluded because
cross-filesystem `realpath`, `open`, and `sendfile` overhead measures the WSL
filesystem bridge rather than the server design.

## What the number includes

Each request crosses the complete path:

1. socket readiness in `epoll`;
2. HTTP parsing and bounded worker scheduling;
3. percent/path validation and filesystem metadata access;
4. an `eventfd` completion handoff;
5. response headers through `send`;
6. the HTML body through `sendfile`;
7. keep-alive transition back to `EPOLLIN`.

## Limitations

- This is one local-machine measurement, not a capacity guarantee.
- WSL2, CPU scheduling, filesystem cache state, and background processes affect
  results.
- `wrk` and the server share the same host.
- The benchmark measures a cached static file, not disk-cold throughput or
  internet latency.
- Access logging is disabled because console I/O would measure the terminal as
  much as the server.
