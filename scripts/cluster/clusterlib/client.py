"""Comando client: unirse al lobby y ejecutar el rank asignado."""

import http.client
import ipaddress
import json
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

from .common import (
    ClusterError,
    DEFAULT_HTTP_PORT,
    INTERACTIVE_PROTOCOL,
    LOBBY_POLL_INTERVAL,
    LOBBY_PROTOCOL,
    PROGRESS_PROTOCOL,
)
from .config import load_config
from .netcheck import announced_ip
from .runtime import ensure_binary, run_binary
from .supervision import monitor_client, stop_child
from .zerotier import join_network, wait_zt_ip


class LobbyClient:
    def __init__(self, ip: str, port: int):
        self.base = f"http://{ip}:{port}"
        self.opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def request(self, method: str, path: str, payload: dict | None = None) -> tuple[int, dict]:
        data = json.dumps(payload).encode() if payload is not None else None
        request = urllib.request.Request(self.base + path, data=data, method=method,
                                         headers={"Content-Type": "application/json"})
        try:
            with self.opener.open(request, timeout=3) as response:
                return response.status, json.load(response)
        except urllib.error.HTTPError as exc:
            try:
                body = json.load(exc)
            except ValueError:
                body = {}
            return exc.code, body if isinstance(body, dict) else {}


def wait_for_assignment(client: LobbyClient, hostname: str, address: str, say=print) -> dict:
    """Join the lobby and wait as long as needed; retries while the server is down."""
    token = None
    last = None
    while True:
        try:
            if token is None:
                code, body = client.request("POST", "/lobby/join", {
                    "protocol": LOBBY_PROTOCOL, "hostname": hostname, "address": address})
                if code == 409:
                    raise ClusterError(body.get("error", "Version incompatible con el servidor."))
                token = body.get("token") if code == 200 else None
                if not isinstance(token, str):
                    raise OSError(f"HTTP {code}")
            code, body = client.request("GET", f"/lobby/{token}")
            if code == 404:
                token = None
                continue
            if code != 200:
                raise OSError(f"HTTP {code}")
            state = body.get("state")
            if state == "assigned":
                return body
            if state == "starting":
                status = f"El servidor esta iniciando el cluster (nodo {body.get('node')})..."
            elif state == "queued":
                status = "El servidor ya inicio un grupo sin este equipo; quedas en cola para la proxima sesion."
            else:
                status = (f"Conectado al lobby de {client.base} ({body.get('clients', '?')} cliente(s)); "
                          "esperando a que el servidor inicie el cluster.")
        except (OSError, ValueError, http.client.HTTPException):
            status = f"Servidor no disponible en {client.base}; reintentando cada {LOBBY_POLL_INTERVAL} s..."
        if status != last:
            say(status)
            last = status
        time.sleep(LOBBY_POLL_INTERVAL)


def run_assignment(binary: Path, assignment: dict, ip: str, port: int, hostname: str) -> int:
    try:
        node, nodes = int(assignment["node"]), int(assignment["nodes"])
        port_name = str(assignment["port_name"])
    except (KeyError, TypeError, ValueError) as exc:
        raise ClusterError("El servidor envio una asignacion incompleta.") from exc
    if not (1 <= node < nodes <= 1024) or not port_name:
        raise ClusterError("El servidor envio una asignacion invalida.")
    print(f"Nodo asignado: {node} de {nodes} (incluido el servidor). Conectando por MPI...", flush=True)
    mode = assignment.get("interactive")
    if mode == 0:
        return run_binary(binary, ["--client", "--id", str(node), "--clients", str(nodes - 1),
                                   "--port-name", port_name, "--steps", str(int(assignment.get("steps", 30)))])
    session_id = assignment.get("session_id")
    if mode != INTERACTIVE_PROTOCOL or not isinstance(session_id, str) or len(session_id) != 32:
        raise ClusterError("El servidor no ofrece el protocolo interactivo compatible.",
                           "Compila conway_cluster con la misma versión en ambos equipos.")
    with subprocess.Popen(
        [str(binary), "--client", "--interactive", "--id", str(node), "--clients", str(nodes - 1),
         "--port-name", port_name, "--hostname", hostname, "--address", announced_ip(ip)],
        stdout=subprocess.PIPE, stdin=subprocess.DEVNULL, bufsize=0,
    ) as child:
        try:
            return monitor_client(child, f"http://{ip}:{port}/health/{session_id}/{node}", session_id,
                                  report_progress=assignment.get("progress") == PROGRESS_PROTOCOL)
        finally:
            stop_child(child)


def cmd_client(args) -> int:
    config = {}
    if args.server_ip is None:
        config = load_config(args.config)
        if config.get("role") == "server":
            raise ClusterError(
                "Este nodo esta configurado como servidor.",
                "Ejecuta `python3 cluster.py server` o reconfigura con init.",
            )
    server_ip = args.server_ip or config.get("server_ip")
    port = args.http_port or int(config.get("http_port", DEFAULT_HTTP_PORT))
    try:
        ip = str(ipaddress.IPv4Address(server_ip or ""))
    except ValueError as exc:
        raise ClusterError("La IP del servidor debe ser una IPv4.", "Usa --server-ip <IP ZeroTier>.") from exc
    if not 1 <= port <= 65535:
        raise ClusterError("El puerto debe estar entre 1 y 65535.")
    if config.get("network_id") and not args.skip_zerotier:
        join_network(config["network_id"], False)
        print(f"ZeroTier listo: {wait_zt_ip()}")
    if args.node_id is not None:
        print("AVISO: --node-id ya no es necesario; el servidor asigna el numero de nodo al iniciar.")
    binary = ensure_binary(args.binary)
    client = LobbyClient(ip, port)
    hostname = socket.gethostname()
    while True:
        assignment = wait_for_assignment(client, hostname, announced_ip(ip),
                                         say=lambda text: print(text, flush=True))
        try:
            code = run_assignment(binary, assignment, ip, port, hostname)
        except ClusterError as exc:
            if args.once:
                raise
            print(f"ERROR: {exc.message}", file=sys.stderr, flush=True)
            code = 2
        if args.once:
            return code
        print("Volviendo al lobby; esperando la próxima sesión del servidor...", flush=True)
