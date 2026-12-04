"""Linea de comandos."""

import argparse
import sys
from pathlib import Path

from .app_protocol import ui_defaults
from .client import cmd_client
from .common import ClusterError, DEFAULT_BINARY, DEFAULT_CONFIG
from .config import cmd_init
from .netcheck import cmd_doctor, cmd_netcheck
from .terminal_server import cmd_server
from .ui_server import ui_server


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
