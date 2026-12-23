"""Usage: server_test.py <path to orderbook_server>"""
import os
import re
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time


class Server:
    def __init__(self, journal=None):
        args = [sys.argv[1], "--port", "0"] + (["--journal", journal] if journal else [])
        self.process = subprocess.Popen(args, stdout=subprocess.PIPE, text=True)
        while True:
            line = self.process.stdout.readline()
            assert line, "server did not start"
            if match := re.match(r"listening on 127\.0\.0\.1:(\d+)", line):
                self.port = int(match[1])
                return

    def connect(self):
        s = socket.create_connection(("127.0.0.1", self.port), timeout=20)
        return s, s.makefile("r")

    def stop(self, sig=signal.SIGTERM):
        self.process.send_signal(sig)
        code = self.process.wait(timeout=20)
        self.process.stdout.close()
        return code


def reply(reader):
    """Reads one whole reply."""
    lines = []
    while True:
        line = reader.readline()
        assert line, f"connection closed after {lines}"
        lines.append(line.rstrip("\n"))
        if line.startswith(("ok", "rejected:", "error:")):
            return lines


def ask(client, command):
    client[0].sendall(command.encode() + b"\n")
    return reply(client[1])


def test_clients():
    server = Server()
    a, b = server.connect(), server.connect()
    assert ask(a, "limit X 1 sell 100 5") == ["ok filled=0 resting=5"]
    assert ask(b, "limit X 2 buy 100 3") == ["trade 3 @ 100 (maker 1, taker 2)", "ok filled=3 resting=0"]
    assert ask(a, "nonsense") == ["error: bad command"]

    for byte in b"cancel X 1\n":  # one byte per packet
        a[0].sendall(bytes([byte]))
        time.sleep(0.001)
    assert reply(a[1]) == ["ok cancelled"]

    # Many commands at once, then a half-close: every reply must still arrive.
    b[0].sendall(b"".join(b"limit X %d buy 50 1\n" % i for i in range(10, 5010)))
    b[0].shutdown(socket.SHUT_WR)
    assert b[1].read().count("ok filled=0 resting=1\n") == 5000

    a[0].sendall(b"x" * 10_000)
    assert reply(a[1]) == ["error: line too long"]

    # A client that never reads must not hold up the others.
    lazy, _ = server.connect()
    lazy.setblocking(False)
    try:
        for _ in range(2000):
            lazy.send(b"book X\n" * 1000)
    except BlockingIOError:
        pass
    assert ask(server.connect(), "book X")[-1] == "ok"
    assert server.stop() == 0


def test_kill_keeps_acknowledged_orders():
    with tempfile.TemporaryDirectory() as directory:
        journal = os.path.join(directory, "journal")
        next_id = 1
        acknowledged = 0
        for round_number in range(8):
            server = Server(journal)
            client = server.connect()
            book = ask(client, "book X")
            stored = 0 if "rejected" in book[0] else int(book[0].split()[2])
            assert acknowledged <= stored < next_id, (acknowledged, stored, next_id)
            acknowledged = stored

            threading.Timer(0.03 + 0.02 * round_number, server.process.kill).start()
            try:
                while True:
                    batch = range(next_id, next_id + 20)
                    next_id += 20
                    client[0].sendall(b"".join(b"limit X %d buy 100 1\n" % i for i in batch))
                    for _ in batch:
                        assert reply(client[1])[-1] == "ok filled=0 resting=1"
                        acknowledged += 1
            except (OSError, AssertionError) as error:
                if isinstance(error, AssertionError) and "connection closed" not in str(error):
                    raise
            server.process.wait()
            server.process.stdout.close()
        assert acknowledged > 100
        print(f"{acknowledged} acknowledged orders survived 8 kills")


test_clients()
test_kill_keeps_acknowledged_orders()
print("server tests passed")
