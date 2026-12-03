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
import selectors
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

DEFAULT_CONFIG = Path.home() / ".config" / "conway" / "cluster.json"
SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent.parent
DEFAULT_BINARY = Path(
    os.environ.get(
        "CONWAY_CLUSTER_BIN",
        str(SCRIPT_DIR.parent.parent / "build-mpich" / "conway_cluster"),
    )
)
ZT_API = os.environ.get("CONWAY_ZT_API", "https://my.zerotier.com/api/v1")
DEFAULT_HTTP_PORT = 8080
DEFAULT_TIMEOUT = 300
DEFAULT_BENCH_TIMEOUT = 1800
INTERACTIVE_PROTOCOL = 5
HEALTH_INTERVAL = 2
HEALTH_TIMEOUT = 12


class ClusterError(Exception):
    def __init__(self, message: str, action: str = "") -> None:
        super().__init__(message)
        self.message = message
        self.action = action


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

    nodes = args.nodes
    if nodes is None:
        nodes = int(ask("Numero total de nodos", "4"))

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
        "node_id": 0,
        "nodes": nodes,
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
    else:
        node_id = args.node_id
        if node_id is None:
            node_id = int(ask("Numero de este nodo (1..N-1)", "1"))
        if not 1 <= node_id < nodes:
            raise ClusterError(
                f"El nodo debe estar entre 1 y {nodes - 1}.",
                "Revisa el numero de nodo.",
            )
        config["node_id"] = node_id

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


def zerotier_cli() -> str:
    """Kept for callers that only need to know that zerotier-cli exists."""
    return " ".join(zerotier_command())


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


def authorize_members(config: dict, timeout: int = 300) -> None:
    token = config.get("api_token", "")
    if not token:
        print("AVISO: no hay API token; autoriza los nodos en el panel de ZeroTier.")
        return

    network_id = config["network_id"]
    expected = int(config["nodes"])
    deadline = time.time() + timeout

    while time.time() < deadline:
        try:
            members = zt_members(network_id, token)
        except urllib.error.HTTPError as exc:
            if exc.code in (401, 403):
                raise ClusterError(
                    "El API token de ZeroTier no es valido o expiro.",
                    "Genera uno nuevo en https://my.zerotier.com/account "
                    "y vuelve a ejecutar init.",
                )
            raise ClusterError(
                f"ZeroTier respondio HTTP {exc.code}.",
                "Revisa el network ID y el estado del servicio.",
            )
        except OSError as exc:
            raise ClusterError(
                f"No se pudo consultar ZeroTier: {exc}.",
                "Revisa la conexion a internet.",
            )

        for member in members:
            if not member.get("config", {}).get("authorized", False):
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

        authorized = sum(
            1 for m in members if m.get("config", {}).get("authorized", False)
        )
        if authorized >= expected:
            print(f"Nodos autorizados: {authorized}/{expected}")
            return
        time.sleep(2)

    raise ClusterError(
        f"Timeout esperando {expected} nodos autorizados.",
        "Revisa que los clientes hayan ejecutado `join` y vuelve a intentar.",
    )


class PlanHandler(SimpleHTTPRequestHandler):
    def __init__(self, *args, directory: str, **kwargs):
        super().__init__(*args, directory=directory, **kwargs)

    def log_message(self, *args):
        pass


def start_plan_server(config: dict, runtime_dir: Path) -> ThreadingHTTPServer:
    runtime_dir.mkdir(parents=True, exist_ok=True)
    handler = lambda *a, **kw: PlanHandler(  # noqa: E731
        *a, directory=str(runtime_dir), **kw
    )
    server = ThreadingHTTPServer(
        (config["server_ip"], int(config["http_port"])), handler
    )
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def plan_url(config: dict) -> str:
    return f"http://{config['server_ip']}:{config['http_port']}/plan.json"


