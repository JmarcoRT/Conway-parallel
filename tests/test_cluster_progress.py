#!/usr/bin/env python3
"""Live Benchmark progress of cluster.py: client lines, heartbeat query, NODES line,
and compatibility with clients and servers of the previous version."""

import sys
import threading
import unittest
import urllib.error
import urllib.request
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "scripts" / "cluster"))
import cluster  # noqa: E402
from clusterlib import client, netcheck  # noqa: E402

SESSION = "a" * 32


class FakeClock:
    def __init__(self):
        self.now = 100.0

    def __call__(self):
        return self.now


class ClientProgressTest(unittest.TestCase):
    def test_stages_and_progress(self):
        progress = cluster.ClientProgress()
        self.assertEqual(progress.query(), "")  # Nothing before the first Benchmark.
        progress.line("Benchmark #7: reparto de G0")
        self.assertIn("stage=reparto", progress.query())
        progress.line("Benchmark #7: simulación de 400 generaciones sobre 750x2000 celdas")
        self.assertEqual(progress.fields, {"id": 7, "stage": "simulacion", "done": 0, "total": 400})
        progress.line("Benchmark #7: avance 128/400 cómputo 351.5 ms, halo 12.0 ms")
        self.assertEqual(progress.fields, {"id": 7, "stage": "simulacion", "done": 128, "total": 400,
                                           "compute": 351.5, "halo": 12.0})
        progress.line("Benchmark #7: recolección del tablero final")
        self.assertEqual((progress.fields["stage"], progress.fields["done"]), ("recoleccion", 400))
        progress.line("Benchmark #7: completado (cómputo 1100.2 ms, halo 40.5 ms)")
        self.assertEqual((progress.fields["stage"], progress.fields["compute"], progress.fields["halo"]),
                         ("listo", 1100.2, 40.5))
        # A new Benchmark starts from scratch; unrelated lines are ignored.
        progress.line("Benchmark #8: reparto de G0")
        progress.line("Conectado al servidor")
        self.assertEqual(progress.fields, {"id": 8, "stage": "reparto", "done": 0})
        report = cluster.parse_progress_query(progress.query())
        self.assertEqual(report, {"id": 8, "stage": "reparto", "done": 0})


class QueryTest(unittest.TestCase):
    def test_absent_or_malformed_is_ignored(self):
        for query in ("", "id=3", "stage=simulacion", "id=x&stage=reparto", "id=3&stage=otra",
                      "id=3&stage=simulacion&compute=nan", "id=3&stage=simulacion&halo=-1",
                      "id=3&stage=simulacion&done=many"):
            self.assertIsNone(cluster.parse_progress_query(query), query)

    def test_valid(self):
        self.assertEqual(cluster.parse_progress_query("id=3&stage=simulacion&done=5&total=10&compute=1.5&halo=0"),
                         {"id": 3, "stage": "simulacion", "done": 5, "total": 10, "compute": 1.5, "halo": 0.0})


class HealthEndpointTest(unittest.TestCase):
    """The heartbeat answers the same with or without the new query fields."""

    def setUp(self):
        self.server = cluster.make_cluster_server("127.0.0.1", 0, Path("/nonexistent"))
        self.server.session_id = SESSION
        self.server.worker = SimpleNamespace(poll=lambda: None)
        self.server.heartbeats = {"1": 0, "2": 0}
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.base = f"http://127.0.0.1:{self.server.server_address[1]}/health/{SESSION}/"

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()

    def get(self, path):
        with urllib.request.urlopen(self.base + path, timeout=2) as response:
            return response.status, response.read().decode()

    def test_previous_client_without_fields(self):
        self.assertEqual(self.get("1"), (200, SESSION))
        self.assertGreater(self.server.heartbeats["1"], 0)
        self.assertEqual(self.server.node_progress, {})

    def test_new_client_with_fields(self):
        self.assertEqual(self.get("2?id=4&stage=simulacion&done=10&total=40&compute=5.5&halo=1"), (200, SESSION))
        self.assertEqual(self.server.node_progress["2"]["done"], 10)
        # Malformed fields still count as a heartbeat; the report is just dropped.
        self.assertEqual(self.get("1?id=zz&stage=reparto"), (200, SESSION))
        self.assertGreater(self.server.heartbeats["1"], 0)
        self.assertNotIn("1", self.server.node_progress)

    def test_unknown_node_with_query(self):
        with self.assertRaises(urllib.error.HTTPError) as error:
            self.get("9?id=1&stage=reparto")
        self.assertEqual(error.exception.code, 404)


