#!/usr/bin/env python3
import os
import signal
import socket
import subprocess
import sys
import tempfile
import time


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def encode(*args):
    out = b"*%d\r\n" % len(args)
    for a in args:
        if isinstance(a, str):
            a = a.encode()
        out += b"$%d\r\n%s\r\n" % (len(a), a)
    return out


class Conn:
    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=10)
        self.rbuf = b""

    def send(self, data):
        self.sock.sendall(data)

    def _fill(self):
        chunk = self.sock.recv(1 << 20)
        if not chunk:
            raise EOFError
        self.rbuf += chunk

    def _line(self):
        while b"\r\n" not in self.rbuf:
            self._fill()
        line, self.rbuf = self.rbuf.split(b"\r\n", 1)
        return line

    def reply(self):
        line = self._line()
        kind, rest = line[:1], line[1:]
        if kind == b"+":
            return rest.decode()
        if kind == b"-":
            return Exception(rest.decode())
        if kind == b":":
            return int(rest)
        if kind == b"$":
            n = int(rest)
            if n < 0:
                return None
            while len(self.rbuf) < n + 2:
                self._fill()
            data, self.rbuf = self.rbuf[:n], self.rbuf[n + 2 :]
            return data
        if kind == b"*":
            return [self.reply() for _ in range(int(rest))]
        raise ValueError("bad reply %r" % line)

    def cmd(self, *args):
        self.send(encode(*args))
        return self.reply()

    def closed(self):
        try:
            self.sock.settimeout(5)
            return self.sock.recv(1) == b""
        except ConnectionResetError:
            return True

failures = 0


def check(name, cond):
    global failures
    print("%s %s" % ("ok  " if cond else "FAIL", name))
    if not cond:
        failures += 1


def test_basics(port):
    c = Conn(port)
    check("ping", c.cmd("PING") == "PONG")
    check("ping with message", c.cmd("ping", "hi") == b"hi")
    check("get missing", c.cmd("GET", "nope") is None)
    check("set", c.cmd("SET", "k", "v") == "OK")
    check("get", c.cmd("GET", "k") == b"v")
    check("exists", c.cmd("EXISTS", "k", "nope", "k") == 2)
    check("dbsize", c.cmd("DBSIZE") == 1)
    check("del", c.cmd("DEL", "k", "nope") == 1)
    check("wrong arity", isinstance(c.cmd("GET"), Exception))
    check("unknown command", "unknown command" in str(c.cmd("FROB", "x")))

    blob = bytes(range(256)) * 40000
    check("large binary value", c.cmd("SET", "big", blob) == "OK" and c.cmd("GET", "big") == blob)

    c.send(b"".join(encode("GET", "big") for _ in range(30)))
    time.sleep(0.5)
    check("slow reader gets every reply", all(c.reply() == blob for _ in range(30)))

    c.send(b"".join(encode("SET", "p%d" % i, str(i)) for i in range(1000)))
    check("pipelined sets", all(c.reply() == "OK" for _ in range(1000)))
    c.send(b"".join(encode("GET", "p%d" % i) for i in range(1000)))
    check("pipelined gets", all(c.reply() == str(i).encode() for i in range(1000)))

    c.send(encode("SET", "split", "value"))
    check("request split across writes", c.reply() == "OK")
    raw = encode("GET", "split")
    for b in raw:
        c.send(bytes([b]))
        time.sleep(0.001)
    check("byte-at-a-time request", c.reply() == b"value")

    c.send(b"ping\r\n")
    check("inline command", c.reply() == "PONG")

    others = [Conn(port) for _ in range(50)]
    for i, o in enumerate(others):
        o.send(encode("SET", "c%d" % i, "x"))
    check("many clients", all(o.reply() == "OK" for o in others))
    check("many clients visible", c.cmd("EXISTS", *["c%d" % i for i in range(50)]) == 50)

    bad = Conn(port)
    bad.send(b"*1\r\n$abc\r\n")
    check("protocol error reply", "Protocol error" in str(bad.reply()))
    check("protocol error closes", bad.closed())

    q = Conn(port)
    check("quit", q.cmd("QUIT") == "OK" and q.closed())

    check("server still serving", c.cmd("PING") == "PONG")
    check("flushall", c.cmd("FLUSHALL") == "OK" and c.cmd("DBSIZE") == 0)


