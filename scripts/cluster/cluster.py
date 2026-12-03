#!/usr/bin/env python3
"""Bootstrap minimo del cluster de Conway Parallel.

Python prepara la red y lanza los procesos; el binario C++ forma el
MPI_Comm. No usa SSH ni mpirun entre nodos.

Uso:
    python3 cluster.py init
    python3 cluster.py doctor
    python3 cluster.py server
    python3 cluster.py client
    python3 cluster.py netcheck [IP_ZT ...]

Prueba local sin ZeroTier:
    python3 cluster.py --skip-zerotier --config /tmp/n0.json init ...
"""

import argparse
import getpass
import http.client
import ipaddress
import json
import os
import secrets
import shlex
import select
import selectors
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

DEFAULT_CONFIG = Path.home() / ".config" / "conway" / "cluster.json"
SCRIPT_DIR = Path(__file__).resolve().parent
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


class Lobby:
    """Clients waiting for the server to start the group; no fixed size, no deadline.

    A client joins (gets a token) and polls periodically; each poll is its
    heartbeat. Clients that stop polling for `timeout` seconds before the
    start disappear. start() freezes the group with the clients present at
    that moment and numbers them 1..N-1 in arrival order; clients that
    arrive later stay queued for the next session.
    """

    def __init__(self, timeout: float = HEALTH_TIMEOUT, clock=time.monotonic):
        self._lock = threading.Lock()
        self._clock = clock
        self._timeout = timeout
        self._entries: dict[str, dict] = {}
        self._order = 0
        self._started = False
        self.version = 0

    def _changed(self) -> None:
        self.version += 1

    def join(self, hostname: str, address: str) -> str:
        token = secrets.token_hex(16)
        with self._lock:
            self._order += 1
            self._entries[token] = {"hostname": printable(hostname, 64) or "sin nombre",
                                    "address": printable(address, 45), "seen": self._clock(),
                                    "order": self._order, "node": None, "assignment": None}
            self._changed()
        return token

    def leave(self, token: str) -> bool:
        with self._lock:
            entry = self._entries.get(token)
            if entry is None or entry["node"] is not None:
                return False
            del self._entries[token]
            self._changed()
            return True

    def poll(self, token: str) -> dict | None:
        """Heartbeat + state for a client; None means the token is unknown (join again)."""
        with self._lock:
            entry = self._entries.get(token)
            if entry is None:
                return None
            entry["seen"] = self._clock()
            if entry["assignment"] is not None:
                return {"state": "assigned", **entry["assignment"]}
            if entry["node"] is not None:
                return {"state": "starting", "node": entry["node"]}
            waiting = sum(1 for e in self._entries.values() if e["node"] is None)
            return {"state": "queued" if self._started else "waiting", "clients": waiting}

    def expire(self) -> bool:
        """Drop waiting clients without a recent poll. Started ones belong to MPI now."""
        now = self._clock()
        with self._lock:
            stale = [t for t, e in self._entries.items()
                     if e["node"] is None and now - e["seen"] >= self._timeout]
            for token in stale:
                del self._entries[token]
            if stale:
                self._changed()
            return bool(stale)

    @property
    def started(self) -> bool:
        with self._lock:
            return self._started

    def peers(self) -> list[dict]:
        with self._lock:
            entries = sorted(self._entries.values(), key=lambda e: e["order"])
            result = []
            for e in entries:
                if e["node"] is not None:
                    state = f"Nodo {e['node']}"
                elif self._started:
                    state = "En cola"
                else:
                    state = "En lobby"
                result.append({"hostname": e["hostname"], "address": e["address"],
                               "state": state, "node": e["node"]})
            return result

    def waiting_count(self) -> int:
        with self._lock:
            return sum(1 for e in self._entries.values() if e["node"] is None)

    def start(self, minimum: int = MIN_LOBBY_CLIENTS) -> dict[int, dict]:
        """Freeze the group. Returns {node: peer} for nodes 1..N-1."""
        with self._lock:
            if self._started:
                raise LobbyError("El cluster ya se esta iniciando.")
            present = sorted((e for e in self._entries.values() if e["node"] is None),
                             key=lambda e: e["order"])
            if len(present) < minimum:
                raise LobbyError(f"Se necesita al menos {minimum} cliente conectado "
                                 f"({minimum + 1} nodos con el servidor); hay {len(present)}.")
            self._started = True
            group = {}
            for node, entry in enumerate(present, start=1):
                entry["node"] = node
                group[node] = {"hostname": entry["hostname"], "address": entry["address"]}
            self._changed()
            return group

    def assign(self, ports: dict[str, str], details: dict) -> None:
        """Publish each started client's MPI port; clients pick it up on their next poll."""
        with self._lock:
            nodes = 1 + sum(1 for e in self._entries.values() if e["node"] is not None)
            for entry in self._entries.values():
                if entry["node"] is not None:
                    entry["assignment"] = {"node": entry["node"], "nodes": nodes,
                                           "port_name": ports[str(entry["node"])], **details}
            self._changed()

    def reset(self) -> None:
        """Reopen after a session: started clients re-join when their MPI ends."""
        with self._lock:
            self._entries = {t: e for t, e in self._entries.items() if e["node"] is None}
            now = self._clock()
            for entry in self._entries.values():
                entry["seen"] = max(entry["seen"], now - self._timeout / 2)
            self._started = False
            self._changed()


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


def run(cmd: list[str], **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, text=True, **kwargs)


AUTHTOKEN_HELP = (
    "zerotier-cli no responde con tu usuario normal. Copia el token una vez "
    "(en el host, no dentro del contenedor):\n"
    "  sudo cp /var/lib/zerotier-one/authtoken.secret ~/.zeroTierOneAuthToken\n"
    "  sudo chown \"$USER\" ~/.zeroTierOneAuthToken && chmod 600 ~/.zeroTierOneAuthToken"
)


