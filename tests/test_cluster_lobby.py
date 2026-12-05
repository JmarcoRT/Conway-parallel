#!/usr/bin/env python3
"""Lobby of cluster.py: joining, disconnecting, starting with a minimum and HTTP retries."""

import socket
import sys
import threading
import time
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "scripts" / "cluster"))
import cluster  # noqa: E402
from clusterlib import client as client_module  # noqa: E402

LOOPBACK = "127.0.0.1"


class FakeClock:
    def __init__(self):
        self.now = 100.0

    def __call__(self):
        return self.now


class LobbyTests(unittest.TestCase):
    def setUp(self):
        self.clock = FakeClock()
        self.lobby = cluster.Lobby(timeout=12, clock=self.clock)

    def test_accepts_any_number_and_lists_in_arrival_order(self):
        tokens = [self.lobby.join(f"host{i}", f"10.0.0.{i}") for i in range(1, 6)]
        peers = self.lobby.peers()
        self.assertEqual([p["hostname"] for p in peers], [f"host{i}" for i in range(1, 6)])
        self.assertTrue(all(p["state"] == "En lobby" for p in peers))
        self.assertEqual(self.lobby.poll(tokens[0]), {"state": "waiting", "clients": 5})

    def test_start_requires_one_client(self):
        with self.assertRaises(cluster.LobbyError) as caught:
            self.lobby.start()
        self.assertIn("al menos 1 cliente", str(caught.exception))
        self.assertFalse(self.lobby.started)
        self.lobby.join("solo", "10.0.0.2")
        self.assertEqual(self.lobby.start(), {1: {"hostname": "solo", "address": "10.0.0.2"}})

    def test_disconnected_client_disappears_without_breaking_lobby(self):
        quiet = self.lobby.join("quiet", "10.0.0.2")
        alive = self.lobby.join("alive", "10.0.0.3")
        before = self.lobby.version
        self.clock.now += 8
        self.lobby.poll(alive)
        self.clock.now += 5  # quiet: 13 s without polling; alive: 5 s
        self.assertTrue(self.lobby.expire())
        self.assertGreater(self.lobby.version, before)
        self.assertEqual([p["hostname"] for p in self.lobby.peers()], ["alive"])
        self.assertIsNone(self.lobby.poll(quiet))  # It must join again.
        self.assertEqual(self.lobby.start(), {1: {"hostname": "alive", "address": "10.0.0.3"}})

    def test_leave_removes_client(self):
        token = self.lobby.join("a", "10.0.0.2")
        self.assertTrue(self.lobby.leave(token))
        self.assertEqual(self.lobby.peers(), [])

    def test_start_freezes_group_and_numbers_in_arrival_order(self):
        a = self.lobby.join("a", "10.0.0.2")
        b = self.lobby.join("b", "10.0.0.3")
        c = self.lobby.join("c", "10.0.0.4")
        self.clock.now += 20
        self.lobby.poll(a)
        self.lobby.poll(c)
        self.lobby.expire()  # b vanished before the start.
        group = self.lobby.start()
        self.assertEqual({n: p["hostname"] for n, p in group.items()}, {1: "a", 2: "c"})
        self.assertIsNone(self.lobby.poll(b))
        self.assertEqual(self.lobby.poll(c), {"state": "starting", "node": 2})
        # Started clients are owned by MPI now: no expiry while they stop polling.
        self.clock.now += 60
        self.assertFalse(self.lobby.expire())
        self.lobby.assign({"1": "port-a", "2": "port-c"}, {"interactive": 6, "session_id": "s" * 32})
        self.assertEqual(self.lobby.poll(a), {"state": "assigned", "node": 1, "nodes": 3,
                                              "port_name": "port-a", "interactive": 6, "session_id": "s" * 32})
        with self.assertRaises(cluster.LobbyError):
            self.lobby.start()

    def test_late_client_queued_then_waiting_after_reset(self):
        self.lobby.join("a", "10.0.0.2")
        self.lobby.start()
        late = self.lobby.join("late", "10.0.0.9")
        self.assertEqual(self.lobby.poll(late)["state"], "queued")
        self.assertEqual([p["state"] for p in self.lobby.peers()], ["Nodo 1", "En cola"])
        self.lobby.reset()
        self.assertFalse(self.lobby.started)
        self.assertEqual([p["hostname"] for p in self.lobby.peers()], ["late"])
        self.assertEqual(self.lobby.poll(late), {"state": "waiting", "clients": 1})
        self.assertEqual(self.lobby.start(), {1: {"hostname": "late", "address": "10.0.0.9"}})

    def test_names_are_sanitized(self):
        self.lobby.join("evil\tname\nx", "10.0.0.2\t")
        peer = self.lobby.peers()[0]
        self.assertNotIn("\t", peer["hostname"] + peer["address"])
        self.assertNotIn("\n", peer["hostname"])


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind((LOOPBACK, 0))
        return sock.getsockname()[1]


