"""Simulates losing power at every step that touches the disk.

Runs orderbook_cli under strace, which records each write, sync and rename.
For each point in that record it builds disks that a power cut there could
leave behind, starts the program on them, and requires that every order whose
reply was sent is still there and that the state is one the exchange was in.

What a cut can lose, following what POSIX promises: data written since the
file's last fsync (a random part of it survives, or it reads as zeros), and
names created, renamed or removed since the directory's last fsync (any of
them, whatever their order, except that changes to one name stay in order).

usage: power_test.py <orderbook_cli> [seed]
"""
import concurrent.futures
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile

CLI = os.path.abspath(sys.argv[1])
rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
QUERIES = ["book A", "orders A", "events 0 trader=1", "events 0 trader=2"]


def random_command():
    n = rng.randrange(20)
    if n == 0:
        return "auction A"
    if n < 3:
        return "uncross A 100"
    if n < 6:
        return f"cancel A {rng.randrange(1, 60)}"
    kind = f"limit A {rng.randrange(1, 60)} {rng.choice(['buy', 'sell'])} {rng.randrange(97, 104)}"
    return f"{kind} {rng.randrange(1, 30)} trader={rng.randrange(1, 4)} display={rng.choice([0, 7])}"


def run(args, commands):
    done = subprocess.run([CLI, *args], input="\n".join(commands) + "\n", capture_output=True, text=True)
    return done.returncode, done.stdout, done.stderr


class Disk:
    """Files as (synced, written) contents, and names as (synced, latest)."""

    def __init__(self):
        self.files = []  # [durable bytes, current bytes]
        self.names = {}  # current name -> file number
        self.durable = {}
        self.pending = []  # name changes since the last directory sync

    def change(self, *step):
        self.pending.append(step)
        self.apply(self.names, step)

    @staticmethod
    def apply(names, step):
        if step[0] == "create":
            names[step[1]] = step[2]
        elif step[0] == "rename":
            names[step[2]] = names.pop(step[1])
        else:
            names.pop(step[1], None)

    def sync_names(self):
        self.durable = dict(self.names)
        self.pending = []

    def after_power_cut(self, choose):
        names = dict(self.durable)
        chance = choose.choice([0, 0.5, 0.9, 1])
        lost = set()  # names whose earlier change is gone, so later ones are too
        for step in self.pending:
            touched = {part for part in step[1:] if isinstance(part, str)}
            if touched & lost or choose.random() > chance:
                lost |= touched
            else:
                self.apply(names, step)
        out = {}
        for name, number in names.items():
            durable, current = self.files[number]
            content = durable
            if current != durable and current.startswith(durable):
                kept = choose.randint(len(durable), len(current))
                content = current[:kept]
                if choose.random() < 0.3:  # the size was saved, but not all the data
                    content += b"\0" * (len(current) - kept)
            elif current != durable:  # cut short, but not synced yet
                content = choose.choice([durable, current])
            out[name] = content
        return out


def replay(trace, directory):
    """Yields (disk, replies sent so far) after every recorded step."""
    disk = Disk()
    open_files = {}  # (process, fd) -> file number, or None for the directory
    replies = b""
    unfinished = {}
    parent = None
    for line in open(trace):
        pid, rest = line.split(None, 1)
        parent = parent or pid
        if rest.rstrip().endswith("<unfinished ...>"):
            unfinished[pid] = rest.split("<unfinished", 1)[0].rstrip()
            continue
        resumed = re.match(r"<\.\.\. \w+ resumed>(.*)", rest)
        if resumed:
            rest = unfinished.pop(pid) + resumed[1]
        call = re.match(r"(\w+)\((.*)\)\s*= (-?\d+)", rest)
        if not call or int(call[3]) < 0:
            continue
        name, args, result = call[1], call[2], int(call[3])
        paths = [bytes.fromhex(p.replace("\\x", "")) for p in re.findall(r'"((?:\\x[0-9a-f]{2})*)"', args)]
        inside = [os.path.relpath(p.decode(), directory) for p in paths] if name != "write" else []
        fd = re.match(r"\d+", args)
        key = (pid, int(fd[0])) if fd else None
        if name == "openat":
            where = inside[0]
            if where.startswith(".."):
                continue
            if where == ".":
                open_files[pid, result] = None
                continue
            if where not in disk.names:
                disk.files.append([b"", b""])
                disk.change("create", where, len(disk.files) - 1)
            open_files[pid, result] = disk.names[where]
            if "O_TRUNC" in args:
                disk.files[disk.names[where]][1] = b""
        elif name == "close":
            open_files.pop(key, None)
        elif name == "write":
            if pid == parent and key[1] == 1:
                replies += paths[0][:result]
            elif key in open_files:
                disk.files[open_files[key]][1] += paths[0][:result]
        elif name in ("fsync", "fdatasync") and key in open_files:
            if open_files[key] is None:
                disk.sync_names()
            else:
                file = disk.files[open_files[key]]
                file[0] = file[1]
        elif name == "ftruncate" and key in open_files:
            file = disk.files[open_files[key]]
            file[1] = file[1][: int(args.rsplit(",", 1)[1])]
        elif name.startswith("rename"):
            disk.change("rename", *inside)
        elif name.startswith("unlink"):
            disk.change("remove", inside[0])
        yield disk, replies