def zerotier_command() -> list[str]:
    """Command prefix for zerotier-cli.

    CONWAY_ZEROTIER_CLI overrides it (e.g. "distrobox-host-exec zerotier-cli"
    inside a distrobox container); otherwise zerotier-cli from PATH, or the
    host's one through distrobox-host-exec when only that is available.
    """
    override = os.environ.get("CONWAY_ZEROTIER_CLI", "").strip()
    if override:
        command = shlex.split(override)
        if not shutil.which(command[0]):
            raise ClusterError(
                f"CONWAY_ZEROTIER_CLI apunta a un comando inexistente: {command[0]}",
                "Corrige la variable, por ejemplo: export CONWAY_ZEROTIER_CLI='distrobox-host-exec zerotier-cli'",
            )
        return command
    path = shutil.which("zerotier-cli")
    if path:
        return [path]
    if shutil.which("distrobox-host-exec"):
        return ["distrobox-host-exec", "zerotier-cli"]
    raise ClusterError(
        "ZeroTier no esta instalado o zerotier-cli no esta en el PATH.",
        "Instala con: curl -s https://install.zerotier.com | sudo bash. Si ZeroTier esta en el host "
        "de un contenedor, exporta CONWAY_ZEROTIER_CLI='distrobox-host-exec zerotier-cli'.",
    )


def run_zerotier(arguments: list[str]) -> subprocess.CompletedProcess:
    """Run zerotier-cli as the normal user; `sudo -n` only if it needs no password."""
    command = zerotier_command() + arguments
    try:
        result = run(command, capture_output=True)
    except OSError as exc:
        raise ClusterError(f"No se pudo ejecutar `{shlex.join(command)}`: {exc}.") from exc
    if result.returncode != 0 and shutil.which("sudo") and command[0] != "distrobox-host-exec":
        try:
            elevated = run(["sudo", "-n"] + command, capture_output=True)
        except OSError:
            elevated = None
        if elevated is not None and elevated.returncode == 0:
            return elevated
    return result


def zerotier_failure(command: list[str], result: subprocess.CompletedProcess, what: str) -> ClusterError:
    detail = (result.stderr or result.stdout or "").strip() or "sin salida"
    lowered = detail.lower()
    action = (AUTHTOKEN_HELP if "authtoken" in lowered or "permission" in lowered or
              "unable to read" in lowered or "missing" in lowered else
              "Revisa que el servicio zerotier-one este activo (sudo systemctl status zerotier-one).")
    return ClusterError(
        f"{what}: `{shlex.join(command)}` termino con codigo {result.returncode}: {detail}",
        action,
    )


def zt_networks() -> list[dict]:
    command = zerotier_command() + ["-j", "listnetworks"]
    result = run_zerotier(["-j", "listnetworks"])
    if result.returncode != 0:
        raise zerotier_failure(command, result, "No se pudo consultar las redes de ZeroTier")
    try:
        networks = json.loads(result.stdout)
    except ValueError as exc:
        raise ClusterError(f"`{shlex.join(command)}` devolvio una respuesta no JSON: {result.stdout.strip()[:200]}") from exc
    return networks if isinstance(networks, list) else []


def network_status(networks: list[dict], network_id: str) -> str | None:
    wanted = network_id.strip().lower()
    for network in networks:
        if str(network.get("nwid", network.get("id", ""))).lower() == wanted:
            return str(network.get("status", "")).upper() or "DESCONOCIDO"
    return None


def zt_ip() -> str | None:
    result = run(["ip", "-o", "-4", "addr", "show"], capture_output=True)
    for line in result.stdout.splitlines():
        parts = line.split()
        if len(parts) < 4 or not parts[1].startswith("zt"):
            continue
        if "inet" in parts:
            return parts[parts.index("inet") + 1].split("/")[0]
    return None


def wait_zt_ip(timeout: int = 120) -> str:
    for _ in range(timeout):
        ip = zt_ip()
        if ip:
            return ip
        time.sleep(1)
    raise ClusterError(
        "ZeroTier no tiene IP en este nodo.",
        "El nodo aun no esta autorizado. Ejecuta el servidor para autorizarlo "
        "o autorizalo en el panel de ZeroTier.",
    )


def join_network(network_id: str, skip: bool) -> None:
    if skip:
        return
    status = network_status(zt_networks(), network_id)
    if status == "OK":
        print(f"ZeroTier: ya unido a {network_id}")
        return
    if status is not None:
        # Already joined: joining again does not change authorization.
        print(f"AVISO: la red {network_id} esta en estado {status}; autoriza este nodo en el panel de ZeroTier.")
        return
    command = zerotier_command() + ["join", network_id]
    result = run_zerotier(["join", network_id])
    if result.returncode != 0 and "already" not in (result.stdout + result.stderr).lower():
        raise zerotier_failure(command, result, f"No se pudo unir a la red {network_id}")
    print(f"ZeroTier: unido a {network_id}")


def zt_members(network_id: str, token: str) -> list[dict]:
    request = urllib.request.Request(
        f"{ZT_API}/network/{network_id}/member",
        headers={"Authorization": f"Bearer {token}"},
    )
    with urllib.request.urlopen(request, timeout=15) as response:
        return json.load(response)