def wait_plan(config: dict, timeout: int = 300, *, direct: bool = False) -> dict:
    deadline = time.monotonic() + timeout
    last_error = None
    open_url = (urllib.request.build_opener(urllib.request.ProxyHandler({})).open
                if direct else urllib.request.urlopen)
    while time.monotonic() < deadline:
        try:
            with open_url(plan_url(config), timeout=3) as response:
                plan = json.load(response)
                if not isinstance(plan, dict):
                    raise ValueError("El plan debe ser un objeto JSON.")
                return plan
        except (OSError, ValueError) as exc:
            last_error = exc
        time.sleep(2)
    raise ClusterError(
        f"No se pudo leer el plan del servidor ({last_error}).",
        ("Comprueba que la PC muestre «Plan disponible» y que ambos nodos estén en la misma red."
         if direct else "Verifica que `python3 cluster.py server` este ejecutandose "
                        "y que ambos nodos esten en la misma red."),
    )


def ensure_binary(binary: Path) -> Path:
    if binary.exists():
        return binary
    raise ClusterError(
        f"No existe el binario del cluster: {binary}",
        "Compila con: cmake --build build-mpich --target conway_cluster",
    )


def run_binary(binary: Path, args: list[str]) -> int:
    try:
        return subprocess.run(
            [str(binary)] + args, timeout=DEFAULT_TIMEOUT
        ).returncode
    except subprocess.TimeoutExpired as exc:
        raise ClusterError(
            f"El cluster no termino en {DEFAULT_TIMEOUT} segundos.",
            "Revisa que todos los nodos esten autorizados y que el plan HTTP sea alcanzable.",
        ) from exc


def cmd_init(args) -> int:
    config = init_config(args)
    save_config(args.config, config)

    print(f"Configuracion guardada en {args.config}")
    print(f"Rol: {config['role']}")
    print(f"Red: {config['network_id']}")
    print(f"Nodos: {config['nodes']}")
    if config["role"] == "client":
        print(f"Nodo: {config['node_id']}")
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
    for ip in args.ips:
        result = run(["ping", "-c", str(args.count), "-q", ip], capture_output=True)
        rtt = ping_rtt_ms(result.stdout)
        if rtt is None:
            warnings += 1
            print(f"[ERROR] ping {ip}: sin respuesta")
        else:
            rtts.append(rtt)
            print(f"[{'OK   ' if rtt < 20 else 'AVISO'}] ping {ip}: RTT medio {rtt:.1f} ms")
    if rtts:
        worst = max(rtts)
        # Original loop: two chained Sendrecv per generation (~1 RTT); ghost
        # zones of depth k: one non-blocking exchange (~RTT/2) every k generations.
        print(f"\nCoste de red estimado por generacion: ~{worst:.1f} ms con CONWAY_CLUSTER_HALO_DEPTH=0, "
              f"~{worst / 2 / 16:.2f} ms con la profundidad por defecto (16).")

    print("\nRed lista para el benchmark." if not warnings else f"\n{warnings} aviso(s) de red.")
    return 0 if not warnings else 1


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
        ip = wait_zt_ip()
        print(f"ZeroTier listo: {ip}")
        authorize_members(config)

    runtime_dir = args.config.parent / "runtime"
    plan_path = runtime_dir / "plan.json"
    plan_path.unlink(missing_ok=True)

    server = start_plan_server(config, runtime_dir)
    print(f"Plan publicado en {plan_url(config)}")

    binary = ensure_binary(args.binary)
    try:
        return run_binary(
            binary,
            [
                "--server",
                "--clients",
                str(int(config["nodes"]) - 1),
                "--plan",
                str(plan_path),
                "--pattern",
                str(config["pattern"]),
                "--steps",
                str(config["steps"]),
                "--metrics",
                str(runtime_dir / "metrics.csv"),
                "--board",
                str(runtime_dir / "board_final.txt"),
            ],
        )
    finally:
        server.shutdown()
        server.server_close()


