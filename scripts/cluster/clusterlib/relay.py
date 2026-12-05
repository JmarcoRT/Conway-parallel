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


def read_plan(opener, url, session_id, phase):
    try:
        with opener.open(url, timeout=1) as response:
            plan = json.load(response)
    except (OSError, ValueError) as exc:
        raise ClusterError(f"{phase}: no se pudo leer el plan HTTP. {exc}") from exc
    if plan.get("interactive") != INTERACTIVE_PROTOCOL or plan.get("session_id") != session_id:
        raise ClusterError("Publicando plan: el plan está incompleto.")
    return plan


class RelaySession:
    """Estado de una sesion: ordenes de la aplicacion, respuestas MPI y plazos."""

    def __init__(self, child, url, diagnostics, nodes, server, keep_diagnostics, bench_timeout, ui, names=None):
        self.child, self.url, self.diagnostics = child, url, diagnostics
        self.nodes, self.server, self.ui = nodes, server, ui
        self.keep_diagnostics, self.bench_timeout = keep_diagnostics, bench_timeout
        self.names = names or {}
        self.tracker = NodeTracker()
        self.stall_threshold = stall_warning_seconds()
        self.next_nodes = 0.0
        self.phase = "Publicando plan"
        self.ready = self.closing = self.closed = False
        self.ready_at = 0
        self.deadline = time.monotonic() + DEFAULT_TIMEOUT
        self.pending = b""
        self.interrupted = ""
        self.opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def run(self):
        with selectors.DefaultSelector() as selector:
            if self.ui.closed:
                return self.cancelled()
            selector.register(self.ui.stream, selectors.EVENT_READ, "ui")
            selector.register(self.child.stdout, selectors.EVENT_READ, "mpi")
            while True:
                self.check_timers()
                for key, _ in selector.select(0.1):
                    if key.data == "ui":
                        result = self.handle_commands(selector, key.fileobj)
                    else:
                        result = self.handle_output(key.fd)
                    if result:
                        return result

    def cancelled(self):
        return "CANCELLED", f"{self.phase}: se cerró el servidor local. Cierre de clientes no confirmado."

    def check_timers(self):
        now = time.monotonic()
        if self.ready and not self.closing and now - self.ready_at >= HEALTH_TIMEOUT:
            self.check_heartbeats(now)
        if self.tracker.bench is not None and now >= self.next_nodes:
            self.publish_nodes()
            self.next_nodes = now + NODES_INTERVAL
        if self.deadline is not None and now >= self.deadline:
            suffix = f" durante {self.interrupted}" if self.interrupted else ""
            raise ClusterError(f"{self.phase}: plazo agotado{suffix}.")

    def check_heartbeats(self, now):
        with self.server.heartbeat_lock:
            missing = next((node for node, seen in self.server.heartbeats.items()
                            if now - max(self.ready_at, seen) >= HEALTH_TIMEOUT), None)
        if missing:
            name = self.server.node_names.get(missing)
            who = f"{missing} ({name})" if name else missing
            raise ClusterError(f"{self.phase}: se perdió el cliente {who}.")

    def publish_nodes(self):
        with self.server.heartbeat_lock:
            reports = dict(self.server.node_progress)
        for node, report in reports.items():
            self.tracker.update(int(node), report)
        ui_message(*self.tracker.line(self.nodes, self.stall_threshold))

    def note(self, text):
        if self.keep_diagnostics:
            self.diagnostics.write(text.encode() + b"\n")

    # Ordenes de la aplicacion.

    def handle_commands(self, selector, stream):
        for command in self.ui.read():
            if command == b"START":
                continue  # A repeated «Iniciar» while the group forms.
            if command == b"CLOSE":
                selector.unregister(stream)
                if not self.ready:
                    return self.cancelled()
                self.begin_close()
            elif self.ready and command.startswith((b"LOAD ", b"RESET ", b"STEP ", b"BENCH ", b"GIANT ", b"BALANCE ")):
                self.begin_operation(command)
            else:
                raise ClusterError(f"{self.phase}: orden local inválida.")
            self.forward(command)
            if self.closing:
                break
        return None

    def begin_close(self):
        self.closing = True
        if self.phase in ("Carga MPI", "Captura MPI", "Benchmark MPI"):
            self.interrupted = self.phase
        self.phase = "Cerrando sesión"
        self.deadline = time.monotonic() + 5

    def begin_operation(self, command):
        operation = command.split(maxsplit=1)[0]
        bench = operation in (b"BENCH", b"GIANT")
        self.phase = "Captura MPI" if operation == b"STEP" else "Benchmark MPI" if bench else "Carga MPI"
        self.deadline = time.monotonic() + (self.bench_timeout if bench else DEFAULT_TIMEOUT)
        if not bench:
            return
        parts = command.decode(errors="replace").split()
        if len(parts) >= 3 and parts[1].isdigit():
            self.tracker.start(int(parts[1]), self.nodes)
            with self.server.heartbeat_lock:
                self.server.node_progress = {}
            self.note(f"[bench id={parts[1]} {time.strftime('%H:%M:%S')}] G={parts[2]} P={self.nodes}")

    def forward(self, command):
        try:
            self.child.stdin.write(command + b"\n")
            self.child.stdin.flush()
        except OSError as exc:
            raise ClusterError(f"{self.phase}: se perdió el canal MPI.") from exc

    # Respuestas del grupo MPI.

    def handle_output(self, descriptor):
        data = os.read(descriptor, 4096)
        if not data:
            return self.finish()
        self.pending += data
        while b"\n" in self.pending:
            line, self.pending = self.pending.split(b"\n", 1)
            self.handle_line(line)
        if len(self.pending) > 8192:
            raise ClusterError(f"{self.phase}: respuesta MPI demasiado larga.")
        return None

    def finish(self):
        code = self.child.wait(timeout=1)
        if self.closing and self.closed and code == 0:
            return "CLOSED", "Cierre confirmado por el grupo MPI."
        tail = max(0, os.fstat(self.diagnostics.fileno()).st_size - 2048)
        detail = os.pread(self.diagnostics.fileno(), 2048, tail).decode(errors="replace").strip()
        raise ClusterError(f"{self.phase}: el proceso MPI terminó ({code}). {detail}")

    def handle_line(self, line):
        decoded = line.decode(errors="replace")
        fields = decoded.split("\t")
        tabbed = len(fields) > 1
        if decoded == "PORTS":
            self.on_ports()
        elif decoded == "READY":
            self.on_ready()
        elif decoded == "CLOSED":
            self.closed = True
        elif tabbed and fields[0] in ("STAGE", "PROGRESS"):
            self.on_progress(fields)
        elif tabbed and fields[0] == "BENCHRANK":
            self.on_rank_timing(fields)
        elif tabbed and fields[0] in ("TRACE", "LOADED", "REJECT", "BENCHED", "GIANTED", "BALANCED"):
            self.on_reply(fields)
        elif tabbed and fields[0] in ("JOIN", "MEMBER"):
            ui_message(*fields)
        elif self.keep_diagnostics:
            self.diagnostics.write(line + b"\n")

    def on_ports(self):
        plan = read_plan(self.opener, self.url, self.server.session_id, self.phase)
        # Each lobby client receives its node and port on its next poll.
        self.server.lobby.assign(plan_ports(plan, self.nodes), {
            "interactive": INTERACTIVE_PROTOCOL, "session_id": self.server.session_id,
            "progress": PROGRESS_PROTOCOL})
        self.phase = "Conectando por MPI"
        self.deadline = time.monotonic() + DEFAULT_TIMEOUT
        ui_message("PLAN")

    def on_ready(self):
        self.phase, self.ready, self.deadline = "Grupo listo", True, None
        self.ready_at = time.monotonic()
        ui_message("READY")

    def on_progress(self, fields):
        """Progreso del rank 0: se agrega a NODES y no se registra."""
        try:
            report = dict(self.tracker.ranks.get(0, {}), id=int(fields[1]))
            if fields[0] == "STAGE":
                report["stage"] = fields[2] if fields[2] in PROGRESS_STAGES else "reparto"
                if fields[2] == "recoleccion" and "total" in report:
                    report["done"] = report["total"]
            else:
                report.update(stage="simulacion", done=int(fields[2]), total=int(fields[3]),
                              compute=float(fields[4]), halo=float(fields[5]))
            self.tracker.update(0, report)
        except (IndexError, ValueError):
            pass

    def on_rank_timing(self, fields):
        summary = bench_rank_line(fields, self.names)
        if summary:
            self.note(summary)
        ui_message(*fields)

    def on_reply(self, fields):
        if not self.closing:
            self.phase, self.deadline = "Grupo listo", None
        if fields[0] in ("BENCHED", "GIANTED", "REJECT") and self.tracker.bench is not None:
            self.tracker.bench = None
        if fields[0] in ("BENCHED", "GIANTED"):
            self.note(bench_stage_line(fields))
        elif fields[0] == "REJECT":
            self.note(f"[bench id={fields[1]} rechazado] {' '.join(fields[2:])}")
        ui_message(*fields)


def relay_session(child, url, diagnostics, nodes, server, keep_diagnostics, bench_timeout, ui, names=None):
    return RelaySession(child, url, diagnostics, nodes, server, keep_diagnostics, bench_timeout, ui, names).run()