def authorize_pending(config: dict, timeout: int = 30) -> None:
    """Autoriza a los miembros pendientes, incluido el propio servidor.

    Se ejecuta antes de esperar la IP local para evitar el bloqueo cuando la
    red es privada y el nodo servidor todavia no esta autorizado.
    """
    token = config.get("api_token", "")
    if not token:
        print("AVISO: no hay API token; autoriza este nodo en el panel de ZeroTier.")
        return

    network_id = config["network_id"]
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            members = zt_members(network_id, token)
        except (urllib.error.HTTPError, urllib.error.URLError, OSError) as exc:
            print(f"AVISO: no se pudo consultar ZeroTier: {exc}")
            time.sleep(2)
            continue

        pending = [
            m for m in members if not m.get("config", {}).get("authorized", False)
        ]
        if not pending:
            return
        for member in pending:
            member_id = member["id"]
            request = urllib.request.Request(
                f"{ZT_API}/network/{network_id}/member/{member_id}",
                data=json.dumps({"config": {"authorized": True}}).encode(),
                headers={
                    "Authorization": f"Bearer {token}",
                    "Content-Type": "application/json",
                },
                method="POST",
            )
            urllib.request.urlopen(request, timeout=15).read()
            print(f"Autorizando nodo {member_id}...")
        return

    print("AVISO: no se pudo confirmar la autorizacion del nodo servidor.")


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


def cmd_init(args) -> int:
    config = init_config(args)
    save_config(args.config, config)

    print(f"Configuracion guardada en {args.config}")
    print(f"Rol: {config['role']}")
    print(f"Red: {config['network_id']}")
    print("Nodos: se deciden al pulsar «Iniciar cluster» en el servidor")
    print("Siguiente paso: python3 cluster.py doctor")
    return 0


def cmd_doctor(args) -> int:
    config = load_config(args.config)
    errors = 0

    if args.skip_zerotier:
        print("[OK   ] ZeroTier: omitido")
    else:
        try:
            status = network_status(zt_networks(), config["network_id"])
            print(f"[{'OK   ' if status == 'OK' else 'AVISO'}] ZeroTier red {config['network_id']}: {status or 'sin unir'}")
            ip = zt_ip()
            if ip:
                print(f"[OK   ] ZeroTier: {ip}")
            else:
                print("[ERROR] ZeroTier: sin IP; falta autorizacion")
                errors += 1
        except ClusterError as exc:
            print(f"[ERROR] ZeroTier: {exc.message}")
            errors += 1

    interfaces = zt_interfaces()
    for name, mtu in interfaces:
        print(f"[OK   ] Interfaz {name}: MTU {mtu}")
    server_ip = config.get("server_ip")
    if config.get("role") == "client" and server_ip and not args.skip_zerotier:
        lines, _ = mtu_report(server_ip, interfaces)
        print("\n".join(lines))

    compiler = os.environ.get("MPICXX", "mpicxx")
    if not shutil.which(compiler):
        print(f"[ERROR] MPICH: no se encontro {compiler}")
        errors += 1
    else:
        shown = run([compiler, "-show"], capture_output=True).stdout.lower()
        is_mpich = "mpich" in shown or "mpich" in compiler.lower()
        if is_mpich:
            print("[OK   ] MPICH")
        else:
            print("[ERROR] mpicxx no apunta a MPICH")
            errors += 1

    if shutil.which("nvidia-smi"):
        print("[OK   ] CUDA: nvidia-smi disponible")
    else:
        print("[AVISO] CUDA: no se encontro nvidia-smi")

    if errors:
        print("\nRevisa los ERROR antes de iniciar el cluster.")
        return 1

    print("\nTodo listo.")
    return 0


def wsl_networking_mode() -> str | None:
    """None outside WSL; otherwise "mirrored", "nat" or "desconocido"."""
    try:
        release = Path("/proc/sys/kernel/osrelease").read_text().lower()
    except OSError:
        return None
    if "microsoft" not in release:
        return None
    if shutil.which("wslinfo"):
        result = run(["wslinfo", "--networking-mode"], capture_output=True)
        mode = result.stdout.strip().lower()
        if result.returncode == 0 and mode:
            return mode
    return "desconocido"


def zerotier_peer_links(peers: list[dict]) -> list[tuple[str, str, int | None]]:
    """(address, DIRECT|RELAY, latency ms) for every LEAF peer of `zerotier-cli -j peers`."""
    links = []
    for peer in peers:
        if peer.get("role", "LEAF") != "LEAF":
            continue
        direct = any(path.get("active") or path.get("preferred") for path in peer.get("paths") or [])
        latency = peer.get("latency")
        links.append((str(peer.get("address", "?")), "DIRECT" if direct else "RELAY",
                      latency if isinstance(latency, int) and latency >= 0 else None))
    return links


def ping_rtt_ms(output: str) -> float | None:
    """Average RTT from iputils/busybox ping summary lines."""
    for line in output.splitlines():
        if "min/avg/max" in line and "=" in line:
            try:
                return float(line.split("=", 1)[1].strip().split("/")[1])
            except (IndexError, ValueError):
                return None
    return None


# ICMP payloads for packets of 1200, 1280, 1400 and 1500 bytes (payload + 28).
MTU_PROBE_PAYLOADS = (1172, 1252, 1372, 1472)
MTU_FALLBACK_PAYLOAD = 1072  # 1100-byte packets, when even 1200 is lost.
ICMP_OVERHEAD = 28


def zt_interfaces() -> list[tuple[str, int]]:
    """(name, mtu) of every ZeroTier interface (zt*) from `ip -o link show`."""
    try:
        result = run(["ip", "-o", "link", "show"], capture_output=True)
    except OSError:
        return []
    interfaces = []
    for line in result.stdout.splitlines():
        parts = line.split()
        if len(parts) < 2 or not parts[1].startswith("zt"):
            continue
        name = parts[1].rstrip(":").split("@")[0]
        try:
            mtu = int(parts[parts.index("mtu") + 1])
        except (ValueError, IndexError):
            continue
        interfaces.append((name, mtu))
    return interfaces


