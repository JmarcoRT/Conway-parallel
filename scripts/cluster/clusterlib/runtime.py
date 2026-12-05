"""Binario MPI, plazos y plan de puertos."""

import os
import subprocess
from pathlib import Path

from .common import ClusterError, DEFAULT_BENCH_TIMEOUT


def ensure_binary(binary: Path) -> Path:
    if binary.exists():
        return binary
    raise ClusterError(
        f"No existe el binario del cluster: {binary}",
        "Compila con: cmake --build build-mpich-release --target conway_cluster",
    )


def run_timeout() -> int:
    value = os.environ.get("CONWAY_CLUSTER_RUN_TIMEOUT", "").strip()
    if not value:
        return DEFAULT_BENCH_TIMEOUT
    if not (value.isascii() and value.isdecimal() and int(value) > 0):
        raise ClusterError("CONWAY_CLUSTER_RUN_TIMEOUT debe ser un entero positivo en segundos.")
    return int(value)


def run_binary(binary: Path, args: list[str], timeout: int | None = None) -> int:
    timeout = timeout or run_timeout()
    try:
        return subprocess.run([str(binary)] + args, timeout=timeout).returncode
    except subprocess.TimeoutExpired as exc:
        raise ClusterError(
            f"El proceso MPI no termino en {timeout} segundos.",
            "Revisa que todos los nodos del grupo sigan conectados.",
        ) from exc


def plan_url(config: dict) -> str:
    return f"http://{config['server_ip']}:{config['http_port']}/plan.json"


def plan_ports(plan: dict, nodes: int) -> dict[str, str]:
    clients = plan.get("clients")
    if (plan.get("nodes") != nodes or not isinstance(clients, dict) or
            set(clients) != {str(i) for i in range(1, nodes)} or
            any(not isinstance(item, dict) or not item.get("port_name") for item in clients.values())):
        raise ClusterError("Publicando plan: el plan está incompleto.")
    return {node: item["port_name"] for node, item in clients.items()}
