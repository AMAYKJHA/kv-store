#!/usr/bin/env python3
"""Integration tests: drive the real rkv-server over TCP on an ephemeral port.

Covers partial reads, pipelining, large replies, disconnects, malformed input,
protocol limits, output backpressure, and TTL through the running server. The
server is built with ASan/UBSan (the default make target), so a clean shutdown
here also proves it is leak-free.

Run via `make integration`.
"""
import os
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SERVER = os.path.join(ROOT, "bin", "rkv-server")

MAX_BULK_SIZE = 32 * 1024 * 1024
MAX_OUTPUT_BUF = 64 * 1024 * 1024


# ---------------------------------------------------------------------------
# RESP helpers
# ---------------------------------------------------------------------------
def encode(*args):
    out = b"*%d\r\n" % len(args)
    for a in args:
        if isinstance(a, str):
            a = a.encode()
        out += b"$%d\r\n" % len(a) + a + b"\r\n"
    return out


def read_reply(f):
    """Parse one RESP reply from a buffered reader. Returns a tuple tagged by
    type, or None at end of stream."""
    line = f.readline()
    if not line:
        return None
    t, body = line[:1], line[1:-2]
    if t == b"+":
        return ("status", body)
    if t == b"-":
        return ("error", body)
    if t == b":":
        return ("int", int(body))
    if t == b"$":
        n = int(body)
        if n < 0:
            return ("bulk", None)
        data = f.read(n)
        f.read(2)  # trailing CRLF
        return ("bulk", data)
    if t == b"*":
        n = int(body)
        if n < 0:
            return ("array", None)
        return ("array", [read_reply(f) for _ in range(n)])
    raise AssertionError("bad reply byte: %r" % t)


class Conn:
    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.f = self.sock.makefile("rb")

    def cmd(self, *args):
        self.sock.sendall(encode(*args))
        return read_reply(self.f)

    def send(self, data):
        self.sock.sendall(data)

    def reply(self):
        return read_reply(self.f)

    def close(self):
        try:
            self.f.close()
            self.sock.close()
        except OSError:
            pass


# ---------------------------------------------------------------------------
# test registry
# ---------------------------------------------------------------------------
TESTS = []


def test(fn):
    TESTS.append(fn)
    return fn


PORT = 0  # set by main


