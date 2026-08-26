# rkv benchmark

- date: 2026-08-27T02:11:59
- host: jha-pc
- build: release (no sanitizers)
- client: Python (GIL-bound; numbers are a conservative floor)

## Throughput — non-pipelined (50 clients, SET+GET round-trips)

- ops: 100000
- elapsed: 5.39 s
- throughput: 18,537 req/s
- latency avg: 2.667 ms
- latency p50: 2.019 ms
- latency p99: 11.390 ms

## Throughput — pipelined (batch=1000, single connection)

- ops: 200000
- elapsed: 0.24 s
- throughput: 819,591 req/s
- speedup vs non-pipelined: 44.2x

## Connection churn (5000 connect/PING/close)

- rate: 13,514 conns/s
- RSS before: 1.7 MB
- RSS after:  1.7 MB
- RSS delta: +0.0 MB -> stable (no leak)

## Memory footprint

- RSS at start: 1.7 MB
- RSS after throughput test: 1.7 MB
- RSS with 100k string keys: 18.3 MB