class NodeTrackerTest(unittest.TestCase):
    def test_line_with_previous_client(self):
        clock = FakeClock()
        tracker = cluster.NodeTracker(clock)
        tracker.start(5, 3)
        tracker.update(0, {"id": 5, "stage": "simulacion", "done": 16, "total": 64, "compute": 40.0, "halo": 2.0})
        tracker.update(1, {"id": 5, "stage": "simulacion", "done": 8, "total": 64, "compute": 20.0})
        tracker.update(1, {"id": 4, "stage": "listo"})  # Previous Benchmark: ignored.
        clock.now += 7
        fields = tracker.line(3, 60)
        self.assertEqual(fields[:4], ["NODES", 5, "60", 3])
        self.assertEqual(len(fields), 4 + 7 * 3)
        self.assertEqual(fields[4:11], [0, "simulacion", 16, 64, "40", "2", "7"])
        self.assertEqual(fields[11:18], [1, "simulacion", 8, 64, "20", "", "7"])
        # Rank 2 never reported (client of the previous version): empty fields.
        self.assertEqual(fields[18:25], [2, "", "", "", "", "", ""])
        tracker.update(1, {"id": 5, "stage": "simulacion", "done": 9, "total": 64, "compute": 22.0})
        self.assertEqual(tracker.line(3, 60)[17], "0")  # Progress resets the stall time.
        tracker.update(0, {"id": 5, "stage": "listo", "compute": 99.0, "halo": 3.0})
        clock.now += 30
        self.assertEqual(tracker.line(3, 60)[10], "0")  # A finished rank is never stalled.

    def test_nodes_line_parses_as_tab_fields(self):
        tracker = cluster.NodeTracker(FakeClock())
        tracker.start(1, 2)
        line = "\t".join(str(field) for field in tracker.line(2, 60))
        self.assertEqual(line.count("\t"), 3 + 7 * 2)


class AssignmentTest(unittest.TestCase):
    """A new client reports progress only to a server that announces it."""

    def run_with(self, assignment):
        child = mock.MagicMock()
        child.__enter__.return_value = child
        with mock.patch.object(cluster.subprocess, "Popen", return_value=child), \
                mock.patch.object(client, "monitor_client", return_value=0) as monitor, \
                mock.patch.object(client, "stop_child"):
            cluster.run_assignment(Path("conway_cluster"), assignment, "127.0.0.1", 8765, "pc")
        return monitor.call_args.kwargs.get("report_progress")

    def test_previous_server(self):
        base = {"node": 1, "nodes": 2, "port_name": "tag#0$", "interactive": cluster.INTERACTIVE_PROTOCOL,
                "session_id": SESSION}
        self.assertFalse(self.run_with(base))
        self.assertTrue(self.run_with(dict(base, progress=cluster.PROGRESS_PROTOCOL)))


class StageWatchProgressTest(unittest.TestCase):
    def test_progress_lines_keep_a_running_stage_alive(self):
        clock, said = FakeClock(), []
        watch = cluster.StageWatch("10.147.17.1", 60, clock=clock, say=said.append)
        with mock.patch.object(netcheck, "zt_interfaces", return_value=[]):
            watch.line("Benchmark #1: simulación de 100 generaciones sobre 10x10 celdas")
            for _ in range(5):
                clock.now += 50
                watch.line("Benchmark #1: avance 10/100 cómputo 1.0 ms, halo 0.0 ms")
                watch.check()
            self.assertEqual(said, [])
            clock.now += 61
            watch.check()
            self.assertEqual(len(said), 1)
            self.assertIn("«simulación de 100", said[0])  # The stage name is kept.


if __name__ == "__main__":
    unittest.main()