def test_strings(c):
    check("set nx on missing", c.cmd("SET", "nx", "1", "NX") == "OK")
    check("set nx on existing", c.cmd("SET", "nx", "2", "NX") is None and c.cmd("GET", "nx") == b"1")
    check("set xx on missing", c.cmd("SET", "xx", "1", "XX") is None and c.cmd("EXISTS", "xx") == 0)
    check("set get", c.cmd("SET", "nx", "3", "GET") == b"1" and c.cmd("GET", "nx") == b"3")
    check("set syntax error", "syntax" in str(c.cmd("SET", "a", "b", "BOGUS")))
    check("set nx and xx", "syntax" in str(c.cmd("SET", "a", "b", "NX", "XX")))
    check("incr new key", c.cmd("INCR", "n") == 1)
    check("incrby", c.cmd("INCRBY", "n", "41") == 42)
    check("decrby", c.cmd("DECRBY", "n", "50") == -8)
    check("decr", c.cmd("DECR", "n") == -9)
    c.cmd("SET", "n", "9223372036854775807")
    check("incr overflow", "overflow" in str(c.cmd("INCR", "n")))
    c.cmd("SET", "s", "abc")
    check("incr non-integer", "not an integer" in str(c.cmd("INCR", "s")))
    check("incr padded integer", "not an integer" in str(c.cmd("INCRBY", "s", " 1")))
    check("append", c.cmd("APPEND", "s", "def") == 6 and c.cmd("GET", "s") == b"abcdef")
    check("append new key", c.cmd("APPEND", "s2", "x") == 1)
    check("strlen", c.cmd("STRLEN", "s") == 6 and c.cmd("STRLEN", "missing") == 0)
    check("mset", c.cmd("MSET", "m1", "a", "m2", "b") == "OK")
    check("mset odd args", isinstance(c.cmd("MSET", "m1", "a", "m2"), Exception))
    check("mget", c.cmd("MGET", "m1", "missing", "m2") == [b"a", None, b"b"])
    check("getdel", c.cmd("GETDEL", "m1") == b"a" and c.cmd("EXISTS", "m1") == 0)
    check("type", c.cmd("TYPE", "m2") == "string" and c.cmd("TYPE", "m1") == "none")
    check("rename", c.cmd("RENAME", "m2", "m3") == "OK" and c.cmd("GET", "m3") == b"b"
          and c.cmd("EXISTS", "m2") == 0)
    check("rename missing", "no such key" in str(c.cmd("RENAME", "m2", "x")))
    c.cmd("FLUSHALL")
    c.cmd("MSET", "user:1", "a", "user:2", "b", "user:10", "c", "post:1", "d")
    check("keys pattern", sorted(c.cmd("KEYS", "user:?")) == [b"user:1", b"user:2"])
    check("keys star", len(c.cmd("KEYS", "*")) == 4)
    check("keys class", sorted(c.cmd("KEYS", "[pu]*:1")) == [b"post:1", b"user:1"])
    info = c.cmd("INFO").decode()
    check("info", "slatekv_version:" in info and "db0:keys=4" in info)
    c.cmd("FLUSHALL")


