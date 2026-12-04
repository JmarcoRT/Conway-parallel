"""Cluster Benchmark execution screen on loopback: rounds and order, live phases,
node table, terminal sizes, slow and stalled nodes, cancel with confirmation,
lost client, ASCII mode and the end-of-run bell."""
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import threading
import time

sys.dont_write_bytecode = True
from test_ftxui_cluster import ESC, LOOPBACK, Terminal, free_port, screen, stop, visible
from test_ftxui_responsive import resize

CLEAR = "\x1b[H" + "\x1b[3~" * 6


def form(side, generations, warmups, repetitions):
    """Keys that fill the cluster Benchmark form (generated board) and start it."""
    return ("\t\t" + CLEAR + str(side) + "\t" + CLEAR + str(side) + "\t\t\t" + CLEAR + str(generations) +
            "\t" + CLEAR + str(warmups) + "\t" + CLEAR + str(repetitions) + "\t\t")


def rank_of(client):
    """PID of the conway_cluster rank started by a `cluster.py client`."""
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        for task in Path(f"/proc/{client.pid}/task").iterdir():
            children = (task / "children").read_text().split()
            if children:
                return int(children[0])
        time.sleep(0.05)
    raise AssertionError("client rank not found")


def open_group(terminal, repo, directory, port, clients, cluster):
    terminal.send("\t\r")
    visible(terminal, "Abrir lobby")
    terminal.send("\t\t\r")
    visible(terminal, "Lobby abierto")
    processes = []
    for index in range(clients):
        with (directory / f"client{index}.log").open("w") as log:
            processes.append(subprocess.Popen(
                ["python3", str(repo / "scripts/cluster/cluster.py"), "client", "--server-ip", LOOPBACK,
                 "--http-port", str(port), "--binary", str(cluster), "--once"],
                cwd=directory, stdout=log, stderr=subprocess.STDOUT, start_new_session=True))
    visible(terminal, f"{clients} cliente{'s' if clients > 1 else ''} + servidor", timeout=20)
    terminal.send("i")
    visible(terminal, f"Grupo listo · P={clients + 1}", timeout=60)
    return processes


def environment(directory, port, **extra):
    config = directory / "server.json"
    config.write_text(json.dumps({"server_ip": LOOPBACK, "http_port": port}))
    for key in ("CONWAY_PROGRESS", "CONWAY_ASCII", "CONWAY_BELL", "NO_COLOR"):
        os.environ.pop(key, None)
    os.environ.update(CONWAY_CLUSTER_CONFIG=str(config), TMPDIR=str(directory), LANG="C.UTF-8",
                      CONWAY_CLUSTER_DIAG_DIR=str(directory / "diag"), **extra)


class Throttle:
    """Slows one rank down (SIGSTOP/SIGCONT duty cycle) so it becomes the slow node."""

    def __init__(self, pid, stopped=0.08, running=0.02):
        self.pid, self.stopped, self.running = pid, stopped, running
        self.done = threading.Event()
        self.thread = threading.Thread(target=self.loop, daemon=True)
        self.thread.start()

    def loop(self):
        while not self.done.is_set():
            os.kill(self.pid, signal.SIGSTOP)
            time.sleep(self.stopped)
            os.kill(self.pid, signal.SIGCONT)
            time.sleep(self.running)

    def close(self):
        self.done.set()
        self.thread.join()
        os.kill(self.pid, signal.SIGCONT)


