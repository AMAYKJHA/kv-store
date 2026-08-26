# rkv — progress tracker

Phased status of the `rkv` build. Each phase maps to [`PLAN.md`](PLAN.md).
Use this file to record what is complete, what is in progress, and blockers.

Legend: `[-]` not started / `[~]` in progress / `[x]` complete

---

## Phase 0 — Baseline, first commit, test wiring

- [x] Initial git commit of scaffold + revised docs
- [x] Confirm `build/` and `bin/` are ignored
- [-] Add `tests/test_smoke.c`
- [-] Makefile targets: `make integration`, `make bench`

**Status:** [-]

---

## Phase 1 — `util/`: buffers, strings, clock, logging, alloc

- [x] `util/alloc.c` — checked malloc/realloc/free
- [x] `util/buf.c` — init, ensure, append, consume, free
- [x] `util/str.c` — binary-safe strings + int64 parse/format
- [x] `util/clock.c` — monotonic `now_ms()` + injectable test clock
- [x] `util/log.c` — leveled logging
- [x] `tests/test_str.c`
- [x] `tests/test_buf.c`

**Status:** [x]

---

## Phase 2 — `store/`: hash table + tagged values

- [x] `store/dict.c`
- [x] `store/store.c`
- [x] `tests/test_dict.c`

**Status:** [x]

Notes: hash seed stubbed to 0 (no flood protection yet); `test_store.c`
not written (store-layer ownership untested).

---

## Phase 3 — `resp/`: RESP2 parser + writer

- [x] `resp/reader.c`
- [x] `resp/writer.c`
- [x] `tests/test_resp.c`

**Status:** [x]

Notes: `resp_parse` fills a caller-owned `resp_request` (fixed `argv[MAX_ARGS]`)
instead of the `rkv_slice **argv` sketched in `DESIGN.md`, which would have
required either an allocation or file-scope state. `argv` slices are
`rkv_slice`, a typedef of `rkv_str`, so store calls need no cast.
`MAX_OUTPUT_BUF` is enforced inside the writer via `rkv_buf_append`; the
connection layer still needs its own check in Phase 4. Empty (`*0`) and nil
(`*-1`) arrays from a client are protocol errors rather than silently skipped.

---

## Phase 4 — `net/` + event loop: echo server

- [x] `net/socket.c` — non-blocking listener, accept-until-EAGAIN, epoll wrappers
- [x] `net/connection.c` — conn lifecycle, partial read/write, EPOLLOUT arm/disarm
- [x] `server/server.c` — level-triggered epoll loop, cron tick, signalfd shutdown
- [x] Echo server wired to `main.c`

**Status:** [x]

Notes: acceptance verified over real TCP (basic echo, request fragmented
across segments, 200 concurrent clients, connection churn with no fd leak,
idle with 0% CPU, clean SIGTERM shutdown ASan/LSan-clean). Fixed an EOF bug:
`on_readable` set a flag on `read()==0` but never closed the conn, so a
peer-closed (persistently-readable under LT epoll) fd busy-spun the loop at
100% CPU and leaked until shutdown; now it flushes-then-closes or closes
immediately. Still open: `SET`/`GET` etc. are Phase 5 (loop still echoes).
Minor: epoll tags listen/signal via `data.fd` and conns via `data.ptr` (union)
— works, but tagging everything through `data.ptr` would be cleaner.

---

## Phase 5 — `server/command.c`: dispatch + core commands

- [x] Command table + dispatch (case-insensitive names, arity + unknown errors)
- [x] Handlers: `PING`, `ECHO`, `SET`, `GET`, `DEL`, `EXISTS`, `INCR`, `DECR`, `KEYS`, `DBSIZE`, `FLUSHDB`, `COMMAND`, `QUIT`
- [x] `tests/test_command.c`

**Status:** [x]