def ping_df(ip: str, payload: int) -> bool | None:
    """True if a packet with Don't Fragment and this ICMP payload gets a reply; None if unsupported."""
    try:
        result = run(["ping", "-M", "do", "-s", str(payload), "-c", "3", "-W", "2", "-q", ip], capture_output=True)
    except OSError:
        return None
    if result.returncode == 0:
        return True
    error = (result.stderr or "").lower()
    if "invalid" in error or "usage" in error or "unrecognized" in error:
        return None
    return False


def probe_path_mtu(ip: str, interface_mtu: int) -> tuple[int | None, int | None] | None:
    """(largest packet that passes, smallest that is lost), in bytes; None if ping lacks -M do."""
    largest_ok = smallest_lost = None
    sizes = sorted({p for p in MTU_PROBE_PAYLOADS if p + ICMP_OVERHEAD <= interface_mtu}
                   | {interface_mtu - ICMP_OVERHEAD})
    for payload in sizes:
        passed = ping_df(ip, payload)
        if passed is None:
            return None
        if not passed:
            smallest_lost = payload + ICMP_OVERHEAD
            break
        largest_ok = payload + ICMP_OVERHEAD
    if largest_ok is None and smallest_lost is not None:
        passed = ping_df(ip, MTU_FALLBACK_PAYLOAD)
        if passed:
            largest_ok = MTU_FALLBACK_PAYLOAD + ICMP_OVERHEAD
    return largest_ok, smallest_lost


def mtu_report(ip: str, interfaces: list[tuple[str, int]]) -> tuple[list[str], int]:
    """Printable lines and warning count for the effective MTU towards one peer."""
    if not interfaces:
        return ([f"[AVISO] MTU hacia {ip}: no hay interfaz zt* en este sistema (ZeroTier en Windows?); "
                 "no se comprobo."], 1)
    name, mtu = interfaces[0]
    probe = probe_path_mtu(ip, mtu)
    if probe is None:
        return ([f"[AVISO] MTU hacia {ip}: este ping no admite `-M do`; instala iputils-ping para comprobarlo."], 1)
    largest_ok, smallest_lost = probe
    if smallest_lost is None:
        return ([f"[OK   ] MTU hacia {ip}: pasan paquetes de {largest_ok} bytes (interfaz {name}, MTU {mtu})."], 0)
    if largest_ok is None:
        return ([f"[ERROR] MTU hacia {ip}: se pierden incluso paquetes de {MTU_FALLBACK_PAYLOAD + ICMP_OVERHEAD} "
                 f"bytes con DF (interfaz {name}, MTU {mtu}).",
                 "        Revisa la ruta (netcheck sin RELAY, firewall) antes de ajustar el MTU."], 1)
    return ([
        f"[AVISO] MTU hacia {ip}: pasan paquetes de {largest_ok} bytes y se pierden los de {smallest_lost} "
        f"(interfaz {name} con MTU {mtu}).",
        "        Con paquetes grandes TCP se queda colgado (p. ej. en \"simulation begin\").",
        "        Ejecuta en ESTE equipo y en el otro (Linux/WSL):",
        f"          sudo ip link set dev {name} mtu {largest_ok}",
        "        Se pierde al reiniciar ZeroTier o WSL: vuelve a aplicarlo tras reiniciar.",
    ], 1)


def cmd_netcheck(args) -> int:
    warnings = 0
    mode = wsl_networking_mode()
    if mode is None:
        print("[OK   ] Linux nativo (sin NAT de WSL)")
    elif mode == "mirrored":
        print("[OK   ] WSL2 en modo mirrored")
    else:
        warnings += 1
        print(f"[AVISO] WSL2 con red '{mode}': ZeroTier queda detras del NAT de Windows y suele caer a RELAY.")
        print("        Solucion: en Windows, %UserProfile%\\.wslconfig con [wsl2] networkingMode=mirrored,")
        print("        luego `wsl --shutdown` y reiniciar ZeroTier. Alternativa: ZeroTier instalado en Windows.")

    if not args.skip_zerotier:
        peers = None
        result = run_zerotier(["-j", "peers"])
        if result.returncode == 0:
            try:
                peers = json.loads(result.stdout)
            except ValueError:
                peers = None
        if peers is None:
            warnings += 1
            print("[AVISO] No se pudo leer `zerotier-cli -j peers`.")
            print("        " + AUTHTOKEN_HELP.replace("\n", "\n        "))
        else:
            links = zerotier_peer_links(peers)
            if not links:
                print("[AVISO] ZeroTier no ve otros nodos todavia.")
            for address, link, latency in links:
                shown = f"{latency} ms" if latency is not None else "sin medir"
                if link == "RELAY":
                    warnings += 1
                print(f"[{'OK   ' if link == 'DIRECT' else 'AVISO'}] Par {address}: {link}, latencia {shown}")
            if any(link == "RELAY" for _, link, _ in links):
                print("        RELAY = trafico por servidores de ZeroTier: mucha latencia y ~decenas de KB/s.")
                print("        Pongan los equipos en la misma red/hotspot y usen WSL mirrored para lograr DIRECT.")

    rtts = []
    interfaces = zt_interfaces()
    for name, mtu in interfaces:
        print(f"[OK   ] Interfaz {name}: MTU {mtu}")
    for ip in args.ips:
        result = run(["ping", "-c", str(args.count), "-q", ip], capture_output=True)
        rtt = ping_rtt_ms(result.stdout)
        if rtt is None:
            warnings += 1
            print(f"[ERROR] ping {ip}: sin respuesta")
            continue
        rtts.append(rtt)
        print(f"[{'OK   ' if rtt < 20 else 'AVISO'}] ping {ip}: RTT medio {rtt:.1f} ms")
        if not args.skip_mtu:
            lines, count = mtu_report(ip, interfaces)
            warnings += count
            print("\n".join(lines))
    if rtts:
        worst = max(rtts)
        # Original loop: two chained Sendrecv per generation (~1 RTT); ghost
        # zones of depth k: one non-blocking exchange (~RTT/2) every k generations.
        print(f"\nCoste de red estimado por generacion: ~{worst:.1f} ms con CONWAY_CLUSTER_HALO_DEPTH=0, "
              f"~{worst / 2 / 16:.2f} ms con la profundidad por defecto (16).")

    print("\nRed lista para el benchmark." if not warnings else f"\n{warnings} aviso(s) de red.")
    return 0 if not warnings else 1