def cmd_client(args) -> int:
    if args.interactive:
        return interactive_client(args)
    config = load_config(args.config)
    if config["role"] != "client":
        raise ClusterError(
            "Este nodo esta configurado como servidor.",
            "Ejecuta `python3 cluster.py server` o reconfigura con init.",
        )

    join_network(config["network_id"], args.skip_zerotier)
    if not args.skip_zerotier:
        ip = wait_zt_ip()
        print(f"ZeroTier listo: {ip}")

    plan = wait_plan(config)
    if plan.get("interactive"):
        raise ClusterError("Usa el comando interactivo que muestra la sesión del clúster.")
    node_id = str(config["node_id"])
    try:
        port_name = plan["clients"][node_id]["port_name"]
    except KeyError:
        raise ClusterError(
            f"El plan no contiene el nodo {node_id}.",
            "Revisa el numero de nodo o reinicia el servidor.",
        )

    binary = ensure_binary(args.binary)
    return run_binary(
        binary,
        [
            "--client",
            "--id",
            node_id,
            "--clients",
            str(int(config["nodes"]) - 1),
            "--port-name",
            port_name,
            "--pattern",
            str(config["pattern"]),
            "--steps",
            str(config["steps"]),
        ],
    )


def ui_message(*fields) -> None:
    print("\t".join("".join(c if c.isprintable() else " " for c in str(field))
                    for field in fields), flush=True)


def ui_defaults(args) -> int:
    try:
        config = load_config(args.config) if args.config.exists() else {}
        if not isinstance(config, dict):
            raise ValueError("se esperaba un objeto JSON")
        ui_message("DEFAULTS", config.get("server_ip") or zt_ip() or "",
                   config.get("http_port", DEFAULT_HTTP_PORT), config.get("nodes", 2))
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


def interactive_client(args) -> int:
    if args.server_ip is None or args.node_id is None or args.node_id < 1 or not 1 <= args.http_port <= 65535:
        raise ClusterError("Indica --server-ip, --http-port y --node-id para la sesión interactiva.")
    try:
        address = str(ipaddress.IPv4Address(args.server_ip))
    except ValueError as exc:
        raise ClusterError("La IP del servidor debe ser una IPv4.") from exc
    config = {
        "server_ip": address,
        "http_port": args.http_port,
    }
    plan = wait_plan(config, timeout=DEFAULT_TIMEOUT, direct=True)
    session_id = plan.get("session_id")
    if plan.get("interactive") != INTERACTIVE_PROTOCOL or not isinstance(session_id, str) or len(session_id) != 32:
        raise ClusterError("El servidor no ofrece el protocolo interactivo compatible.",
                           "Compila conway_cluster con la misma versión en ambos equipos.")
    try:
        port_name = plan["clients"][str(args.node_id)]["port_name"]
    except KeyError as exc:
        raise ClusterError(f"El plan no contiene el nodo {args.node_id}.") from exc
    binary = ensure_binary(args.binary)
    with subprocess.Popen(
        [str(binary), "--client", "--interactive", "--id", str(args.node_id),
         "--clients", str(int(plan["nodes"]) - 1), "--port-name", port_name,
         "--hostname", socket.gethostname(), "--address", announced_ip(config["server_ip"])],
        stdout=subprocess.PIPE, stdin=subprocess.DEVNULL, bufsize=0,
    ) as child:
        try:
            health_url = f"http://{address}:{args.http_port}/health/{session_id}/{args.node_id}"
            return monitor_client(child, health_url, session_id)
        finally:
            stop_child(child)


