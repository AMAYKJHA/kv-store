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

- [-] `net/socket.c`
- [-] `server/connection.c`
- [-] `server/server.c`
- [-] Echo server wired to `main.c`

**Status:** [-]

---

## Phase 5 — `server/command.c`: dispatch + core commands

- [-] Command table + dispatch
- [-] Handlers: `PING`, `ECHO`, `SET`, `GET`, `DEL`, `EXISTS`, `INCR`, `DECR`, `KEYS`, `DBSIZE`, `FLUSHDB`, `COMMAND`, `QUIT`
- [-] `tests/test_command.c`

**Status:** [-]

---

## Phase 6 — TTL / expiry

- [-] Lazy expiry in lookups
- [-] Bounded active-expiry cron
- [-] Commands: `EXPIRE`, `TTL`, `PERSIST`
- [-] `tests/test_ttl.c`

**Status:** [-]

---

## Phase 7 — `cli.c`: thin client

- [-] `src/cli.c`

**Status:** [-]

---

## Phase 8 — Integration tests over real TCP

- [-] Python harness in `tests/integration/`
- [-] `make integration` target

**Status:** [-]

---

## Phase 9 — Load / benchmark scripts

- [-] `tests/bench/` scripts
- [-] `make bench` target

**Status:** [-]

---

## Notes / blockers

- 2026-08-13: Project scaffold created; `DESIGN.md` and `PLAN.md` in place.