class ClusterHandler(BaseHTTPRequestHandler):
    """Lobby, plan and per-session health endpoints shared by both servers."""

    def _json(self, code: int, payload: dict) -> None:
        body = json.dumps(payload).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        if self.path == "/lobby/join":
            try:
                length = int(self.headers.get("Content-Length") or 0)
                data = json.loads(self.rfile.read(length)) if 0 < length <= 4096 else None
            except ValueError:
                data = None
            if not isinstance(data, dict):
                self._json(400, {"error": "Solicitud de lobby invalida."})
                return
            if data.get("protocol") != LOBBY_PROTOCOL:
                self._json(409, {"error": "Version de cluster.py incompatible con el servidor: "
                                          "actualiza el proyecto (git pull) en ambos equipos."})
                return
            address = printable(data.get("address"), 45) or self.client_address[0]
            self._json(200, {"token": self.server.lobby.join(data.get("hostname", ""), address)})
            return
        parts = self.path.strip("/").split("/")
        if len(parts) == 3 and parts[0] == "lobby" and parts[2] == "leave":
            self._json(200, {"left": self.server.lobby.leave(parts[1])})
            return
        self.send_error(404)

    def do_GET(self):
        if self.path.startswith("/lobby/"):
            state = self.server.lobby.poll(self.path[len("/lobby/"):])
            if state is None:
                self._json(404, {"error": "Cliente desconocido; vuelve a unirte."})
            else:
                self._json(200, state)
            return
        if self.path.startswith("/health/"):
            path, _, query = self.path.partition("?")
            parts = path.split("/", 3)
            if len(parts) != 4:
                self.send_error(404)
                return
            _, _, session_id, node = parts
            with self.server.heartbeat_lock:
                known = session_id == self.server.session_id and node in self.server.heartbeats
            if not known:
                self.send_error(404)
                return
            worker = self.server.worker
            if worker is None or worker.poll() is not None:
                self.send_error(503)
                return
            report = parse_progress_query(query)
            with self.server.heartbeat_lock:
                self.server.heartbeats[node] = time.monotonic()
                if report:  # Older clients send nothing: the node shows no live data.
                    self.server.node_progress[node] = report
            payload, content_type = session_id.encode(), "text/plain"
        elif self.path == "/plan.json":
            try:
                payload = self.server.plan_path.read_bytes()
            except FileNotFoundError:
                self.send_error(404)
                return
            content_type = "application/json"
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def log_message(self, *args):
        pass


def make_cluster_server(ip: str, port: int, plan_path: Path) -> ThreadingHTTPServer:
    server = ThreadingHTTPServer((ip, port), ClusterHandler)
    server.daemon_threads = True
    server.lobby = Lobby()
    server.plan_path = plan_path
    server.session_id = ""
    server.worker = None
    server.heartbeat_lock = threading.Lock()
    server.heartbeats = {}
    server.node_progress = {}
    server.node_names = {}
    server.group = {}
    return server


def plan_ports(plan: dict, nodes: int) -> dict[str, str]:
    clients = plan.get("clients")
    if (plan.get("nodes") != nodes or not isinstance(clients, dict) or
            set(clients) != {str(i) for i in range(1, nodes)} or
            any(not isinstance(item, dict) or not item.get("port_name") for item in clients.values())):
        raise ClusterError("Publicando plan: el plan está incompleto.")
    return {node: item["port_name"] for node, item in clients.items()}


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


def ui_message(*fields) -> None:
    print("\t".join("".join(c if c.isprintable() else " " for c in str(field))
                    for field in fields), flush=True)


def ui_defaults(args) -> int:
    try:
        config = load_config(args.config) if args.config.exists() else {}
        if not isinstance(config, dict):
            raise ValueError("se esperaba un objeto JSON")
        ui_message("DEFAULTS", config.get("server_ip") or zt_ip() or "",
                   config.get("http_port", DEFAULT_HTTP_PORT))
        return 0
    except (OSError, ValueError) as exc:
        ui_message("DONE", "ERROR", f"No se pudo leer la configuración inicial: {exc}")
        return 2


def announced_ip(destination: str) -> str:
    if ipaddress.IPv4Address(destination).is_loopback:
        return destination
    try:
        result = run(["ip", "-o", "-4", "route", "get", destination], capture_output=True)
    except OSError:
        return ""
    tokens = result.stdout.split()
    fields = dict(zip(tokens, tokens[1:]))
    if fields.get("dev", "").startswith("zt"):
        return fields.get("src", "")
    return ""


