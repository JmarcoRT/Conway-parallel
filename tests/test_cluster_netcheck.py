#!/usr/bin/env python3
"""MTU check, client stall warning and session log of cluster.py with fake `ip` and `ping`."""

import contextlib
import io
import os
import stat
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "scripts" / "cluster"))
import cluster  # noqa: E402
from clusterlib import netcheck  # noqa: E402

# `ip -o link show`: prints $FAKE_IP_LINK.
FAKE_IP = """#!/bin/sh
printf '%s\\n' "$FAKE_IP_LINK"
"""

# `ping`: with -M do, replies only when -s <= $FAKE_PING_MAX (the path MTU minus 28);
# without -M it answers like iputils. FAKE_PING_NO_DF mimics a ping without -M.
FAKE_PING = """#!/bin/sh
echo "$*" >> "$FAKE_PING_LOG"
size=56; df=0
while [ $# -gt 0 ]; do
  case "$1" in
    -M) df=1; shift;;
    -s) size=$2; shift;;
  esac
  shift
done
if [ "$df" = 1 ] && [ -n "$FAKE_PING_NO_DF" ]; then echo "ping: invalid argument: 'do'" >&2; exit 2; fi
if [ "$df" = 1 ] && [ "$size" -gt "${FAKE_PING_MAX:-100000}" ]; then
  echo "3 packets transmitted, 0 received, 100% packet loss"; exit 1
fi
echo "rtt min/avg/max/mdev = 1.000/2.000/3.000/0.100 ms"; exit 0
"""

ZT_LINK = "7: zt3hhnmtji: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 2800 qdisc fq_codel state UNKNOWN mode DEFAULT"


def write_script(path: Path, body: str) -> None:
    path.write_text(body)
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


class MtuTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        bin_dir = root / "bin"
        bin_dir.mkdir()
        write_script(bin_dir / "ip", FAKE_IP)
        write_script(bin_dir / "ping", FAKE_PING)
        self.log = root / "ping.log"
        self.env = mock.patch.dict(os.environ, {
            "PATH": f"{bin_dir}:/usr/bin:/bin", "FAKE_PING_LOG": str(self.log), "FAKE_IP_LINK": ZT_LINK})
        self.env.start()
        for key in ("FAKE_PING_MAX", "FAKE_PING_NO_DF"):
            os.environ.pop(key, None)

    def tearDown(self):
        self.env.stop()
        self.tmp.cleanup()

    def test_reads_zerotier_interface_mtu(self):
        os.environ["FAKE_IP_LINK"] = "1: lo: <LOOPBACK,UP> mtu 65536 qdisc noqueue\n" + ZT_LINK
        self.assertEqual(cluster.zt_interfaces(), [("zt3hhnmtji", 2800)])

    def test_large_packets_lost_suggests_exact_command(self):
        # The case seen at home: 1200 passes, larger packets are dropped.
        os.environ["FAKE_PING_MAX"] = "1200"
        self.assertEqual(cluster.probe_path_mtu("10.147.17.5", 2800), (1200, 1280))
        lines, warnings = cluster.mtu_report("10.147.17.5", cluster.zt_interfaces())
        text = "\n".join(lines)
        self.assertEqual(warnings, 1)
        self.assertIn("pasan paquetes de 1200 bytes y se pierden los de 1280", text)
        self.assertIn("sudo ip link set dev zt3hhnmtji mtu 1200", text)
        self.assertIn("reiniciar ZeroTier o WSL", text)
        self.assertTrue(all("-M do" in call for call in self.log.read_text().splitlines()))

    def test_full_mtu_passes(self):
        lines, warnings = cluster.mtu_report("10.147.17.5", [("zt3hhnmtji", 2800)])
        self.assertEqual(warnings, 0)
        self.assertIn("[OK   ] MTU hacia 10.147.17.5: pasan paquetes de 2800 bytes", lines[0])

    def test_fallback_below_1200(self):
        os.environ["FAKE_PING_MAX"] = "1100"
        self.assertEqual(cluster.probe_path_mtu("10.0.0.2", 2800), (1100, 1200))
        lines, _ = cluster.mtu_report("10.0.0.2", [("ztx", 2800)])
        self.assertIn("sudo ip link set dev ztx mtu 1100", "\n".join(lines))

    def test_everything_lost_is_an_error_not_a_guess(self):
        os.environ["FAKE_PING_MAX"] = "500"
        lines, warnings = cluster.mtu_report("10.0.0.2", [("ztx", 2800)])
        self.assertEqual(warnings, 1)
        self.assertTrue(lines[0].startswith("[ERROR]"))
        self.assertNotIn("ip link set", "\n".join(lines))

    def test_ping_without_df_support(self):
        os.environ["FAKE_PING_NO_DF"] = "1"
        lines, warnings = cluster.mtu_report("10.0.0.2", [("ztx", 2800)])
        self.assertEqual(warnings, 1)
        self.assertIn("iputils-ping", lines[0])

    def test_no_zerotier_interface(self):
        os.environ["FAKE_IP_LINK"] = "1: lo: <LOOPBACK,UP> mtu 65536"
        lines, warnings = cluster.mtu_report("10.0.0.2", cluster.zt_interfaces())
        self.assertEqual(warnings, 1)
        self.assertIn("no hay interfaz zt*", lines[0])

    def test_netcheck_reports_mtu_per_peer(self):
        os.environ["FAKE_PING_MAX"] = "1200"
        out = io.StringIO()
        args = SimpleNamespace(ips=["10.147.17.5"], count=2, skip_zerotier=True, skip_mtu=False)
        with mock.patch.object(netcheck, "wsl_networking_mode", return_value=None), contextlib.redirect_stdout(out):
            code = cluster.cmd_netcheck(args)
        self.assertEqual(code, 1)
        text = out.getvalue()
        self.assertIn("Interfaz zt3hhnmtji: MTU 2800", text)
        self.assertIn("ping 10.147.17.5: RTT medio 2.0 ms", text)
        self.assertIn("sudo ip link set dev zt3hhnmtji mtu 1200", text)