def test_expiry(c):
    c.cmd("SET", "k", "v")
    check("ttl without expiry", c.cmd("TTL", "k") == -1)
    check("ttl missing key", c.cmd("TTL", "nope") == -2)
    check("expire", c.cmd("EXPIRE", "k", "100") == 1)
    check("ttl", 99 <= c.cmd("TTL", "k") <= 100)
    check("pttl", 99000 <= c.cmd("PTTL", "k") <= 100000)
    check("persist", c.cmd("PERSIST", "k") == 1 and c.cmd("TTL", "k") == -1)
    check("persist without expiry", c.cmd("PERSIST", "k") == 0)
    check("expire missing", c.cmd("EXPIRE", "nope", "10") == 0)
    check("expire in the past deletes", c.cmd("EXPIRE", "k", "-1") == 1 and c.cmd("EXISTS", "k") == 0)
    check("expire overflow", "invalid expire" in str(c.cmd("EXPIRE", "k2", "9223372036854775807")))
    check("set ex 0 rejected", "invalid expire" in str(c.cmd("SET", "k", "v", "EX", "0")))

    c.cmd("SET", "short", "v", "PX", "100")
    check("set px", c.cmd("GET", "short") == b"v")
    time.sleep(0.25)
    check("lazy expiry on read", c.cmd("GET", "short") is None)

    c.cmd("SET", "keep", "1", "EX", "100")
    c.cmd("INCR", "keep")
    check("incr keeps ttl", c.cmd("TTL", "keep") > 0)
    c.cmd("SET", "keep", "x")
    check("plain set clears ttl", c.cmd("TTL", "keep") == -1)
    c.cmd("EXPIRE", "keep", "100")
    c.cmd("SET", "keep", "y", "KEEPTTL")
    check("set keepttl", c.cmd("TTL", "keep") > 0)

    c.cmd("FLUSHALL")
    c.send(b"".join(encode("SET", "t%d" % i, "v", "PX", "50") for i in range(2000)))
    for _ in range(2000):
        c.reply()
    time.sleep(1.0)
    check("active expiry", c.cmd("DBSIZE") == 0)
    stats = dict(l.split(":", 1) for l in c.cmd("INFO").decode().split("\r\n") if ":" in l)
    check("expired_keys counted", int(stats["expired_keys"]) >= 2000)


class Server:
    def __init__(self, binary, *args):
        self.binary = binary
        self.port = free_port()
        self.log = tempfile.TemporaryFile()
        self.proc = subprocess.Popen([binary, "-p", str(self.port), *args], stderr=self.log)
        for _ in range(200):
            if self.proc.poll() is not None:
                break
            try:
                socket.create_connection(("127.0.0.1", self.port), timeout=1).close()
                break
            except OSError:
                time.sleep(0.05)

    def conn(self):
        return Conn(self.port)

    def stop(self, sig=signal.SIGTERM):
        if self.proc.poll() is None:
            self.proc.send_signal(sig)
        try:
            rc = self.proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            rc = None
        self.log.seek(0)
        out = self.log.read().decode(errors="replace")
        if "ERROR: AddressSanitizer" in out or "runtime error:" in out:
            check("no sanitizer reports", False)
            sys.stderr.write(out)
        return rc, out