def monitor_client(child, health_url, session_id):
    """Monitor the server out of band, even while the local rank is blocked in MPI."""
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    last_contact = next_probe = time.monotonic()
    join_deadline = last_contact + DEFAULT_TIMEOUT
    pending = b""
    joined = closed = False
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
                if len(pending) > 8192:
                    pending = pending[-8192:]
            now = time.monotonic()
            if not joined and now >= join_deadline:
                raise ClusterError("Plazo agotado conectando por MPI. Cierre colectivo no confirmado.")
            if now >= next_probe and not closed:
                try:
                    with opener.open(health_url, timeout=1) as response:
                        if response.read(64) == session_id.encode():
                            last_contact = time.monotonic()
                except (OSError, http.client.HTTPException):
                    pass
                next_probe = time.monotonic() + HEALTH_INTERVAL
                if time.monotonic() - last_contact >= HEALTH_TIMEOUT:
                    raise ClusterError("Se perdió la sesión del servidor. Se detuvo el MPI local. Cierre colectivo no confirmado.")
            elif closed:
                next_probe = now + HEALTH_INTERVAL


class InteractivePlanHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path.startswith("/health/"):
            _, _, session_id, node = self.path.split("/", 3)
            if session_id != self.server.session_id or node not in self.server.heartbeats:
                self.send_error(404)
                return
            worker = self.server.worker
            if worker is None or worker.poll() is not None:
                self.send_error(503)
                return
            with self.server.heartbeat_lock:
                self.server.heartbeats[node] = time.monotonic()
            payload = session_id.encode()
            content_type = "text/plain"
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


def relay_session(child, url, diagnostics, nodes, server, keep_diagnostics, bench_timeout):
    phase = "Publicando plan"
    ready = closing = closed = False
    ready_at = 0
    deadline = time.monotonic() + DEFAULT_TIMEOUT
    pending = b""
    commands = b""
    interrupted = ""
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    with selectors.DefaultSelector() as selector:
        selector.register(sys.stdin.buffer, selectors.EVENT_READ, "ui")
        selector.register(child.stdout, selectors.EVENT_READ, "mpi")
        while True:
            now = time.monotonic()
            if ready and not closing and now - ready_at >= HEALTH_TIMEOUT:
                with server.heartbeat_lock:
                    missing = next((node for node, seen in server.heartbeats.items()
                                    if now - max(ready_at, seen) >= HEALTH_TIMEOUT), None)
                if missing:
                    raise ClusterError(f"{phase}: se perdió el cliente {missing}.")
            if deadline is not None and now >= deadline:
                suffix = f" durante {interrupted}" if interrupted else ""
                raise ClusterError(f"{phase}: plazo agotado{suffix}.")
            for key, _ in selector.select(0.1):
                if key.data == "ui":
                    chunk = os.read(key.fd, 4096)
                    commands = commands + chunk if chunk else b"CLOSE\n"
                    while b"\n" in commands:
                        command, commands = commands.split(b"\n", 1)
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
                        else:
                            raise ClusterError(f"{phase}: orden local inválida.")
                        try:
                            child.stdin.write(command + b"\n")
                            child.stdin.flush()
                        except OSError as exc:
                            raise ClusterError(f"{phase}: se perdió el canal MPI.") from exc
                        if closing:
                            break
                    if len(commands) > 4096:
                        raise ClusterError(f"{phase}: orden local demasiado larga.")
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
                        if (plan.get("interactive") != INTERACTIVE_PROTOCOL or plan.get("session_id") != server.session_id or
                            plan["nodes"] != nodes or
                            set(plan["clients"]) != {str(i) for i in range(1, nodes)} or
                            any(not item["port_name"] for item in plan["clients"].values())):
                            raise ClusterError("Publicando plan: el plan está incompleto.")
                        phase = "Conectando por MPI"
                        deadline = time.monotonic() + DEFAULT_TIMEOUT
                        ui_message("PLAN")
                    elif decoded == "READY":
                        phase, ready, deadline = "Grupo listo", True, None
                        ready_at = time.monotonic()
                        ui_message("READY")
                    elif decoded == "CLOSED":
                        closed = True
                    elif decoded.startswith(("TRACE\t", "LOADED\t", "REJECT\t", "BENCHED\t")):
                        if not closing:
                            phase, deadline = "Grupo listo", None
                        ui_message(*decoded.split("\t"))
                    elif decoded.startswith(("JOIN\t", "MEMBER\t")):
                        ui_message(*decoded.split("\t"))
                    elif keep_diagnostics:
                        diagnostics.write(line + b"\n")
                if len(pending) > 8192:
                    raise ClusterError(f"{phase}: respuesta MPI demasiado larga.")


