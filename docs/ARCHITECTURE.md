# Aurora-C architecture

Aurora-C separates readiness-based network I/O from request preparation. The
design deliberately keeps socket ownership in one thread while using a bounded
pool for filesystem and HTTP work.

## Request lifecycle

1. The non-blocking listening socket becomes readable in `epoll`.
2. The event thread accepts with `accept4(SOCK_NONBLOCK | SOCK_CLOEXEC)` and
   enables `TCP_NODELAY`.
3. `recv` drains currently available bytes into an overflow-checked dynamic
   buffer.
4. Once `\r\n\r\n` and the declared body are present, the event thread validates
   size limits, copies the request into a task, and consumes those bytes from
   the connection buffer.
5. A worker parses/routes the request, validates a static path, and prepares
   either an in-memory response or headers plus an open file descriptor.
6. The worker appends a result to the mutex-protected completion list and writes
   to an `eventfd` counter.
7. `eventfd` wakes the event thread. It compares both file descriptor and
   connection generation ID before accepting the result.
8. The event thread handles partial `send` calls for headers and non-blocking
   `sendfile` calls for static content.
9. A keep-alive connection returns to `EPOLLIN`; a close response releases all
   socket, file, buffer, and response resources.
10. Buffered pipelined bytes are dispatched immediately after the prior response
    finishes.

## Concurrency and ownership

### Event-loop thread

Owns:

- listening and client socket operations;
- the descriptor-indexed connection table;
- input and output buffers;
- `epoll_ctl` registrations;
- partial-write and `sendfile` offsets;
- idle timeout decisions and connection destruction.

### Worker threads

Each accepted task exclusively owns:

- a copied `aurora_http_request`;
- a heap-allocated body;
- temporary routing/path state;
- a prepared response until it is transferred to the completion queue.

Workers never call `send`, `recv`, `epoll_ctl`, or close client sockets.

### Completion queue

Workers append to a singly linked list under `pthread_mutex_t`. An `eventfd`
counter makes the queue visible to `epoll` without polling. Draining detaches the
entire list under the mutex and processes it without holding the lock.

## Stale completion defense

Linux can reuse a recently closed descriptor. A worker may therefore finish
after the original connection has disappeared and a new connection has received
the same integer descriptor. Every connection receives a monotonically
increasing 64-bit generation ID; a completion must match both descriptor and ID.
Otherwise its response memory and optional file descriptor are destroyed.

## Backpressure

- The worker pool has a fixed task capacity of 1,024.
- Submission to a full or stopping pool fails immediately with `503 Service
  Unavailable`.
- `--max-connections` bounds simultaneous connection objects.
- Header and body limits bound each connection buffer.
- Only a ready socket is written; partial output remains attached to the
  connection until a later `EPOLLOUT` event.

## HTTP framing and security boundaries

- Only HTTP/1.1 request lines are accepted.
- Duplicate, malformed, or overflowing `Content-Length` fields are rejected.
- Bodies are capped at 1 MiB and headers at 8 KiB.
- Non-empty `Transfer-Encoding` is rejected with 501 and a forced close,
  preventing ambiguous framing with unsupported chunked requests.
- Request targets are query-stripped and percent-decoded before traversal
  checks.
- Any decoded `..` segment is rejected before filesystem access.
- `realpath` must resolve an existing file below the canonical document root.
- Only regular files are opened and transferred.
- `O_CLOEXEC`, `SOCK_CLOEXEC`, and `EPOLL_CLOEXEC` prevent descriptor leakage
  across a future `exec`.
- `MSG_NOSIGNAL` prevents a disconnected client from terminating the process.

## Shutdown order

SIGINT and SIGTERM handlers only set a `sig_atomic_t` flag. The event loop then:

1. closes every registered client;
2. closes the listener and `epoll` descriptor;
3. marks the worker pool as stopping and joins every worker;
4. destroys any stale completions produced during shutdown;
5. destroys mutexes/condition variables and frees connection-table storage.

The completion queue remains alive until all workers join, so a finishing worker
never writes to a destroyed `eventfd`.

## Complexity

- accept/read/write readiness: proportional to events returned by `epoll`;
- connection lookup: O(1) by descriptor index;
- worker submission/removal: O(1) ring-buffer operations;
- completion append: O(1), drain: O(number of completed responses);
- idle expiry: O(highest tracked descriptor) every 250 ms;
- static path preparation: filesystem-dependent `realpath`, `open`, and `fstat`.

The periodic idle scan is intentionally simple. A production extension could
replace it with a timer wheel or min-heap for very large descriptor spaces.