def stall_warning_seconds() -> float:
    value = os.environ.get("CONWAY_CLUSTER_STALL_WARN", "")
    try:
        seconds = float(value) if value else DEFAULT_STALL_WARNING
    except ValueError:
        seconds = DEFAULT_STALL_WARNING
    return seconds if seconds > 0 else DEFAULT_STALL_WARNING


class StageWatch:
    """Warns when a Benchmark stage of this client shows no progress for too long.

    The client rank prints "Benchmark #id: <stage>" at each stage. A stage that
    stays open longer than max(N, 3 x its expected compute time) gets a warning
    with the commands that diagnose the usual cause (ZeroTier MTU).
    """

    def __init__(self, server_ip: str, limit: float, clock=time.monotonic, say=print):
        self.server_ip, self.limit, self.clock, self.say = server_ip, limit, clock, say
        self.stage = None
        self.since = self.next_warning = self.budget = 0.0

    def line(self, text: str) -> None:
        if not text.startswith("Benchmark #") or ": " not in text:
            return
        stage = text.split(": ", 1)[1]
        if stage.startswith("completado"):
            self.stage = None
            return
        if stage.startswith("avance"):
            if self.stage is not None:
                self.since = self.clock()
                self.next_warning = self.since + self.budget
            return
        expected = 0.0
        words = stage.split()
        if stage.startswith("simulación de") and len(words) >= 6 and "x" in words[5]:
            try:
                rows, width = (int(v) for v in words[5].split("x", 1))
                expected = int(words[2]) * rows * width * STALL_NS_PER_CELL * 1e-9
            except ValueError:
                expected = 0.0
        self.stage, self.since = stage, self.clock()
        self.budget = max(self.limit, 3 * expected)
        self.next_warning = self.since + self.budget

    def check(self) -> None:
        now = self.clock()
        if self.stage is None or now < self.next_warning:
            return
        interface = next(iter(zt_interfaces()), ("ztXXXXXXXX", 0))[0]
        self.say(f"AVISO: sin progreso en «{self.stage}» desde hace {now - self.since:.0f} s.\n"
                 "  En tableros grandes puede ser normal; si no avanza, la causa mas comun es el MTU de\n"
                 "  ZeroTier (se pierden los paquetes grandes y TCP reintenta con backoff). Comprueba:\n"
                 f"    ss -tni dst {self.server_ip}        (retrans/backoff altos = paquetes perdidos)\n"
                 f"    python3 scripts/cluster/cluster.py netcheck {self.server_ip}\n"
                 f"  Arreglo habitual, en este equipo y en el servidor: sudo ip link set dev {interface} mtu 1200")
        self.next_warning = now + self.limit


class ClientProgress:
    """This client's Benchmark stage and generation progress, from its rank's stdout lines."""

    def __init__(self):
        self.fields = {}

    def line(self, text: str) -> None:
        if not text.startswith("Benchmark #") or ": " not in text:
            return
        head, stage = text.split(": ", 1)
        try:
            bench = int(head[len("Benchmark #"):])
        except ValueError:
            return
        if self.fields.get("id") != bench:
            self.fields = {"id": bench}
        f = self.fields
        numbers = [w.rstrip(",)") for w in stage.replace("/", " ").replace("(", " ").split()]
        values = [v for v in numbers if v.replace(".", "", 1).isdigit()]
        if stage.startswith("reparto"):
            f.update(stage="reparto", done=0)
        elif stage.startswith("simulación de") and values:
            f.update(stage="simulacion", done=0, total=int(values[0]))
        elif stage.startswith("avance") and len(values) >= 4:
            f.update(stage="simulacion", done=int(values[0]), total=int(values[1]),
                     compute=float(values[2]), halo=float(values[3]))
        elif stage.startswith("recolección"):
            f.update(stage="recoleccion")
            if "total" in f:
                f["done"] = f["total"]
        elif stage.startswith("completado") and len(values) >= 2:
            f.update(stage="listo", compute=float(values[0]), halo=float(values[1]))
            if "total" in f:
                f["done"] = f["total"]

    def query(self) -> str:
        return urllib.parse.urlencode(self.fields) if "stage" in self.fields else ""


def parse_progress_query(query: str) -> dict | None:
    """Validated progress fields of a heartbeat; None when absent or malformed."""
    if not query:
        return None
    fields = urllib.parse.parse_qs(query, max_num_fields=16)
    try:
        report = {"id": int(fields["id"][0]), "stage": fields["stage"][0]}
        for key in ("done", "total"):
            if key in fields:
                report[key] = max(0, int(fields[key][0]))
        for key in ("compute", "halo"):
            if key in fields:
                value = float(fields[key][0])
                if not 0 <= value < 1e12:
                    return None
                report[key] = value
    except (KeyError, IndexError, ValueError):
        return None
    return report if report["stage"] in PROGRESS_STAGES else None


class NodeTracker:
    """Per-rank live progress during one Benchmark attempt and how long each rank has not advanced."""

    def __init__(self, clock=time.monotonic):
        self.clock = clock
        self.bench = None
        self.ranks = {}    # rank -> report dict
        self.changed = {}  # rank -> (signature, time of last change)

    def start(self, bench: int, nodes: int) -> None:
        self.bench, self.ranks, self.changed = bench, {}, {}
        now = self.clock()
        for rank in range(nodes):
            self.changed[rank] = (None, now)

    def update(self, rank: int, report: dict) -> None:
        if self.bench is None or report.get("id") != self.bench:
            return
        self.ranks[rank] = report
        signature = (report.get("stage"), report.get("done"))
        if self.changed.get(rank, (None, 0))[0] != signature:
            self.changed[rank] = (signature, self.clock())

    def line(self, nodes: int, threshold: float) -> list:
        """Fields of NODES id threshold count (rank stage done total compute halo stalled_s)*."""
        now = self.clock()
        fields = ["NODES", self.bench, f"{threshold:g}", nodes]
        for rank in range(nodes):
            report = self.ranks.get(rank)
            if report is None:  # Older client or no report yet: empty fields.
                stalled = now - self.changed[rank][1] if rank in self.changed else 0
                fields += [rank, "", "", "", "", "", f"{stalled:.0f}" if rank == 0 else ""]
                continue
            stalled = 0 if report.get("stage") == "listo" else now - self.changed[rank][1]
            fields += [rank, report.get("stage", ""), report.get("done", ""), report.get("total", ""),
                       f"{report['compute']:.0f}" if "compute" in report else "",
                       f"{report['halo']:.0f}" if "halo" in report else "", f"{stalled:.0f}"]
        return fields