class FakeClock:
    def __init__(self):
        self.now = 1000.0

    def __call__(self):
        return self.now


class StageWatchTests(unittest.TestCase):
    def setUp(self):
        self.clock = FakeClock()
        self.said = []
        self.watch = cluster.StageWatch("10.147.17.1", 60, clock=self.clock, say=self.said.append)
        patcher = mock.patch.object(netcheck, "zt_interfaces", return_value=[("zt3hhnmtji", 2800)])
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_warns_when_a_stage_stalls_and_repeats(self):
        self.watch.line("Benchmark #3: reparto de G0")
        self.clock.now += 59
        self.watch.check()
        self.assertEqual(self.said, [])
        self.clock.now += 2
        self.watch.check()
        self.assertEqual(len(self.said), 1)
        self.assertIn("sin progreso en «reparto de G0» desde hace 61 s", self.said[0])
        self.assertIn("ss -tni dst 10.147.17.1", self.said[0])
        self.assertIn("netcheck 10.147.17.1", self.said[0])
        self.assertIn("sudo ip link set dev zt3hhnmtji mtu 1200", self.said[0])
        self.clock.now += 30
        self.watch.check()
        self.assertEqual(len(self.said), 1)  # Not before another full interval.
        self.clock.now += 31
        self.watch.check()
        self.assertEqual(len(self.said), 2)

    def test_progress_and_completion_reset_the_timer(self):
        self.watch.line("Benchmark #3: reparto de G0")
        self.clock.now += 50
        self.watch.line("Benchmark #3: simulación de 10 generaciones sobre 10x10 celdas")
        self.clock.now += 50
        self.watch.check()
        self.assertEqual(self.said, [])
        self.watch.line("Benchmark #3: completado (cómputo 1 ms, halo 1 ms)")
        self.clock.now += 1000
        self.watch.check()
        self.assertEqual(self.said, [])  # Idle between operations is normal.

    def test_long_simulation_gets_more_time(self):
        # 200 generations of 2000x8000 cells: ~16 s expected, so 3x = 48 s < 60 s.
        self.watch.line("Benchmark #1: simulación de 200 generaciones sobre 2000x8000 celdas")
        self.clock.now += 61
        self.watch.check()
        self.assertEqual(len(self.said), 1)
        # 2000 generations: ~160 s expected; no warning until 3x that.
        self.said.clear()
        self.watch.line("Benchmark #2: simulación de 2000 generaciones sobre 2000x8000 celdas")
        self.clock.now += 300
        self.watch.check()
        self.assertEqual(self.said, [])
        self.clock.now += 200
        self.watch.check()
        self.assertEqual(len(self.said), 1)

    def test_other_lines_are_ignored(self):
        self.watch.line("Grupo listo: nodo 1, rank 1, P=2")
        self.clock.now += 1000
        self.watch.check()
        self.assertEqual(self.said, [])

    def test_threshold_from_environment(self):
        with mock.patch.dict(os.environ, {"CONWAY_CLUSTER_STALL_WARN": "15"}):
            self.assertEqual(cluster.stall_warning_seconds(), 15)
        with mock.patch.dict(os.environ, {"CONWAY_CLUSTER_STALL_WARN": "x"}):
            self.assertEqual(cluster.stall_warning_seconds(), cluster.DEFAULT_STALL_WARNING)