def main():
    commands = [random_command() for _ in range(150)]
    # Expected answers to QUERIES after each number of commands.
    script = [line for c in commands for line in [*QUERIES, "nonsense", c]] + QUERIES
    code, text, _ = run([], script)
    assert code == 0
    expected, mark = [], "error: bad command (try help)\n"
    blocks = text.split(mark)
    expected.append(blocks[0])
    replies = []
    for block in blocks[1:]:  # the reply to a command, then the next answers
        lines = block.splitlines(keepends=True)
        end = next(i for i, l in enumerate(lines) if l.startswith(("ok", "rejected"))) + 1
        replies.append("".join(lines[:end]))
        expected.append("".join(lines[end:]))
    assert len(expected) == len(commands) + 1

    with tempfile.TemporaryDirectory() as root:
        work = os.path.join(root, "disk")
        os.mkdir(work)
        trace = os.path.join(root, "trace")
        calls = "openat,close,write,fsync,fdatasync,ftruncate,rename,renameat,renameat2,unlink,unlinkat"
        subprocess.run(
            ["strace", "-f", "-xx", "-s", "10000000", "-e", "signal=none", "-e", "trace=" + calls, "-o", trace,
             CLI, "--journal", os.path.join(work, "j"), "--snapshot-every", "7"],
            input="\n".join(commands) + "\n", text=True, check=True, capture_output=True,
            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})  # it cannot run under strace

        disks = []
        full = "".join(replies).encode()
        ends = [0]
        for r in replies:
            ends.append(ends[-1] + len(r.encode()))
        seen = set()
        for disk, sent in replay(trace, work):
            assert full.startswith(sent)
            answered = sum(e <= len(sent) for e in ends) - 1
            for _ in range(4):
                content = disk.after_power_cut(rng)
                key = (answered, tuple(sorted(content.items())))
                if key not in seen:
                    seen.add(key)
                    disks.append((answered, content))
        assert sent == full

        def recover(job):
            number, (answered, content) = job
            where = os.path.join(root, str(number))
            os.mkdir(where)
            for name, data in content.items():
                with open(os.path.join(where, name), "wb") as f:
                    f.write(data)
            code, out, error = run(["--journal", os.path.join(where, "j")], QUERIES)
            # At most one more command can have been saved than was answered.
            good = code == 0 and out in expected[answered : answered + 2]
            shutil.rmtree(where)
            return good or f"after {answered} replies: exit {code} {error}{sorted(content)}\n{out[:300]}"

        with concurrent.futures.ThreadPoolExecutor(4) as pool:
            results = list(pool.map(recover, enumerate(disks)))
        bad = [r for r in results if r is not True]
        for r in bad[:5]:
            print(r)
        snapshots = sum("j.snapshot" in content for _, content in disks)
        print(f"{len(disks)} power cuts, {snapshots} with a snapshot, {len(bad)} lost data")
        assert snapshots > 100 and not bad


if not shutil.which("strace"):
    print("skipped: needs strace")
    sys.exit(77)
main()