class LobbyHttpTests(unittest.TestCase):
    def setUp(self):
        self.patch = mock.patch.object(client_module, "LOBBY_POLL_INTERVAL", 0.05)
        self.patch.start()
        self.servers = []

    def tearDown(self):
        for server in self.servers:
            server.shutdown()
            server.server_close()
        self.patch.stop()

    def serve(self, port):
        server = cluster.make_cluster_server(LOOPBACK, port, Path("/nonexistent/plan.json"))
        threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True).start()
        self.servers.append(server)
        return server

    def test_join_poll_and_incompatible_protocol(self):
        port = free_port()
        server = self.serve(port)
        client = cluster.LobbyClient(LOOPBACK, port)
        code, body = client.request("POST", "/lobby/join", {"protocol": cluster.LOBBY_PROTOCOL,
                                                             "hostname": "laptop", "address": ""})
        self.assertEqual(code, 200)
        peers = server.lobby.peers()
        self.assertEqual(peers[0]["hostname"], "laptop")
        self.assertEqual(peers[0]["address"], LOOPBACK)  # Falls back to the address seen.
        self.assertEqual(client.request("GET", f"/lobby/{body['token']}"), (200, {"state": "waiting", "clients": 1}))
        self.assertEqual(client.request("GET", "/lobby/unknown")[0], 404)
        code, body = client.request("POST", "/lobby/join", {"protocol": 999})
        self.assertEqual(code, 409)
        self.assertIn("git pull", body["error"])
        code, _ = client.request("POST", f"/lobby/{server.lobby.join('x', 'y')}/leave", {})
        self.assertEqual(code, 200)

    def test_client_waits_for_server_then_gets_assignment(self):
        port = free_port()
        messages = []
        result = {}

        def run_client():
            result["assignment"] = cluster.wait_for_assignment(
                cluster.LobbyClient(LOOPBACK, port), "pc", "10.0.0.5", say=messages.append)

        thread = threading.Thread(target=run_client, daemon=True)
        thread.start()
        time.sleep(0.3)  # The server is not up yet: the client keeps retrying.
        self.assertTrue(thread.is_alive())
        self.assertIn("no disponible", messages[0])
        server = self.serve(port)
        deadline = time.monotonic() + 5
        while not server.lobby.peers() and time.monotonic() < deadline:
            time.sleep(0.02)
        self.assertEqual(server.lobby.peers()[0]["hostname"], "pc")
        # The waiting message follows the first successful poll after joining.
        while not any("esperando a que el servidor inicie" in m for m in messages) and time.monotonic() < deadline:
            time.sleep(0.02)
        self.assertTrue(any("esperando a que el servidor inicie" in m for m in messages))
        server.lobby.start()
        server.lobby.assign({"1": "tag#port"}, {"interactive": 6, "session_id": "a" * 32})
        thread.join(timeout=5)
        self.assertEqual(result["assignment"]["node"], 1)
        self.assertEqual(result["assignment"]["nodes"], 2)
        self.assertEqual(result["assignment"]["port_name"], "tag#port")

    def test_client_rejoins_after_server_restart(self):
        port = free_port()
        server = self.serve(port)
        messages = []
        thread = threading.Thread(target=cluster.wait_for_assignment, daemon=True, args=(
            cluster.LobbyClient(LOOPBACK, port), "pc", "", messages.append))
        thread.start()
        deadline = time.monotonic() + 5
        while not server.lobby.peers() and time.monotonic() < deadline:
            time.sleep(0.02)
        server.shutdown()
        server.server_close()
        self.servers.remove(server)
        time.sleep(0.3)
        restarted = self.serve(port)  # New lobby: the old token is unknown (404).
        deadline = time.monotonic() + 5
        while not restarted.lobby.peers() and time.monotonic() < deadline:
            time.sleep(0.02)
        self.assertEqual([p["hostname"] for p in restarted.lobby.peers()], ["pc"])


if __name__ == "__main__":
    unittest.main()
