"""Mensajes entre el servidor y la aplicacion FTXUI."""

import os
import select

from .common import ClusterError, DEFAULT_HTTP_PORT, LobbyError
from .config import load_config
from .lobby import Lobby
from .zerotier import zt_ip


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
