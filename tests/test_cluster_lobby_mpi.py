#!/usr/bin/env python3
"""Lobby + real MPI on loopback with 2, 3 and 4 nodes (ui-server protocol, no UI).

For every group size the distributed Benchmark result must equal an
independent sequential B3/S23 reference. Also: a client that vanishes before
the start leaves the lobby, and a client lost after the start reopens the
lobby; the remaining clients come back by themselves and a smaller group
starts again with the same result.
"""
import os
from pathlib import Path
import random
import select
import signal
import socket
import subprocess
import sys
import tempfile
import time

LOOPBACK = "127.0.0.1"
WIDTH, HEIGHT, GENERATIONS = 37, 50, 23  # 50 rows / 4 ranks < 16: ghost depth is clamped.


def free_port():
    with socket.socket() as listener:
        listener.bind((LOOPBACK, 0))
        return listener.getsockname()[1]


def reference(cells, generations):
    board = list(cells)
    for _ in range(generations):
        nxt = [0] * len(board)
        for y in range(HEIGHT):
            for x in range(WIDTH):
                n = sum(board[r * WIDTH + c]
                        for r in range(max(0, y - 1), min(HEIGHT, y + 2))
                        for c in range(max(0, x - 1), min(WIDTH, x + 2)) if (r, c) != (y, x))
                nxt[y * WIDTH + x] = int(n == 3 or (n == 2 and board[y * WIDTH + x]))
        board = nxt
    return bytes(board)


def stop(process):
    if process and process.poll() is None:
        os.killpg(process.pid, signal.SIGKILL)
        process.wait(timeout=5)


