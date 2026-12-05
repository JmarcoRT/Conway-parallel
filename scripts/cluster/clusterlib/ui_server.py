"""Comando ui-server, usado por la aplicacion."""

import ipaddress
import os
import secrets
import socket
import subprocess
import sys
import threading

from .app_protocol import CommandReader, lobby_phase, ui_message
from .common import ClusterError
from .http_server import make_cluster_server
from .relay import interactive_bench_timeout, relay_session
from .runtime import ensure_binary, plan_url
from .session_log import open_session_log
from .supervision import stop_child


def run_ui_session(server, ui, binary, ip, port, plan, nodes, bench_timeout, log_path):
    server.session_id = secrets.token_hex(16)
    with server.heartbeat_lock:
        server.heartbeats = {str(node): 0 for node in range(1, nodes)}
        server.node_progress = {}
    plan.unlink(missing_ok=True)
    peers = [field for node in range(1, nodes)
             for field in (server.group[node]["hostname"], server.group[node]["address"] or "—")]
    ui_message("STARTING", nodes, *peers)
    names = {0: socket.gethostname(), **{node: server.group[node]["hostname"] for node in range(1, nodes)}}
    log, path = open_session_log(log_path, nodes, names)
    if path:
        ui_message("DIAGFILE", path)
    with log as diagnostics, subprocess.Popen(
        [str(binary), "--server", "--interactive", "--clients", str(nodes - 1),
         "--plan", str(plan), "--hostname", socket.gethostname(), "--address", ip,
         "--session-id", server.session_id],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=diagnostics,
    ) as child:
        server.worker = child
        try:
            url = plan_url({"server_ip": ip, "http_port": port})
            return relay_session(child, url, diagnostics, nodes, server, path is not None, bench_timeout, ui,
                                 names)
        finally:
            stop_child(child)
            server.worker = None


def ui_server(args) -> int:
    status, detail = "ERROR", ""
    try:
        bench_timeout = interactive_bench_timeout()
        ip = str(ipaddress.IPv4Address(args.server_ip))
        if ip == "0.0.0.0" or not 1 <= args.http_port <= 65535:
            raise ClusterError("Abriendo lobby: comprueba la IP y el puerto.")
        binary = ensure_binary(args.binary)
        plan = args.work_dir / "plan.json"
        ui = CommandReader(sys.stdin.buffer)
        log_path = os.environ.get("CONWAY_CLUSTER_DIAGNOSTICS")
        with make_cluster_server(ip, args.http_port, plan) as server:
            http = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.1})
            http.start()
            try:
                while True:
                    nodes = lobby_phase(server, ui)
                    if nodes is None:
                        status, detail = "CANCELLED", "Lobby cerrado sin iniciar el clúster."
                        break
                    try:
                        status, detail = run_ui_session(server, ui, binary, ip, args.http_port, plan,
                                                        nodes, bench_timeout, log_path)
                    except ClusterError as exc:
                        status, detail = "ERROR", exc.message
                    except (OSError, ValueError, KeyError, subprocess.TimeoutExpired) as exc:
                        status, detail = "ERROR", f"Sesión MPI: {exc}."
                    finally:
                        server.lobby.reset()
                    if status != "ERROR" or ui.closed:
                        break
                    # A lost client or a failed start must not close the app: the
                    # group stops and the lobby reopens with the clients still there.
                    ui_message("LOBBY_ERROR", f"{detail} Se detuvo el grupo y se reabrió el lobby.")
                    status, detail = "ERROR", ""
            finally:
                server.shutdown()
                http.join()
        if status == "ERROR":
            detail += " Cierre de clientes no confirmado."
    except ClusterError as exc:
        detail = exc.message
        if not detail.startswith(("Abriendo lobby:", "Publicando plan:", "Conectando por MPI:", "Grupo listo:",
                                  "Cerrando sesión:", "Captura MPI:", "Carga MPI:", "Benchmark MPI:")):
            detail = "Abriendo lobby: " + detail
    except (OSError, ValueError) as exc:
        detail = f"Abriendo lobby: {exc}."
    ui_message("DONE", status, detail)
    return 0 if status != "ERROR" else 2
