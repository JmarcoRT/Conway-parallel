"""Constantes, errores y utilidades compartidas."""

import os
import subprocess
from pathlib import Path

DEFAULT_CONFIG = Path.home() / ".config" / "conway" / "cluster.json"
SCRIPT_DIR = Path(__file__).resolve().parent.parent
REPO_ROOT = SCRIPT_DIR.parent.parent


def default_binary() -> Path:
    if os.environ.get("CONWAY_CLUSTER_BIN"):
        return Path(os.environ["CONWAY_CLUSTER_BIN"])
    # The Release build is the documented one; build-mpich stays as a fallback.
    for directory in ("build-mpich-release", "build-mpich"):
        candidate = REPO_ROOT / directory / "conway_cluster"
        if candidate.exists():
            return candidate
    return REPO_ROOT / "build-mpich-release" / "conway_cluster"


DEFAULT_BINARY = default_binary()
ZT_API = os.environ.get("CONWAY_ZT_API", "https://my.zerotier.com/api/v1")
DEFAULT_HTTP_PORT = 8080
DEFAULT_TIMEOUT = 300
DEFAULT_BENCH_TIMEOUT = 1800
INTERACTIVE_PROTOCOL = 5
# Live Benchmark progress on the heartbeat (query string). Announced in the
# assignment so that a new client never sends it to an older server.
PROGRESS_PROTOCOL = 1
PROGRESS_STAGES = ("reparto", "simulacion", "recoleccion", "listo")
NODES_INTERVAL = 1.0
HEALTH_INTERVAL = 2
HEALTH_TIMEOUT = 12
# Client warning when a Benchmark stage shows no progress for this long (seconds).
DEFAULT_STALL_WARNING = 60
# Measured sequential cost per cell and generation (Release); scales the warning.
STALL_NS_PER_CELL = 5.0
LOBBY_PROTOCOL = 1
LOBBY_POLL_INTERVAL = 2
MIN_LOBBY_CLIENTS = 1


class ClusterError(Exception):
    def __init__(self, message: str, action: str = "") -> None:
        super().__init__(message)
        self.message = message
        self.action = action


class LobbyError(Exception):
    pass


def printable(value, limit: int) -> str:
    return "".join(c if c.isprintable() and c != "\t" else " " for c in str(value or ""))[:limit].strip()


def run(cmd: list[str], **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, text=True, **kwargs)