Notes: echo path in `connection.c` replaced with parse -> dispatch. Dispatch
lives in `command.c` and runs against a `store` held on `server_t`; the loop
consumes every complete frame per read. `KEYS` supports `*`/`?`/`[...]`/`\`
globbing via `store_iterate` (added). `INCR`/`DECR` do strict parse and
over/underflow checks per DESIGN. Verified against real `redis-cli 7.0.15`
(SET/GET/DEL/INCR/KEYS/PING, pipelining, error replies) and ASan/LSan-clean.
TTL fields on values are ignored until Phase 6.

---

## Phase 6 — TTL / expiry

- [x] Lazy expiry in lookups (GET/EXISTS/DEL/INCR/DECR/TTL/KEYS treat expired as absent)
- [x] Bounded active-expiry cron (random sample, resample on >25% expired, capped rounds)
- [x] Commands: `EXPIRE`, `TTL`, `PERSIST`
- [x] `tests/test_ttl.c`

**Status:** [x]

Notes: expiry lives in the store. `expire_at == -1` (RKV_EXPIRE_NONE) means no
TTL; real expiries are absolute monotonic-ms via the injectable `rkv_now_ms`.
Lazy deletion happens inside `store_get`/`store_del`. Active sweep is
`store_active_expire` (xorshift sampler over `dict_random_pair`), wired into the
cron tick; work per tick is bounded so the loop never stalls. `SET` clears any
TTL, `INCR`/`DECR` preserve it. `TTL` rounds to nearest second; `EXPIRE`
seconds<=0 deletes and returns 1. Tests use the mock clock (no sleeps);
verified live against redis-cli and ASan/LSan-clean.

---

## Phase 7 — `cli.c`: thin client

- [x] `src/cli.c`

**Status:** [x]

Notes: interactive REPL (prompt suppressed when stdin is not a tty, so it
pipes cleanly). Reuses the RESP writer to build request arrays; replies are
decoded by a small buffered reader in cli.c (the resp reader only frames
requests). Prints redis-cli-style output (+status, (error), (integer), "bulk",
(nil), enumerated arrays). `-h host` / `-p port` flags; `quit`/`exit` exit
locally. Verified running SET/GET/EXPIRE/TTL/KEYS/INCR against rkv-server,
ASan-clean.

---

## Phase 8 — Integration tests over real TCP

- [x] Python harness in `tests/integration/`
- [x] `make integration` target

**Status:** [x]

Notes: `tests/integration/test_integration.py` spawns the real server on an
ephemeral port (added `-h`/`-p` flags to `main.c`) and drives it over sockets:
concurrent clients, fragmented request, pipelining, large KEYS reply drained,
mid-request disconnects, malformed RESP -> error + close, large-but-legal 8 MiB
value, oversized bulk header rejected without allocating, output backpressure,
and TTL. The server runs under ASan/UBSan, so a clean SIGTERM exit also proves
no leaks. `make integration` builds the debug server and runs the suite.

Fixed a backpressure bug this surfaced: the RESP writer capped every append at
MAX_OUTPUT_BUF, so `out` never *exceeded* it and the connection's close check
never fired -- a flooding client that never read had replies silently dropped
and its connection left open. The writer no longer caps; `process_input` now
enforces MAX_OUTPUT_BUF per command and drops the client once its queued
output passes the limit.

---

## Phase 9 — Load / benchmark scripts

- [x] `tests/bench/` scripts
- [x] `make bench` target

**Status:** [x]

Notes: `tests/bench/bench.py` measures non-pipelined throughput + latency
(avg/p50/p99), pipelined throughput, connection-churn rate, and RSS (footprint
and stability across churn). `make bench` (re)builds the release server first
(sanitizers skew perf) and writes a report to `docs/BENCHMARKS.md`. The Python
client is GIL-bound, so the non-pipelined number is a floor; pipelining shows
the server's real capacity. RSS is flat across churn (no fd/mem leak).

---

## Notes / blockers

- 2026-08-13: Project scaffold created; `DESIGN.md` and `PLAN.md` in place.