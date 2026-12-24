"""Usage: server_test.py <path to orderbook_server>"""
import atexit
import os
import re
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time


TOKENS = {"ann": "ann-token-0123456789", "bob": "bob-token-0123456789", "op": "op-token-0123456789 operator"}
directory = tempfile.TemporaryDirectory()
ACCOUNTS = os.path.join(directory.name, "accounts")
with open(os.open(ACCOUNTS, os.O_CREAT | os.O_WRONLY, 0o600), "w") as f:
    f.write("# name trader token\n")
    f.writelines(f"{name} {i} {token}\n" for i, (name, token) in enumerate(TOKENS.items(), 1))


class Server:
    def __init__(self, journal=None):
        args = [sys.argv[1], "--port", "0", "--accounts", ACCOUNTS]
        if journal:
            args += ["--journal", journal, "--snapshot-every", "5000"]
        self.process = subprocess.Popen(args, stdout=subprocess.PIPE, text=True)
        atexit.register(self.process.kill)  # or a failed test would leave it running
        while True:
            line = self.process.stdout.readline()
            assert line, "server did not start"
            if match := re.match(r"listening on 127\.0\.0\.1:(\d+)", line):
                self.port = int(match[1])
                return

    def connect(self, name=None):
        s = socket.create_connection(("127.0.0.1", self.port), timeout=20)
        client = s, s.makefile("r")
        if name:
            assert ask(client, f"login {name} {TOKENS[name].split()[0]}") [0].startswith("ok logged in, last event ")
        return client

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
    a, b = server.connect("ann"), server.connect("bob")
    a2 = server.connect("ann")
    assert ask(a, "limit X 1 sell 100 5") == ["ok filled=0 resting=5"]
    assert ask(b, "limit X 2 buy 100 3") == ["ok filled=3 resting=0"]
    assert b[1].readline() == "* 1 fill X 2 3 @ 100\n"
    for session in a, a2:  # everyone logged in as ann hears about the fill
        assert session[1].readline() == "* 1 fill X 1 3 @ 100\n"
    assert ask(b, "cancel X 1") == ["rejected: no such order"]
    assert ask(b, "cancel X 1 trader=1") == ["error: bad command"]
    assert ask(a2, "orders X") == ["order 1 sell 100 2", "ok"]
    assert ask(b, "orders X") == ["ok"]
    assert ask(b, "book X") == ["ask       100           2  (1)", "ok"]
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

    for attempt in "book X", "login ann wrong", "login ann", f"login eve {TOKENS['ann']}":
        stranger = server.connect()
        stranger[0].sendall(attempt.encode() + b"\nbook X\n")
        assert stranger[1].read() == "error: login failed\n", attempt

    a, b = server.connect("ann"), server.connect("bob")  # both were closed above
    # Only the operator can run an auction, and everyone hears about their fills.
    assert ask(b, "auction Y") == ["rejected: only an operator can run auctions"]
    operator = server.connect("op")
    assert ask(operator, "auction Y") == ["ok auction open"]
    assert ask(a, "limit Y 1 buy 105 5") == ["ok filled=0 resting=5"]
    assert ask(b, "limit Y 2 sell 101 5") == ["ok filled=0 resting=5"]
    assert ask(operator, "uncross Y 103") == ["ok price=103 volume=5 imbalance=0"]
    for session in a, a2:
        assert session[1].readline() == "* 2 fill Y 1 5 @ 103\n"
    assert b[1].readline() == "* 2 fill Y 2 5 @ 103\n"

    # A trader who was away can catch up.
    late = socket.create_connection(("127.0.0.1", server.port), timeout=20)
    late = late, late.makefile("r")
    assert ask(late, f"login ann {TOKENS['ann']}") == ["ok logged in, last event 2"]
    late[0].sendall(b"events 1\n")
    assert [late[1].readline() for _ in range(2)] == ["* 2 fill Y 1 5 @ 103\n", "ok\n"]

    # Connections that never log in must not use up all the places for long.
    idle = [server.connect() for _ in range(256)]
    started = time.monotonic()
    assert ask(server.connect("ann"), "book X")[-1] == "ok"
    assert time.monotonic() - started < 10
    for connection, reader in idle:
        connection.close()

    # A client that never reads must not hold up the others.
    lazy, _ = server.connect("bob")
    lazy.setblocking(False)
    try:
        for _ in range(2000):
            lazy.send(b"book X\n" * 1000)
    except BlockingIOError:
        pass
    assert ask(server.connect("ann"), "book X")[-1] == "ok"
    assert server.stop() == 0


def test_kill_keeps_acknowledged_orders():
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as directory:
        journal = os.path.join(directory, "journal")
        next_id = 1
        acknowledged = 0
        for round_number in range(8):
            server = Server(journal)
            client = server.connect("ann")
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
        assert os.path.exists(journal + ".snapshot") or acknowledged < 5000
        print(f"{acknowledged} acknowledged orders survived 8 kills")


def test_accounts_file_must_be_private():
    os.chmod(ACCOUNTS, 0o644)
    code = subprocess.run([sys.argv[1], "--port", "0", "--accounts", ACCOUNTS], stderr=subprocess.DEVNULL).returncode
    os.chmod(ACCOUNTS, 0o600)
    assert code == 1


test_accounts_file_must_be_private()
test_clients()
test_kill_keeps_acknowledged_orders()
print("server tests passed")
