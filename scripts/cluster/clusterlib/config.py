"""Configuracion local y comando init."""

import getpass
import json
import sys
from pathlib import Path

from .common import ClusterError, DEFAULT_HTTP_PORT, REPO_ROOT


def load_config(path: Path) -> dict:
    if not path.exists():
        raise ClusterError(
            f"No existe la configuracion {path}.",
            "Ejecuta `python3 cluster.py init` una vez en este nodo.",
        )
    with path.open() as f:
        return json.load(f)


def save_config(path: Path, config: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(config, indent=2) + "\n")
    path.chmod(0o600)


def ask(label: str, default: str | None = None) -> str:
    suffix = f" [{default}]" if default else ""
    value = input(f"{label}{suffix}: ").strip()
    return value or (default or "")


def init_config(args) -> dict:
    role = args.role
    if not role:
        if not sys.stdin.isatty():
            raise ClusterError(
                "Falta --role en modo no interactivo.",
                "Usa --role server o --role client.",
            )
        print("Rol de este nodo:")
        print("  1) Servidor")
        print("  2) Cliente")
        role = {"1": "server", "2": "client"}.get(input("Elige 1 o 2: ").strip(), "")

    if role not in ("server", "client"):
        raise ClusterError("Rol no valido.", "Elige server o client.")

    network_id = args.network_id or ask("Network ID de ZeroTier")
    if not network_id:
        raise ClusterError("Falta el network ID.", "Consiguelo en el panel de ZeroTier.")

    server_ip = args.server_ip or ask("IP del servidor en ZeroTier", "10.147.20.1")
    http_port = args.http_port or DEFAULT_HTTP_PORT
    default_pattern = str(REPO_ROOT / "patterns" / "glider.txt")
    pattern = args.pattern
    if not pattern:
        pattern = (
            ask("Patron de Conway", default_pattern)
            if sys.stdin.isatty()
            else default_pattern
        )
    steps = args.steps
    if steps is None:
        steps = int(ask("Pasos a simular", "30")) if sys.stdin.isatty() else 30

    config = {
        "role": role,
        "network_id": network_id,
        "server_ip": server_ip,
        "http_port": http_port,
        "pattern": pattern,
        "steps": steps,
    }

    if role == "server":
        token = args.api_token
        if not token and sys.stdin.isatty():
            token = getpass.getpass(
                "API token de ZeroTier (opcional; Enter para autorizacion manual): "
            ).strip()
        if token:
            config["api_token"] = token
    # The group size and node numbers are decided by the server when it
    # starts the cluster; --nodes/--node-id are accepted for compatibility.
    return config


def cmd_init(args) -> int:
    config = init_config(args)
    save_config(args.config, config)

    print(f"Configuracion guardada en {args.config}")
    print(f"Rol: {config['role']}")
    print(f"Red: {config['network_id']}")
    print("Nodos: se deciden al pulsar «Iniciar cluster» en el servidor")
    print("Siguiente paso: python3 cluster.py doctor")
    return 0