def monitor_client(child, health_url, session_id, report_progress=False):
    """Monitor the server out of band, even while the local rank is blocked in MPI."""
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    last_contact = next_probe = time.monotonic()
    join_deadline = last_contact + DEFAULT_TIMEOUT
    pending = b""
    joined = closed = False
    host = urllib.parse.urlsplit(health_url).hostname or "IP_DEL_SERVIDOR"
    watch = StageWatch(host, stall_warning_seconds(),
                       say=lambda text: print(text, file=sys.stderr, flush=True))
    progress = ClientProgress()
    with selectors.DefaultSelector() as selector:
        selector.register(child.stdout, selectors.EVENT_READ)
        while True:
            now = time.monotonic()
            wake = next_probe if joined else min(join_deadline, next_probe)
            if selector.select(max(0, wake - now)):
                chunk = os.read(child.stdout.fileno(), 4096)
                if not chunk:
                    code = child.wait(timeout=1)
                    if code or not closed:
                        raise ClusterError(f"El proceso MPI del cliente terminó ({code}). Cierre colectivo no confirmado.")
                    return code
                sys.stdout.buffer.write(chunk)
                sys.stdout.buffer.flush()
                pending += chunk
                while b"\n" in pending:
                    line, pending = pending.split(b"\n", 1)
                    if line.startswith(b"Grupo listo:"):
                        joined = True
                    elif line == "Sesión cerrada".encode():
                        closed = True
                    elif joined:
                        text = line.decode(errors="replace")
                        watch.line(text)
                        progress.line(text)
                if len(pending) > 8192:
                    pending = pending[-8192:]
            now = time.monotonic()
            watch.check()
            if not joined and now >= join_deadline:
                raise ClusterError("Plazo agotado conectando por MPI. Cierre colectivo no confirmado.")
            if now >= next_probe and not closed:
                try:
                    query = progress.query() if report_progress else ""
                    with opener.open(health_url + (f"?{query}" if query else ""), timeout=1) as response:
                        if response.read(64) == session_id.encode():
                            last_contact = time.monotonic()
                except (OSError, http.client.HTTPException):
                    pass
                next_probe = time.monotonic() + HEALTH_INTERVAL
                if time.monotonic() - last_contact >= HEALTH_TIMEOUT:
                    raise ClusterError("Se perdió la sesión del servidor. Se detuvo el MPI local. Cierre colectivo no confirmado.")
            elif closed:
                next_probe = now + HEALTH_INTERVAL


def stop_child(child):
    if child.poll() is None:
        child.terminate()
        try:
            child.wait(timeout=1)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()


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


class CommandReader:
    """Line commands from the app on stdin, shared by the lobby and the MPI session."""

    def __init__(self, stream):
        self.stream = stream
        self.fd = stream.fileno()
        self.buffer = b""
        self.closed = False

    def read(self) -> list[bytes]:
        chunk = os.read(self.fd, 4096)
        if not chunk:
            self.closed = True
            return [b"CLOSE"]
        self.buffer += chunk
        lines = self.buffer.split(b"\n")
        self.buffer = lines.pop()
        if len(self.buffer) > 4096:
            raise ClusterError("Orden local demasiado larga.")
        if b"CLOSE" in lines:
            # The app asked to close: a failure from now on must not reopen the lobby.
            self.closed = True
        return lines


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


def emit_lobby(lobby: Lobby) -> None:
    peers = lobby.peers()
    fields = []
    for peer in peers:
        fields += [peer["hostname"], peer["address"] or "—", peer["state"]]
    ui_message("LOBBY", len(peers), *fields)


def lobby_phase(server, ui: CommandReader) -> int | None:
    """Wait for the app's START with at least one client; None if the app closed."""
    seen = -1
    while True:
        server.lobby.expire()
        if server.lobby.version != seen:
            seen = server.lobby.version
            emit_lobby(server.lobby)
        if ui.closed:
            return None
        ready, _, _ = select.select([ui.fd], [], [], 0.2)
        if not ready:
            continue
        for command in ui.read():
            if command == b"CLOSE":
                return None
            if command == b"START":
                try:
                    group = server.lobby.start()
                except LobbyError as exc:
                    ui_message("LOBBY_ERROR", str(exc))
                    continue
                server.node_names = {str(node): peer["hostname"] for node, peer in group.items()}
                server.group = group
                return len(group) + 1
            if command:
                ui_message("LOBBY_ERROR", "Esa orden no está disponible en el lobby.")


def bench_diag_dir() -> Path:
    """Fixed, documented folder for the per-session Benchmark diagnostics."""
    override = os.environ.get("CONWAY_CLUSTER_DIAG_DIR")
    return Path(override).expanduser() if override else DEFAULT_CONFIG.parent / "runtime" / "bench-diag"