def test_persistence(binary, tmp):
    path = os.path.join(tmp, "data.aof")

    s = Server(binary, "-a", path)
    c = s.conn()
    c.cmd("SET", "a", "1")
    c.cmd("SET", "gone", "x")
    c.cmd("DEL", "gone")
    c.cmd("INCRBY", "counter", "5")
    c.cmd("APPEND", "a", "23")
    c.cmd("SET", "ttl", "v", "EX", "1000")
    c.cmd("SET", "dying", "v", "PX", "300")
    c.cmd("MSET", "m1", "x", "m2", "y")
    c.cmd("RENAME", "m2", "m3")
    c.cmd("SET", "bin", bytes(range(256)))
    check("clean shutdown with aof", s.stop()[0] == 0)

    time.sleep(0.4)
    s = Server(binary, "-a", path)
    c = s.conn()
    check("restart keeps values", c.cmd("GET", "a") == b"123" and c.cmd("GET", "counter") == b"5")
    check("restart keeps deletes", c.cmd("EXISTS", "gone", "m2") == 0 and c.cmd("GET", "m3") == b"y")
    check("restart keeps binary", c.cmd("GET", "bin") == bytes(range(256)))
    check("restart keeps absolute ttl", 990 <= c.cmd("TTL", "ttl") <= 1000)
    check("key expired while down", c.cmd("GET", "dying") is None)
    s.stop()

    with open(path, "ab") as f:
        f.write(b"*3\r\n$3\r\nSET\r\n$4\r\nhalf")
    s = Server(binary, "-a", path)
    c = s.conn()
    check("truncated tail is recovered", c.cmd("GET", "a") == b"123" and c.cmd("EXISTS", "half") == 0)
    check("can write after recovery", c.cmd("SET", "after", "ok") == "OK")
    _, log = s.stop()
    check("truncation is logged", "incomplete command" in log)
    s = Server(binary, "-a", path)
    check("file is clean after truncation", s.conn().cmd("GET", "after") == b"ok")
    s.stop()

    with open(path, "rb") as f:
        good = f.read()
    with open(path, "wb") as f:
        f.write(b"*2\r\n$3\r\nGET\r\nbroken\r\n" + good)
    s = Server(binary, "-a", path)
    rc, log = s.stop()
    check("corrupted file refuses to start", rc == 1 and "corrupted" in log)
    with open(path, "wb") as f:
        f.write(good)


def test_rewrite(binary, tmp):
    path = os.path.join(tmp, "rewrite.aof")
    s = Server(binary, "-a", path)
    c = s.conn()
    for _ in range(20):
        c.send(b"".join(encode("INCR", "k%d" % i) for i in range(500)))
        for _ in range(500):
            c.reply()
    c.cmd("SET", "ttl", "v", "EX", "1000")
    c.cmd("SET", "dead", "v", "PX", "1")
    time.sleep(0.05)
    size_before = os.path.getsize(path)

    check("bgrewriteaof", "started" in c.cmd("BGREWRITEAOF"))
    for i in range(300):
        c.cmd("SET", "during%d" % i, str(i))
    for _ in range(100):
        if "aof_rewrite_in_progress:0" in c.cmd("INFO").decode():
            break
        time.sleep(0.05)
    info = c.cmd("INFO").decode()
    check("rewrite finished ok", "aof_last_rewrite_status:ok" in info)
    check("rewrite shrinks the file", os.path.getsize(path) < size_before / 5)
    c.cmd("SET", "after", "1")
    s.stop()

    s = Server(binary, "-a", path)
    c = s.conn()
    check("data intact after rewrite", c.cmd("GET", "k7") == b"20" and c.cmd("GET", "after") == b"1")
    check("writes during rewrite kept", c.cmd("GET", "during299") == b"299")
    check("ttl kept by rewrite", c.cmd("TTL", "ttl") > 900 and c.cmd("EXISTS", "dead") == 0)
    check("rewrite key count", c.cmd("DBSIZE") == 500 + 300 + 2)
    s.stop()


def test_fsync_always(binary, tmp):
    path = os.path.join(tmp, "always.aof")
    s = Server(binary, "-a", path, "-f", "always")
    c = s.conn()
    for i in range(200):
        c.cmd("SET", "k%d" % i, str(i))
    s.stop(signal.SIGKILL)
    s = Server(binary, "-a", path)
    c = s.conn()
    check("acknowledged writes survive kill -9", c.cmd("DBSIZE") == 200 and c.cmd("GET", "k199") == b"199")
    s.stop()


def main():
    binary = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./slatekv")
    with tempfile.TemporaryDirectory() as tmp:
        s = Server(binary)
        try:
            test_basics(s.port)
            c = s.conn()
            test_strings(c)
            test_expiry(c)
        finally:
            rc, _ = s.stop()
        check("clean shutdown", rc == 0)
        test_persistence(binary, tmp)
        test_rewrite(binary, tmp)
        test_fsync_always(binary, tmp)
    sys.exit(1 if failures else 0)

if __name__ == "__main__":
    main()