class Server:
    def __init__(self, script, binary, port, work, env):
        self.process = subprocess.Popen(
            [sys.executable, script, "ui-server", "--server-ip", LOOPBACK, "--http-port", str(port),
             "--work-dir", str(work), "--binary", str(binary)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, start_new_session=True, env=env)
        self.pending = b""
        self.history = []

    def send(self, command):
        self.process.stdin.write(command.encode() + b"\n")
        self.process.stdin.flush()

    def wait(self, accept, timeout=30):
        deadline = time.monotonic() + timeout
        while True:
            while b"\n" in self.pending:
                line, self.pending = self.pending.split(b"\n", 1)
                fields = line.decode().split("\t")
                self.history.append(fields)
                assert fields[0] != "DONE" or accept(fields), fields
                if accept(fields):
                    return fields
            remaining = deadline - time.monotonic()
            assert remaining > 0, ("timeout", self.history[-12:])
            if select.select([self.process.stdout], [], [], remaining)[0]:
                chunk = os.read(self.process.stdout.fileno(), 4096)
                assert chunk, ("server exited", self.history[-12:])
                self.pending += chunk


def lobby_with(count):
    return lambda f: f[0] == "LOBBY" and int(f[1]) == count and \
        all(f[4 + 3 * i] == "En lobby" for i in range(count))


def start_group(server, nodes):
    server.send("START")
    starting = server.wait(lambda f: f[0] == "STARTING")
    assert int(starting[1]) == nodes and len(starting) == 2 + 2 * (nodes - 1), starting
    server.wait(lambda f: f[0] == "PLAN")
    server.wait(lambda f: f[0] == "READY", timeout=60)
    members = [f for f in server.history if f[0] == "MEMBER"][-nodes:]
    assert [int(f[2]) for f in members] == list(range(nodes)), members


def bench(server, work, request, cells, expected, nodes):
    (work / "entrada.bin").write_bytes(f"{HEIGHT} {WIDTH}\n".encode() + bytes(cells))
    server.send(f"BENCH {request} {GENERATIONS} 1")
    result = server.wait(lambda f: f[0] in ("BENCHED", "REJECT") and f[1] == str(request), timeout=60)
    assert result[0] == "BENCHED", result
    assert result[2:6] == [str(GENERATIONS), str(nodes), str(WIDTH), str(HEIGHT)], result
    board = (work / "entrada.bin.result").read_bytes()
    assert board == expected, f"P={nodes}: distributed result differs from the sequential reference"
    ranks = [f for f in server.history if f[0] == "BENCHRANK" and f[1] == str(request)]
    assert [int(f[2]) for f in ranks] == list(range(nodes)), ranks
    assert sum(int(float(f[3])) for f in ranks) == HEIGHT, ranks  # Every row owned by exactly one rank.


def session_logs(work, nodes):
    """Per-session files in the fixed bench-diag folder (CONWAY_CLUSTER_DIAG_DIR here)."""
    logs = sorted((work / "bench-diag").glob(f"sesion-*-P{nodes}*.log"))
    for log in logs:
        text = log.read_text()
        assert text.startswith(f"# Sesion del cluster ") and f" P={nodes} ranks: 0=" in text, text[:200]
        for rank in range(nodes):
            assert f" rank={rank} host=" in text and "compute_ms=" in text, text
        assert " etapas] P=" in text and "reparto_ms=" in text and "recoleccion_ms=" in text, text
    return logs


def run_case(repo, binary, nodes, base, halo_depth=None, drop_before=False, drop_after=False):
    work = base / f"p{nodes}"
    work.mkdir()
    env = dict(os.environ)
    env.pop("CONWAY_CLUSTER_DIAGNOSTICS", None)
    env["CONWAY_CLUSTER_DIAG_DIR"] = str(work / "bench-diag")
    if halo_depth is not None:
        env["CONWAY_CLUSTER_HALO_DEPTH"] = str(halo_depth)
    script = str(repo / "scripts/cluster/cluster.py")
    port = free_port()
    rng = random.Random(nodes)
    cells = [int(rng.random() < 0.35) for _ in range(WIDTH * HEIGHT)]
    expected = reference(cells, GENERATIONS)
    assert 0 < sum(expected) and expected != bytes(cells), "the reference board must stay non-trivial"
    server = Server(script, binary, port, work, env)
    clients, logs = [], []

    def spawn(name):
        log = (work / f"{name}.log").open("w")
        logs.append(log)
        return subprocess.Popen(
            [sys.executable, script, "client", "--server-ip", LOOPBACK, "--http-port", str(port),
             "--binary", str(binary)], stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
            start_new_session=True, env=env, cwd=repo)

    try:
        server.wait(lobby_with(0))
        server.send("START")  # Refused without clients; the lobby stays open.
        refused = server.wait(lambda f: f[0] == "LOBBY_ERROR")
        assert "al menos 1 cliente" in refused[1], refused
        clients = [spawn(f"client{i}") for i in range(1, nodes)]
        server.wait(lobby_with(nodes - 1))
        if drop_before:
            ghost = spawn("ghost")
            server.wait(lobby_with(nodes))
            stop(ghost)
            server.wait(lobby_with(nodes - 1), timeout=30)
            print(f"PASS P={nodes}: un cliente desconectado antes de iniciar sale del lobby", flush=True)
        start_group(server, nodes)
        bench(server, work, 1, cells, expected, nodes)
        label = "halo original" if halo_depth == 0 else "halos profundos"
        print(f"PASS P={nodes}: Benchmark idéntico al secuencial ({label})", flush=True)
        if drop_after:
            lost = clients.pop()
            stop(lost)
            error = server.wait(lambda f: f[0] == "LOBBY_ERROR", timeout=40)
            assert "se perdió el cliente" in error[1] and "reabrió el lobby" in error[1], error
            # The others notice the end of the session and join the lobby again.
            server.wait(lobby_with(nodes - 2), timeout=60)
            start_group(server, nodes - 1)
            bench(server, work, 2, cells, expected, nodes - 1)
            print(f"PASS P={nodes}: cliente perdido tras iniciar -> lobby -> grupo P={nodes - 1} "
                  "con el mismo resultado", flush=True)
        assert len(session_logs(work, nodes)) == 1, "one diagnostics file per group session"
        if drop_after:
            assert len(session_logs(work, nodes - 1)) == 1
        diag = [f for f in server.history if f[0] == "DIAGFILE"]
        assert len(diag) == (2 if drop_after else 1) and all(Path(f[1]).exists() for f in diag), diag
        server.send("CLOSE")
        server.wait(lambda f: f[0] == "DONE" and f[1] == "CLOSED")
        assert server.process.wait(timeout=10) == 0
    except BaseException:
        for log in logs:
            log.flush()
        for path in sorted(work.glob("*.log")):
            print(f"--- {path.name}\n{path.read_text()[-2000:]}", file=sys.stderr)
        raise
    finally:
        for client in clients:
            stop(client)
        stop(server.process)
        for log in logs:
            log.close()


if __name__ == "__main__":
    binary, repo = (Path(arg).resolve() for arg in sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix="conway-lobby-mpi-") as work:
        base = Path(work)
        run_case(repo, binary, 2, base)
        run_case(repo, binary, 3, base, halo_depth=0, drop_before=True)
        run_case(repo, binary, 4, base, drop_after=True)
