"""Sesion interactiva: ordenes de la aplicacion hacia el grupo MPI."""

import json
import os
import selectors
import sys
import time
import urllib.request

from .app_protocol import ui_message
from .common import (
    ClusterError,
    DEFAULT_BENCH_TIMEOUT,
    DEFAULT_TIMEOUT,
    HEALTH_TIMEOUT,
    INTERACTIVE_PROTOCOL,
    NODES_INTERVAL,
    PROGRESS_PROTOCOL,
    PROGRESS_STAGES,
)
from .progress import NodeTracker, stall_warning_seconds
from .runtime import plan_ports
from .session_log import bench_rank_line, bench_stage_line


def interactive_bench_timeout() -> int:
    value = os.environ.get("CONWAY_CLUSTER_BENCH_TIMEOUT")
    if value is None:
        return DEFAULT_BENCH_TIMEOUT
    value = value.strip()
    if value.isascii() and value.isdecimal():
        try:
            seconds = int(value)
        except ValueError:
            pass
        else:
            # time.monotonic() uses floating-point seconds for deadlines.
            if 0 < seconds <= sys.float_info.max:
                return seconds
    raise ClusterError("CONWAY_CLUSTER_BENCH_TIMEOUT debe ser un entero positivo en segundos.")


def relay_session(child, url, diagnostics, nodes, server, keep_diagnostics, bench_timeout, ui, names=None):
    names = names or {}
    tracker = NodeTracker()
    stall_threshold = stall_warning_seconds()
    next_nodes = 0.0

    def publish_nodes():
        with server.heartbeat_lock:
            reports = dict(server.node_progress)
        for node, report in reports.items():
            tracker.update(int(node), report)
        ui_message(*tracker.line(nodes, stall_threshold))

    def note(text):
        if keep_diagnostics:
            diagnostics.write(text.encode() + b"\n")

    phase = "Publicando plan"
    ready = closing = closed = False
    ready_at = 0
    deadline = time.monotonic() + DEFAULT_TIMEOUT
    pending = b""
    interrupted = ""
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    with selectors.DefaultSelector() as selector:
        if ui.closed:
            return "CANCELLED", f"{phase}: se cerró el servidor local. Cierre de clientes no confirmado."
        selector.register(ui.stream, selectors.EVENT_READ, "ui")
        selector.register(child.stdout, selectors.EVENT_READ, "mpi")
        while True:
            now = time.monotonic()
            if ready and not closing and now - ready_at >= HEALTH_TIMEOUT:
                with server.heartbeat_lock:
                    missing = next((node for node, seen in server.heartbeats.items()
                                    if now - max(ready_at, seen) >= HEALTH_TIMEOUT), None)
                if missing:
                    name = server.node_names.get(missing)
                    who = f"{missing} ({name})" if name else missing
                    raise ClusterError(f"{phase}: se perdió el cliente {who}.")
            if tracker.bench is not None and now >= next_nodes:
                publish_nodes()
                next_nodes = now + NODES_INTERVAL
            if deadline is not None and now >= deadline:
                suffix = f" durante {interrupted}" if interrupted else ""
                raise ClusterError(f"{phase}: plazo agotado{suffix}.")
            for key, _ in selector.select(0.1):
                if key.data == "ui":
                    for command in ui.read():
                        if command == b"START":
                            continue  # A repeated «Iniciar» while the group forms.
                        if command == b"CLOSE":
                            selector.unregister(key.fileobj)
                            if not ready:
                                return "CANCELLED", f"{phase}: se cerró el servidor local. Cierre de clientes no confirmado."
                            closing = True
                            if phase in ("Carga MPI", "Captura MPI", "Benchmark MPI"):
                                interrupted = phase
                            phase = "Cerrando sesión"
                            deadline = time.monotonic() + 5
                        elif ready and command.startswith((b"LOAD ", b"RESET ", b"STEP ", b"BENCH ")):
                            operation = command.split(maxsplit=1)[0]
                            phase = {b"STEP": "Captura MPI", b"BENCH": "Benchmark MPI"}.get(operation, "Carga MPI")
                            timeout = bench_timeout if operation == b"BENCH" else DEFAULT_TIMEOUT
                            deadline = time.monotonic() + timeout
                            if operation == b"BENCH":
                                parts = command.decode(errors="replace").split()
                                if len(parts) >= 3 and parts[1].isdigit():
                                    tracker.start(int(parts[1]), nodes)
                                    with server.heartbeat_lock:
                                        server.node_progress = {}
                                    note(f"[bench id={parts[1]} {time.strftime('%H:%M:%S')}] "
                                         f"G={parts[2]} P={nodes}")
                        else:
                            raise ClusterError(f"{phase}: orden local inválida.")
                        try:
                            child.stdin.write(command + b"\n")
                            child.stdin.flush()
                        except OSError as exc:
                            raise ClusterError(f"{phase}: se perdió el canal MPI.") from exc
                        if closing:
                            break
                    continue

                data = os.read(key.fd, 4096)
                if not data:
                    code = child.wait(timeout=1)
                    if closing and closed and code == 0:
                        return "CLOSED", "Cierre confirmado por el grupo MPI."
                    tail = max(0, os.fstat(diagnostics.fileno()).st_size - 2048)
                    detail = os.pread(diagnostics.fileno(), 2048, tail).decode(errors="replace").strip()
                    raise ClusterError(f"{phase}: el proceso MPI terminó ({code}). {detail}")
                pending += data
                while b"\n" in pending:
                    line, pending = pending.split(b"\n", 1)
                    decoded = line.decode(errors="replace")
                    if decoded == "PORTS":
                        try:
                            with opener.open(url, timeout=1) as response:
                                plan = json.load(response)
                        except (OSError, ValueError) as exc:
                            raise ClusterError(f"{phase}: no se pudo leer el plan HTTP. {exc}") from exc
                        if (plan.get("interactive") != INTERACTIVE_PROTOCOL or
                                plan.get("session_id") != server.session_id):
                            raise ClusterError("Publicando plan: el plan está incompleto.")
                        # Each lobby client receives its node and port on its next poll.
                        server.lobby.assign(plan_ports(plan, nodes), {
                            "interactive": INTERACTIVE_PROTOCOL, "session_id": server.session_id,
                            "progress": PROGRESS_PROTOCOL})
                        phase = "Conectando por MPI"
                        deadline = time.monotonic() + DEFAULT_TIMEOUT
                        ui_message("PLAN")
                    elif decoded == "READY":
                        phase, ready, deadline = "Grupo listo", True, None
                        ready_at = time.monotonic()
                        ui_message("READY")
                    elif decoded == "CLOSED":
                        closed = True
                    elif decoded.startswith(("STAGE\t", "PROGRESS\t")):
                        # Rank 0's own live progress: aggregated into NODES, not logged.
                        fields = decoded.split("\t")
                        try:
                            report = dict(tracker.ranks.get(0, {}), id=int(fields[1]))
                            if fields[0] == "STAGE":
                                report["stage"] = fields[2] if fields[2] in PROGRESS_STAGES else "reparto"
                                if fields[2] == "recoleccion" and "total" in report:
                                    report["done"] = report["total"]
                            else:
                                report.update(stage="simulacion", done=int(fields[2]), total=int(fields[3]),
                                              compute=float(fields[4]), halo=float(fields[5]))
                            tracker.update(0, report)
                        except (IndexError, ValueError):
                            pass
                    elif decoded.startswith("BENCHRANK\t"):
                        fields = decoded.split("\t")
                        summary = bench_rank_line(fields, names)
                        if summary:
                            note(summary)
                        ui_message(*fields)
                    elif decoded.startswith(("TRACE\t", "LOADED\t", "REJECT\t", "BENCHED\t")):
                        if not closing:
                            phase, deadline = "Grupo listo", None
                        fields = decoded.split("\t")
                        if fields[0] in ("BENCHED", "REJECT") and tracker.bench is not None:
                            tracker.bench = None
                        if fields[0] == "BENCHED":
                            note(bench_stage_line(fields))
                        elif fields[0] == "REJECT":
                            note(f"[bench id={fields[1]} rechazado] {' '.join(fields[2:])}")
                        ui_message(*fields)
                    elif decoded.startswith(("JOIN\t", "MEMBER\t")):
                        ui_message(*decoded.split("\t"))
                    elif keep_diagnostics:
                        diagnostics.write(line + b"\n")
                if len(pending) > 8192:
                    raise ClusterError(f"{phase}: respuesta MPI demasiado larga.")
