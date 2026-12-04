"""Comando server: lobby y sesion desde la terminal."""

import json
import select
import subprocess
import sys
import threading
import time
import urllib.error
from pathlib import Path

from .common import ClusterError, DEFAULT_HTTP_PORT, LobbyError, REPO_ROOT
from .config import load_config
from .http_server import make_cluster_server
from .runtime import ensure_binary, plan_ports, run_timeout
from .supervision import stop_child
from .zerotier import authorize_pending, join_network, wait_zt_ip


def auto_authorize(config: dict, stop: threading.Event) -> None:
    while not stop.wait(10):
        try:
            authorize_pending(config, timeout=5)
        except (OSError, urllib.error.URLError, ValueError):
            pass


def terminal_lobby(server, ip: str, port: int) -> dict | None:
    """Text lobby for `cluster.py server`: Enter starts, q quits."""
    print(f"\nLobby abierto en http://{ip}:{port} (sin plazo de espera).")
    print("En cada cliente: python3 scripts/cluster/cluster.py client "
          f"--server-ip {ip} --http-port {port}")
    print("Pulsa Enter para iniciar el cluster (minimo 1 cliente) o escribe q + Enter para salir.")
    seen = -1
    while True:
        server.lobby.expire()
        if server.lobby.version != seen:
            seen = server.lobby.version
            peers = server.lobby.peers()
            print(f"\nNodos conectados: {len(peers)} cliente(s) + servidor")
            for peer in peers:
                print(f"  - {peer['hostname']:<24} {peer['address'] or '—':<16} {peer['state']}")
        ready, _, _ = select.select([sys.stdin], [], [], 0.5)
        if not ready:
            continue
        line = sys.stdin.readline()
        if not line or line.strip().lower() in ("q", "quit", "salir"):
            return None
        try:
            return server.lobby.start()
        except LobbyError as exc:
            print(f"No se puede iniciar: {exc}")


def run_cli_session(server, binary: Path, config: dict, plan_path: Path, runtime_dir: Path, nodes: int) -> int:
    plan_path.unlink(missing_ok=True)
    steps = int(config.get("steps", 30))
    child = subprocess.Popen([
        str(binary), "--server", "--clients", str(nodes - 1), "--plan", str(plan_path),
        "--pattern", str(config.get("pattern", REPO_ROOT / "patterns" / "glider.txt")),
        "--steps", str(steps), "--metrics", str(runtime_dir / "metrics.csv"),
        "--board", str(runtime_dir / "board_final.txt"),
    ])
    server.worker = child
    try:
        deadline = time.monotonic() + 30
        while not plan_path.exists():
            if child.poll() is not None or time.monotonic() >= deadline:
                raise ClusterError("El servidor MPI no publico sus puertos.")
            time.sleep(0.1)
        server.lobby.assign(plan_ports(json.loads(plan_path.read_text()), nodes),
                            {"interactive": 0, "steps": steps})
        print(f"Cluster iniciado con {nodes} nodos; conectando por MPI...")
        return child.wait(timeout=run_timeout())
    except subprocess.TimeoutExpired as exc:
        raise ClusterError(f"El grupo MPI no termino en {run_timeout()} segundos.",
                           "Revisa que ningun cliente se haya desconectado.") from exc
    finally:
        stop_child(child)
        server.worker = None


def cmd_server(args) -> int:
    config = load_config(args.config)
    if config["role"] != "server":
        raise ClusterError(
            "Este nodo esta configurado como cliente.",
            "Ejecuta `python3 cluster.py client` o reconfigura con init.",
        )

    join_network(config["network_id"], args.skip_zerotier)
    if not args.skip_zerotier:
        # El servidor tambien necesita estar autorizado antes de esperar su IP.
        authorize_pending(config)
        print(f"ZeroTier listo: {wait_zt_ip()}")

    runtime_dir = args.config.parent / "runtime"
    runtime_dir.mkdir(parents=True, exist_ok=True)
    plan_path = runtime_dir / "plan.json"
    binary = ensure_binary(args.binary)
    ip, port = config["server_ip"], int(config.get("http_port", DEFAULT_HTTP_PORT))
    stop = threading.Event()
    if config.get("api_token") and not args.skip_zerotier:
        threading.Thread(target=auto_authorize, args=(config, stop), daemon=True).start()
    with make_cluster_server(ip, port, plan_path) as server:
        threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.1}, daemon=True).start()
        try:
            while True:
                group = terminal_lobby(server, ip, port)
                if group is None:
                    return 0
                try:
                    code = run_cli_session(server, binary, config, plan_path, runtime_dir, len(group) + 1)
                    print(f"Sesion terminada (codigo {code}).")
                except ClusterError as exc:
                    print(f"ERROR: {exc.message} Se reabre el lobby.", file=sys.stderr)
                finally:
                    server.lobby.reset()
        finally:
            stop.set()
            server.shutdown()
