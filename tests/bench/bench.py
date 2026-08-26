#!/usr/bin/env python3
"""Load/throughput benchmark for rkv-server.

Measures non-pipelined throughput + latency (avg/p99), pipelined throughput,
connection-churn rate, and RSS (footprint and stability across churn). Drives
the server over raw sockets on an ephemeral port. Writes a short report to
docs/BENCHMARKS.md and prints it.

Run via `make bench` (which builds the release server first; sanitizer builds
skew the numbers badly). The Python client is GIL-bound, so these are a
conservative floor for what the server can actually do.
"""
import os
import signal
import socket
import subprocess
import sys
import threading
import time
from datetime import datetime

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SERVER = os.path.join(ROOT, "bin", "rkv-server")
REPORT = os.path.join(ROOT, "docs", "BENCHMARKS.md")


def encode(*args):
    out = b"*%d\r\n" % len(args)
    for a in args:
        if isinstance(a, str):
            a = a.encode()
        out += b"$%d\r\n" % len(a) + a + b"\r\n"
    return out


def read_reply(f):
    line = f.readline()
    if not line:
        raise ConnectionError("server closed")
    t, body = line[:1], line[1:-2]
    if t in (b"+", b"-", b":"):
        return
    if t == b"$":
        n = int(body)
        if n >= 0:
            f.read(n + 2)
        return
    if t == b"*":
        n = int(body)
        for _ in range(max(n, 0)):
            read_reply(f)
        return
    raise ConnectionError("bad reply byte %r" % t)


