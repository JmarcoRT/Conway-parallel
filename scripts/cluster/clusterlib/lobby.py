"""Lobby: clientes que esperan a que el servidor forme el grupo."""

import secrets
import threading
import time

from .common import HEALTH_TIMEOUT, LobbyError, MIN_LOBBY_CLIENTS, printable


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