def open_session_log(log_path, nodes, names):
    """(file, path) for one group session; a temporary file only if the folder fails."""
    if log_path:
        path = Path(log_path)
    else:
        folder = bench_diag_dir()
        stamp = time.strftime("%Y%m%d-%H%M%S")
        path = folder / f"sesion-{stamp}-P{nodes}.log"
        try:
            folder.mkdir(parents=True, exist_ok=True)
            suffix = 1
            while path.exists():
                suffix += 1
                path = folder / f"sesion-{stamp}-P{nodes}-{suffix}.log"
        except OSError:
            return tempfile.TemporaryFile(buffering=0), None
    try:
        log = open(path, "a+b", buffering=0)
    except OSError:
        return tempfile.TemporaryFile(buffering=0), None
    members = " ".join(f"{rank}={name}" for rank, name in sorted(names.items()))
    settings = " ".join(f"{key}={os.environ[key]}" for key in (
        "CONWAY_CLUSTER_BENCH_DIAG", "CONWAY_CLUSTER_HALO_DEPTH", "CONWAY_CLUSTER_BENCH_WINDOW")
        if key in os.environ)
    log.write(f"# Sesion del cluster {time.strftime('%Y-%m-%d %H:%M:%S')} P={nodes} ranks: {members}"
              f"{' ' + settings if settings else ''}\n".encode())
    return log, path


def bench_rank_line(fields, names) -> str | None:
    """Readable per-rank summary from BENCHRANK id rank rows compute halo total prepare collect."""
    try:
        rank = int(fields[2])
        rows, compute, halo, total, prepare, collect = (float(v) for v in fields[3:9])
    except (IndexError, ValueError):
        return None
    host = names.get(rank, "?")
    return (f"[bench id={fields[1]} rank={rank} host={host} resumen] rows={rows:.0f} compute_ms={compute:.1f} "
            f"halo_ms={halo:.1f} transfer_ms={prepare + collect:.1f} reparto_ms={prepare:.1f} "
            f"recoleccion_ms={collect:.1f} total_ms={total:.1f}")


def bench_stage_line(fields) -> str:
    """Stage times of BENCHED id G P width height simulation_ms prepare_ms collect_ms."""
    try:
        simulation, prepare, collect = (float(v) for v in fields[6:9])
        return (f"[bench id={fields[1]} etapas] P={fields[3]} N={fields[4]}x{fields[5]} G={fields[2]} "
                f"reparto_ms={prepare:.1f} simulacion_ms={simulation:.1f} recoleccion_ms={collect:.1f}")
    except (IndexError, ValueError):
        return "[bench] " + " ".join(fields)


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


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Cluster minimo de Conway Parallel")
    parser.add_argument("--config", type=Path, default=DEFAULT_CONFIG)
    parser.add_argument("--skip-zerotier", action="store_true")
    sub = parser.add_subparsers(dest="command", required=True)

    init = sub.add_parser("init", help="Configura este nodo una vez")
    init.add_argument("--role", choices=["server", "client"])
    init.add_argument("--network-id")
    init.add_argument("--api-token")
    init.add_argument("--node-id", type=int)
    init.add_argument("--nodes", type=int)
    init.add_argument("--server-ip")
    init.add_argument("--http-port", type=int)
    init.add_argument("--pattern")
    init.add_argument("--steps", type=int)
    init.set_defaults(func=cmd_init)

    doctor = sub.add_parser("doctor", help="Verifica los requisitos")
    doctor.set_defaults(func=cmd_doctor)

    netcheck = sub.add_parser("netcheck", help="Verifica la ruta de red (DIRECT/RELAY) y la latencia")
    netcheck.add_argument("ips", nargs="*", help="IPs ZeroTier de los demas nodos")
    netcheck.add_argument("--count", type=int, default=10)
    netcheck.add_argument("--skip-mtu", action="store_true", help="No probar el MTU con ping DF")
    netcheck.set_defaults(func=cmd_netcheck)

    server = sub.add_parser("server", help="Inicia el servidor del cluster")
    server.add_argument("--binary", type=Path, default=DEFAULT_BINARY)
    server.set_defaults(func=cmd_server)

    client = sub.add_parser("client", help="Se une como cliente")
    client.add_argument("--binary", type=Path, default=DEFAULT_BINARY)
    client.add_argument("--interactive", action="store_true",
                        help="Compatibilidad: el modo lo decide ahora el servidor")
    client.add_argument("--server-ip")
    client.add_argument("--http-port", type=int)
    client.add_argument("--node-id", type=int, help="Compatibilidad: lo asigna el servidor")
    client.add_argument("--once", action="store_true",
                        help="Termina tras una sesion en vez de volver al lobby")
    client.set_defaults(func=cmd_client)

    defaults = sub.add_parser("ui-defaults")
    defaults.set_defaults(func=ui_defaults)
    session = sub.add_parser("ui-server")
    session.add_argument("--server-ip", required=True)
    session.add_argument("--http-port", type=int, required=True)
    session.add_argument("--nodes", type=int, help="Compatibilidad: el tamaño se decide al iniciar")
    session.add_argument("--work-dir", type=Path, required=True)
    session.add_argument("--binary", type=Path, default=DEFAULT_BINARY)
    session.set_defaults(func=ui_server)

    return parser


def main() -> int:
    # Lobby status lines must reach pipes and logs as they happen.
    sys.stdout.reconfigure(line_buffering=True)
    parser = build_parser()
    args = parser.parse_args()
    try:
        return args.func(args)
    except ClusterError as exc:
        print(f"ERROR: {exc.message}", file=sys.stderr)
        if exc.action:
            print(f"Que hacer: {exc.action}", file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        print("\nCancelado.", file=sys.stderr)
        return 130


if __name__ == "__main__":
    raise SystemExit(main())