@test
def test_concurrent_clients():
    """Many clients, each on its own connection, SET then GET their own key."""
    n = 100
    errors = []
    lock = threading.Lock()

    def worker(i):
        try:
            c = Conn(PORT)
            key, val = f"k{i}", f"v{i}"
            assert c.cmd("SET", key, val) == ("status", b"OK")
            assert c.cmd("GET", key) == ("bulk", val.encode())
            c.close()
        except Exception as e:  # noqa: BLE001
            with lock:
                errors.append((i, repr(e)))

    threads = [threading.Thread(target=worker, args=(i,)) for i in range(n)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    assert not errors, f"{len(errors)} client(s) failed: {errors[:3]}"


@test
def test_fragmented_request():
    """A command split across several send()s with pauses still parses once."""
    c = Conn(PORT)
    frame = encode("SET", "frag", "value123")
    for b in (frame[i:i + 3] for i in range(0, len(frame), 3)):
        c.send(b)
        time.sleep(0.01)
    assert c.reply() == ("status", b"OK")
    assert c.cmd("GET", "frag") == ("bulk", b"value123")
    c.close()


@test
def test_pipelining():
    """Many commands in one send() return all replies, in order."""
    c = Conn(PORT)
    batch = (encode("SET", "p", "1") + encode("INCR", "p") + encode("INCR", "p")
             + encode("GET", "p") + encode("PING"))
    c.send(batch)
    assert c.reply() == ("status", b"OK")
    assert c.reply() == ("int", 2)
    assert c.reply() == ("int", 3)
    assert c.reply() == ("bulk", b"3")
    assert c.reply() == ("status", b"PONG")
    c.close()


@test
def test_large_reply_drained():
    """A big KEYS reply (many bulk strings) is drained completely and in full."""
    c = Conn(PORT)
    c.cmd("FLUSHDB")
    n = 2000
    for i in range(n):
        assert c.cmd("SET", f"big:{i}", "x") == ("status", b"OK")
    kind, arr = c.cmd("KEYS", "big:*")
    assert kind == "array"
    got = {item[1] for item in arr}
    want = {f"big:{i}".encode() for i in range(n)}
    assert got == want, f"KEYS returned {len(got)}/{n} keys"
    c.cmd("FLUSHDB")
    c.close()


@test
def test_disconnect_midrequest():
    """A client that sends a partial frame then vanishes must not crash or wedge
    the server; other clients keep working."""
    for _ in range(50):
        victim = Conn(PORT)
        victim.send(b"*3\r\n$3\r\nSET\r\n$4\r\nhalf")  # incomplete, then drop
        victim.close()
    survivor = Conn(PORT)
    assert survivor.cmd("PING") == ("status", b"PONG")
    survivor.close()


@test
def test_malformed_closes_connection():
    """Malformed RESP yields an error reply and the server closes the socket."""
    c = Conn(PORT)
    c.send(b"@nonsense\r\n")
    r = c.reply()
    assert r is not None and r[0] == "error", f"expected error, got {r}"
    # The server sets close-after-write; the next read should hit EOF.
    assert c.reply() is None, "server should have closed the connection"
    c.close()
    # server still serves others
    other = Conn(PORT)
    assert other.cmd("PING") == ("status", b"PONG")
    other.close()


@test
def test_large_but_legal_value():
    """A bulk value well under MAX_BULK_SIZE round-trips intact."""
    c = Conn(PORT)
    size = 8 * 1024 * 1024  # 8 MiB, below the 32 MiB cap
    val = os.urandom(size)
    assert c.cmd("SET", "blob", val) == ("status", b"OK")
    kind, data = c.cmd("GET", "blob")
    assert kind == "bulk" and data == val, "large value did not round-trip"
    c.cmd("DEL", "blob")
    c.close()


@test
def test_oversized_bulk_rejected():
    """A bulk header declaring more than MAX_BULK_SIZE is a protocol error and
    is rejected without the server ever allocating for the payload."""
    c = Conn(PORT)
    # declare a bulk length past the cap; send no payload
    c.send(b"*2\r\n$3\r\nSET\r\n$%d\r\n" % (MAX_BULK_SIZE + 1))
    r = c.reply()
    assert r is not None and r[0] == "error", f"expected protocol error, got {r}"
    assert c.reply() is None, "server should have closed after protocol error"
    c.close()
    other = Conn(PORT)
    assert other.cmd("PING") == ("status", b"PONG")
    other.close()


@test
def test_output_backpressure():
    """A client that floods requests for large replies but never reads them must
    be dropped once its output buffer exceeds the limit, while the server keeps
    serving everyone else."""
    setup = Conn(PORT)
    val = b"y" * (1024 * 1024)  # 1 MiB
    assert setup.cmd("SET", "flood", val) == ("status", b"OK")
    setup.close()

    flooder = Conn(PORT)
    # queue far more reply bytes than MAX_OUTPUT_BUF, without reading any
    requests = encode("GET", "flood") * 200  # ~200 MiB of pending replies
    try:
        flooder.send(requests)
    except OSError:
        pass  # server may close mid-send once the cap is hit

    # a control client must stay healthy throughout
    control = Conn(PORT)
    assert control.cmd("PING") == ("status", b"PONG")

    # the flooder must be dropped by the server: draining its socket reaches EOF
    # rather than blocking forever on replies that never come.
    flooder.sock.settimeout(5)
    closed = False
    try:
        while True:
            if not flooder.sock.recv(1 << 20):
                closed = True
                break
    except socket.timeout:
        closed = False
    assert closed, "flooder was not dropped; connection stayed open (backpressure failed)"
    flooder.close()

    assert control.cmd("PING") == ("status", b"PONG")
    control.close()


@test
def test_ttl_through_server():
    """EXPIRE then observe real-time expiry via the running server."""
    c = Conn(PORT)
    assert c.cmd("SET", "temp", "v") == ("status", b"OK")
    assert c.cmd("EXPIRE", "temp", "1") == ("int", 1)
    assert c.cmd("GET", "temp") == ("bulk", b"v")
    ttl = c.cmd("TTL", "temp")
    assert ttl[0] == "int" and ttl[1] >= 0
    time.sleep(1.3)
    assert c.cmd("GET", "temp") == ("bulk", None), "key should have expired"
    assert c.cmd("TTL", "temp") == ("int", -2)
    c.close()


# ---------------------------------------------------------------------------
# harness
# ---------------------------------------------------------------------------
def pick_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def start_server(logfile):
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=1:abort_on_error=0")
    for _ in range(5):
        port = pick_port()
        proc = subprocess.Popen([SERVER, "-p", str(port)], stdout=logfile,
                                stderr=subprocess.STDOUT, env=env)
        for _ in range(100):
            if proc.poll() is not None:
                break  # died (likely bind race); try another port
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                return proc, port
            except OSError:
                time.sleep(0.05)
        proc.kill()
        proc.wait()
    return None, 0


def main():
    global PORT
    if not os.path.exists(SERVER):
        print("bin/rkv-server not found; run `make` first", file=sys.stderr)
        return 1

    log = tempfile.NamedTemporaryFile(prefix="rkv-itest-", suffix=".log", delete=False)
    proc, PORT = start_server(log)
    if proc is None:
        print("failed to start rkv-server", file=sys.stderr)
        return 1
    print(f"server up on 127.0.0.1:{PORT} (pid {proc.pid})")

    passed = 0
    failed = 0
    try:
        for fn in TESTS:
            name = fn.__name__
            try:
                fn()
                print(f"[PASS] {name}")
                passed += 1
            except Exception as e:  # noqa: BLE001
                print(f"[FAIL] {name}: {e}")
                failed += 1
    finally:
        proc.send_signal(signal.SIGTERM)
        try:
            rc = proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            rc = -9
        log.flush()
        log.close()
        out = open(log.name, "rb").read().decode(errors="replace")

    san_bad = any(m in out for m in ("AddressSanitizer", "runtime error:",
                                     "LeakSanitizer", "detected memory leaks"))
    print(f"\nserver exit code: {rc}")
    if rc != 0:
        print("[FAIL] server did not shut down cleanly (exit != 0)")
        failed += 1
    if san_bad:
        print("[FAIL] ASan/UBSan/leak report in server output:")
        print(out[-2000:])
        failed += 1
    else:
        print("[PASS] server clean under ASan/UBSan (no leaks)")

    os.unlink(log.name)
    print(f"\n{passed}/{len(TESTS)} functional tests passed; "
          f"{'OK' if failed == 0 else str(failed) + ' failure(s)'}")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
