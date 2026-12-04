"""Servidor HTTP de coordinacion."""

import json
import threading
import time
from http.server import BaseHTTPRequestHandler
from http.server import ThreadingHTTPServer
from pathlib import Path

from .common import LOBBY_PROTOCOL, printable
from .lobby import Lobby
from .progress import parse_progress_query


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