def ui_server(args) -> int:
    launched = False
    status, detail = "ERROR", ""
    try:
        bench_timeout = interactive_bench_timeout()
        ip = str(ipaddress.IPv4Address(args.server_ip))
        if ip == "0.0.0.0" or not 1 <= args.http_port <= 65535 or not 2 <= args.nodes <= 1024:
            raise ClusterError("Publicando plan: comprueba la IP, el puerto y el total de nodos.")
        binary = ensure_binary(args.binary)
        plan = args.work_dir / "plan.json"
        with ThreadingHTTPServer((ip, args.http_port), InteractivePlanHandler) as server:
            server.plan_path = plan
            server.session_id = secrets.token_hex(16)
            server.worker = None
            server.heartbeat_lock = threading.Lock()
            server.heartbeats = {str(node): 0 for node in range(1, args.nodes)}
            http = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.1})
            http.start()
            try:
                log_path = os.environ.get("CONWAY_CLUSTER_DIAGNOSTICS")
                log = open(log_path, "a+b", buffering=0) if log_path else tempfile.TemporaryFile(buffering=0)
                with log as diagnostics, subprocess.Popen(
                    [str(binary), "--server", "--interactive", "--clients", str(args.nodes - 1),
                     "--plan", str(plan), "--hostname", socket.gethostname(), "--address", ip,
                     "--session-id", server.session_id],
                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=diagnostics,
                ) as child:
                    launched = True
                    server.worker = child
                    try:
                        url = plan_url({"server_ip": ip, "http_port": args.http_port})
                        status, detail = relay_session(child, url, diagnostics, args.nodes, server, bool(log_path),
                                                       bench_timeout)
                    finally:
                        stop_child(child)
            finally:
                server.shutdown()
                http.join()
    except ClusterError as exc:
        detail = exc.message
        if not detail.startswith(("Publicando plan:", "Conectando por MPI:", "Grupo listo:",
                                  "Cerrando sesión:", "Captura MPI:", "Carga MPI:", "Benchmark MPI:")):
            detail = "Publicando plan: " + detail
    except (OSError, ValueError, KeyError, subprocess.TimeoutExpired) as exc:
        phase = "Sesión MPI" if launched else "Publicando plan"
        detail = f"{phase}: {exc}."
    if status == "ERROR" and launched:
        detail += " Cierre de clientes no confirmado."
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
    netcheck.set_defaults(func=cmd_netcheck)

    server = sub.add_parser("server", help="Inicia el servidor del cluster")
    server.add_argument("--binary", type=Path, default=DEFAULT_BINARY)
    server.set_defaults(func=cmd_server)

    client = sub.add_parser("client", help="Se une como cliente")
    client.add_argument("--binary", type=Path, default=DEFAULT_BINARY)
    client.add_argument("--interactive", action="store_true")
    client.add_argument("--server-ip")
    client.add_argument("--http-port", type=int, default=DEFAULT_HTTP_PORT)
    client.add_argument("--node-id", type=int)
    client.set_defaults(func=cmd_client)

    defaults = sub.add_parser("ui-defaults")
    defaults.set_defaults(func=ui_defaults)
    session = sub.add_parser("ui-server")
    session.add_argument("--server-ip", required=True)
    session.add_argument("--http-port", type=int, required=True)
    session.add_argument("--nodes", type=int, required=True)
    session.add_argument("--work-dir", type=Path, required=True)
    session.add_argument("--binary", type=Path, default=DEFAULT_BINARY)
    session.set_defaults(func=ui_server)

    return parser


def main() -> int:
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