class SessionLogTests(unittest.TestCase):
    def test_session_file_in_fixed_folder_with_readable_lines(self):
        with tempfile.TemporaryDirectory() as folder, mock.patch.dict(
                os.environ, {"CONWAY_CLUSTER_DIAG_DIR": folder, "CONWAY_CLUSTER_BENCH_DIAG": "1"}):
            self.assertEqual(cluster.bench_diag_dir(), Path(folder))
            names = {0: "laptop", 1: "pc", 2: "fedora"}
            log, path = cluster.open_session_log(None, 3, names)
            with log:
                log.write(cluster.bench_rank_line(
                    ["BENCHRANK", "4", "1", "1333", "6100.5", "900", "9001", "800", "601"], names).encode() + b"\n")
                log.write(cluster.bench_stage_line(
                    ["BENCHED", "4", "200", "3", "4000", "4000", "9814.5", "812.25", "640"]).encode() + b"\n")
            self.assertEqual(path.parent, Path(folder))
            self.assertRegex(path.name, r"^sesion-\d{8}-\d{6}-P3\.log$")
            text = path.read_text()
            self.assertIn("P=3 ranks: 0=laptop 1=pc 2=fedora CONWAY_CLUSTER_BENCH_DIAG=1", text)
            self.assertIn("[bench id=4 rank=1 host=pc resumen] rows=1333 compute_ms=6100.5 halo_ms=900.0 "
                          "transfer_ms=1401.0", text)
            self.assertIn("[bench id=4 etapas] P=3 N=4000x4000 G=200 reparto_ms=812.2 simulacion_ms=9814.5 "
                          "recoleccion_ms=640.0", text)
            # A second session in the same second gets its own file.
            second, other = cluster.open_session_log(None, 3, names)
            second.close()
            self.assertNotEqual(path, other)

    def test_default_folder(self):
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("CONWAY_CLUSTER_DIAG_DIR", None)
            self.assertEqual(cluster.bench_diag_dir(), Path.home() / ".config/conway/runtime/bench-diag")

    def test_malformed_lines_do_not_raise(self):
        self.assertIsNone(cluster.bench_rank_line(["BENCHRANK", "1", "x"], {}))
        self.assertTrue(cluster.bench_stage_line(["BENCHED", "1"]).startswith("[bench]"))


if __name__ == "__main__":
    unittest.main()
