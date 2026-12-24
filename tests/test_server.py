#!/usr/bin/env python3
import socket
import subprocess
import sys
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


def run(port):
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


def main():
    binary = sys.argv[1] if len(sys.argv) > 1 else "./slatekv"
    port = free_port()
    proc = subprocess.Popen([binary, "-p", str(port)], stderr=subprocess.PIPE)
    try:
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", port), timeout=1).close()
                break
            except OSError:
                time.sleep(0.05)
        run(port)
    finally:
        proc.terminate()
        try:
            rc = proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            rc = None
        err = proc.stderr.read().decode()
    check("clean shutdown", rc == 0)
    if "ERROR: AddressSanitizer" in err or "runtime error:" in err:
        check("no sanitizer reports", False)
        sys.stderr.write(err)
    sys.exit(1 if failures else 0)

if __name__ == "__main__":
    main()