def pick_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def start_server():
    for _ in range(5):
        port = pick_port()
        proc = subprocess.Popen([SERVER, "-p", str(port)],
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(100):
            if proc.poll() is not None:
                break
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                return proc, port
            except OSError:
                time.sleep(0.05)
        proc.kill()
        proc.wait()
    raise RuntimeError("could not start server")


def rss_mb(pid):
    with open(f"/proc/{pid}/status") as fh:
        for ln in fh:
            if ln.startswith("VmRSS:"):
                return int(ln.split()[1]) / 1024.0
    return 0.0


def percentile(sorted_vals, p):
    if not sorted_vals:
        return 0.0
    k = int(round((p / 100.0) * (len(sorted_vals) - 1)))
    return sorted_vals[k]


# ---------------------------------------------------------------------------
def bench_throughput(port, nclients, iters):
    """Each client does iters * (SET, GET) round-trips, one at a time."""
    latencies = [[] for _ in range(nclients)]
    barrier = threading.Barrier(nclients + 1)

    def worker(idx):
        c = socket.create_connection(("127.0.0.1", port))
        f = c.makefile("rb")
        lat = latencies[idx]
        setcmd = encode("SET", f"key:{idx}", "value")
        getcmd = encode("GET", f"key:{idx}")
        barrier.wait()
        for _ in range(iters):
            for cmd in (setcmd, getcmd):
                t0 = time.perf_counter()
                c.sendall(cmd)
                read_reply(f)
                lat.append((time.perf_counter() - t0) * 1000.0)
        f.close()
        c.close()

    threads = [threading.Thread(target=worker, args=(i,)) for i in range(nclients)]
    for t in threads:
        t.start()
    barrier.wait()
    t0 = time.perf_counter()
    for t in threads:
        t.join()
    elapsed = time.perf_counter() - t0

    alllat = sorted(v for sub in latencies for v in sub)
    ops = len(alllat)
    return {
        "ops": ops,
        "elapsed": elapsed,
        "rps": ops / elapsed,
        "avg_ms": sum(alllat) / ops,
        "p50_ms": percentile(alllat, 50),
        "p99_ms": percentile(alllat, 99),
    }


def bench_pipelined(port, total, batch):
    """One connection, commands sent in batches without waiting per-command."""
    c = socket.create_connection(("127.0.0.1", port))
    f = c.makefile("rb")
    payload = encode("SET", "pk", "v") * batch
    t0 = time.perf_counter()
    sent = 0
    while sent < total:
        c.sendall(payload)
        for _ in range(batch):
            read_reply(f)
        sent += batch
    elapsed = time.perf_counter() - t0
    f.close()
    c.close()
    return {"ops": sent, "elapsed": elapsed, "rps": sent / elapsed}


def bench_churn(port, cycles):
    """Rapid connect / one command / disconnect, to expose fd or memory leaks."""
    t0 = time.perf_counter()
    for _ in range(cycles):
        c = socket.create_connection(("127.0.0.1", port))
        f = c.makefile("rb")
        c.sendall(encode("PING"))
        read_reply(f)
        f.close()
        c.close()
    elapsed = time.perf_counter() - t0
    return {"cycles": cycles, "elapsed": elapsed, "rate": cycles / elapsed}


def fill_keys(port, n):
    c = socket.create_connection(("127.0.0.1", port))
    f = c.makefile("rb")
    batch = b"".join(encode("SET", f"fill:{i}", "v") for i in range(n))
    c.sendall(batch)
    for _ in range(n):
        read_reply(f)
    f.close()
    c.close()


# ---------------------------------------------------------------------------
def main():
    if not os.path.exists(SERVER):
        print("bin/rkv-server not found; run `make MODE=release server`", file=sys.stderr)
        return 1

    proc, port = start_server()
    pid = proc.pid
    lines = []

    def out(s=""):
        print(s)
        lines.append(s)

    try:
        # warmup
        bench_throughput(port, 8, 200)

        rss_start = rss_mb(pid)
        tp = bench_throughput(port, 50, 1000)
        rss_after_tp = rss_mb(pid)
        pl = bench_pipelined(port, 200000, 1000)

        rss_before_churn = rss_mb(pid)
        churn = bench_churn(port, 5000)
        rss_after_churn = rss_mb(pid)

        fill_keys(port, 100000)
        rss_100k = rss_mb(pid)

        host = os.uname().nodename
        out(f"# rkv benchmark")
        out()
        out(f"- date: {datetime.now().isoformat(timespec='seconds')}")
        out(f"- host: {host}")
        out(f"- build: release (no sanitizers)")
        out(f"- client: Python (GIL-bound; numbers are a conservative floor)")
        out()
        out("## Throughput — non-pipelined (50 clients, SET+GET round-trips)")
        out()
        out(f"- ops: {tp['ops']}")
        out(f"- elapsed: {tp['elapsed']:.2f} s")
        out(f"- throughput: {tp['rps']:,.0f} req/s")
        out(f"- latency avg: {tp['avg_ms']:.3f} ms")
        out(f"- latency p50: {tp['p50_ms']:.3f} ms")
        out(f"- latency p99: {tp['p99_ms']:.3f} ms")
        out()
        out("## Throughput — pipelined (batch=1000, single connection)")
        out()
        out(f"- ops: {pl['ops']}")
        out(f"- elapsed: {pl['elapsed']:.2f} s")
        out(f"- throughput: {pl['rps']:,.0f} req/s")
        out(f"- speedup vs non-pipelined: {pl['rps'] / tp['rps']:.1f}x")
        out()
        out("## Connection churn (5000 connect/PING/close)")
        out()
        out(f"- rate: {churn['rate']:,.0f} conns/s")
        out(f"- RSS before: {rss_before_churn:.1f} MB")
        out(f"- RSS after:  {rss_after_churn:.1f} MB")
        delta = rss_after_churn - rss_before_churn
        verdict = "stable (no leak)" if delta < 1.0 else f"grew {delta:.1f} MB (investigate)"
        out(f"- RSS delta: {delta:+.1f} MB -> {verdict}")
        out()
        out("## Memory footprint")
        out()
        out(f"- RSS at start: {rss_start:.1f} MB")
        out(f"- RSS after throughput test: {rss_after_tp:.1f} MB")
        out(f"- RSS with 100k string keys: {rss_100k:.1f} MB")
    finally:
        proc.send_signal(signal.SIGTERM)
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()

    with open(REPORT, "w") as fh:
        fh.write("\n".join(lines) + "\n")
    print(f"\nreport written to {os.path.relpath(REPORT, ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