def utf8_session(conway, cluster, repo, directory):
    port = free_port()
    # Stalls are reported after 3 s instead of 60 s to keep the test short.
    environment(directory, port, CONWAY_CLUSTER_BIN=str(cluster), CONWAY_CLUSTER_STALL_WARN="3")
    terminal = Terminal(str(conway), str(directory), 132, 46)
    clients = []
    try:
        clients = open_group(terminal, repo, directory, port, 2, cluster)
        ranks = [rank_of(client) for client in clients]

        # 1. A full run watched at every size, the terminal resized while it runs.
        terminal.send("\t\r")
        visible(terminal, "BENCHMARK DEL CLÚSTER", "Tablero generado")
        terminal.send(form(1500, 400, 1, 2) + "\r")
        resize(terminal, 100, 30)
        visible(terminal, "Tablero 1500×1500 · 400 generaciones · P=3", "Referencia ▶", "▶ Referencia secuencial",
                "gen)", "faltan ~", "(fórmula inicial)", "Nodos (último intento MPI)", "Sin datos todavía")
        resize(terminal, 80, 24)
        visible(terminal, "Calentamiento ▶", "Orden: Secuencial → MPI distribuido (calentamiento, no cuenta)",
                timeout=20)
        assert "Espera de red" not in screen(terminal), screen(terminal)  # Compact: no node table.
        visible(terminal, "▶ MPI distribuido (P=3)", "reparto", timeout=20)
        resize(terminal, 70, 22)
        visible(terminal, "Agranda la terminal")
        resize(terminal, 160, 45)
        visible(terminal, "Ronda 1 ▶", "Orden: Secuencial → MPI distribuido",
                "(calentamiento, no cuenta)", "Calentamiento ✓", timeout=30)
        rows = screen(terminal).splitlines()
        assert any("Tablero 1500" in row and "Nodos (" in row for row in rows), screen(terminal)  # Side by side.
        visible(terminal, "▶ simulación", "Cómputo", "Espera de red", timeout=30)
        resize(terminal, 120, 35)
        visible(terminal, "Ronda 2 ▶", "Orden: MPI distribuido → Secuencial", "(ronda 1)", "x (ronda 1)",
                timeout=40)
        assert "(fórmula inicial)" not in screen(terminal)  # Estimate now from real rounds.
        visible(terminal, "Comparación completada", "Todos los motores producen el mismo resultado", timeout=60)
        assert b"\x07" in terminal.raw  # End-of-run bell.
        print("PASS rondas, orden, fases, tabla de nodos y tamaños 80x24/100x30/120x35/160x45 en vivo", flush=True)

        # 2. Slow node: one client throttled; the table names it.
        terminal.send(ESC)
        visible(terminal, "Grupo listo · P=3")
        resize(terminal, 100, 30)
        terminal.send("\r")
        visible(terminal, "BENCHMARK DEL CLÚSTER")
        throttle = None
        try:
            terminal.send("\r")
            visible(terminal, "▶ MPI distribuido (P=3)", timeout=30)
            throttle = Throttle(ranks[1])
            visible(terminal, "! Más lento:", timeout=30)
        finally:
            if throttle:
                throttle.close()
        visible(terminal, "Comparación completada", timeout=90)
        print("PASS nodo lento señalado en la tabla", flush=True)

        # 3. Stalled node, then cancel: Esc asks, N keeps running, S waits for the attempt.
        terminal.send(ESC)
        visible(terminal, "Grupo listo · P=3")
        terminal.send("\r")
        visible(terminal, "BENCHMARK DEL CLÚSTER")
        terminal.send("\r")  # The form keeps the values of the first run.
        visible(terminal, "✓ reparto   ▶ simulación", timeout=30)
        os.kill(ranks[0], signal.SIGSTOP)
        try:
            visible(terminal, "sin avance hace", "ss -tni dst 127.0.0.1", "netcheck 127.0.0.1", timeout=20)
            terminal.send(ESC)
            visible(terminal, "¿Cancelar el benchmark? [S]í / [N]o", "S sí, cancelar · N no, seguir")
            terminal.send("n")
            time.sleep(0.6)
            terminal.read()
            assert "¿Cancelar el benchmark?" not in screen(terminal), screen(terminal)
            terminal.send(ESC)
            visible(terminal, "¿Cancelar el benchmark?")
            terminal.send("s")
            visible(terminal, "esperando a que termine el intento en curso, faltan ~",
                    "Esc otra vez cierra el grupo de inmediato.", "Esc otra vez · cerrar el grupo de inmediato")
        finally:
            os.kill(ranks[0], signal.SIGCONT)
        visible(terminal, "Grupo listo · P=3", timeout=30)
        assert all(client.poll() is None for client in clients)
        print("PASS nodo atascado con comandos de diagnóstico y cancelación con confirmación", flush=True)
        terminal.send(ESC)
    finally:
        for client in clients:
            stop(client)
        terminal.process.kill()
        terminal.close()


def ascii_session(conway, cluster, repo, directory):
    port = free_port()
    environment(directory, port, CONWAY_CLUSTER_BIN=str(cluster), CONWAY_ASCII="1", CONWAY_BELL="0")
    terminal = Terminal(str(conway), str(directory), 100, 30)
    clients = []
    try:
        clients = open_group(terminal, repo, directory, port, 1, cluster)
        rank = rank_of(clients[0])
        terminal.send("\t\r")
        visible(terminal, "BENCHMARK DEL CLÚSTER")
        terminal.send(form(2000, 400, 1, 1) + "\r")
        visible(terminal, "Referencia >", "Tablero 2000x2000 - 400 generaciones - P=2", timeout=20)
        visible(terminal, "Orden: Secuencial -> MPI distribuido", "[ok] reparto", timeout=30)
        text = screen(terminal)
        rows = text.splitlines()
        start = next(i for i, row in enumerate(rows) if "BENCHMARK DEL CLÚSTER" in row)
        end = next(i for i in range(start, len(rows)) if rows[i].startswith("╰"))
        body = "\n".join(row[1:-1] for row in rows[start + 2:end])  # The run screen only.
        assert not any(glyph in body for glyph in "✓✗▶·●█░→…"), text
        visible(terminal, "Comparación completada", timeout=60)
        assert b"\x07" not in terminal.raw  # CONWAY_BELL=0.
        print("PASS modo ASCII (iconos de texto) y campana desactivada", flush=True)

        # Lost client during the MPI attempt: error and diagnosis, the app stays open.
        terminal.send(ESC)
        visible(terminal, "Grupo listo · P=2")
        terminal.send("\r")
        visible(terminal, "BENCHMARK DEL CLÚSTER")
        terminal.send("\r")
        visible(terminal, "> MPI distribuido (P=2)", timeout=30)
        os.kill(rank, signal.SIGSTOP)
        stop(clients[0])
        visible(terminal, "[x] ", "Grupo MPI perdido", "netcheck", timeout=25)
        assert terminal.process.poll() is None
        print("PASS cliente caído: error en la misma pantalla con comandos de diagnóstico", flush=True)
    finally:
        for client in clients:
            stop(client)
        terminal.process.kill()
        terminal.close()


if __name__ == "__main__":
    conway, cluster, repo = (Path(arg).resolve() for arg in sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix="conway-cluster-run-") as work:
        utf8_session(conway, cluster, repo, Path(work))
    with tempfile.TemporaryDirectory(prefix="conway-cluster-run-ascii-") as work:
        ascii_session(conway, cluster, repo, Path(work))
