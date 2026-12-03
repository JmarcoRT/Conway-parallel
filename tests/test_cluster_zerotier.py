#!/usr/bin/env python3
"""ZeroTier helpers of cluster.py with fake zerotier-cli, sudo and distrobox-host-exec."""

import os
import stat
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "scripts" / "cluster"))
import cluster  # noqa: E402

NETWORK = "b9a18a606f5c2d47"

FAKE_ZEROTIER = r"""#!/bin/sh
echo "$*" >> "$FAKE_ZT_LOG"
case "$1 $2" in
  "-j listnetworks")
    if [ -n "$FAKE_ZT_LIST_ERROR" ]; then echo "$FAKE_ZT_LIST_ERROR" >&2; exit 2; fi
    printf '%s\n' "${FAKE_ZT_NETWORKS:-[]}"; exit 0;;
esac
if [ "$1" = "join" ]; then
  if [ -n "$FAKE_ZT_JOIN_ERROR" ]; then echo "$FAKE_ZT_JOIN_ERROR" >&2; exit 3; fi
  echo "200 join OK"; exit 0
fi
exit 1
"""

# Runs the command "on the host": PATH gains the host-only directory.
FAKE_HOST_EXEC = """#!/bin/sh
PATH="$FAKE_HOST_BIN:$PATH" exec "$@"
"""


def write_script(path: Path, body: str) -> None:
    path.write_text(body)
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


class ZeroTierTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        self.bin = root / "bin"
        self.host_bin = root / "host"
        self.bin.mkdir()
        self.host_bin.mkdir()
        self.log = root / "calls.log"
        # sudo must never be what makes a command work in these tests.
        write_script(self.bin / "sudo", "#!/bin/sh\nexit 1\n")
        base_path = "/usr/bin:/bin"
        self.env = mock.patch.dict(os.environ, {
            "PATH": f"{self.bin}:{base_path}",
            "FAKE_ZT_LOG": str(self.log),
            "FAKE_HOST_BIN": str(self.host_bin),
        }, clear=False)
        self.env.start()
        for key in ("CONWAY_ZEROTIER_CLI", "FAKE_ZT_NETWORKS", "FAKE_ZT_LIST_ERROR", "FAKE_ZT_JOIN_ERROR"):
            os.environ.pop(key, None)

    def tearDown(self):
        self.env.stop()
        self.tmp.cleanup()

    def calls(self) -> list[str]:
        return self.log.read_text().splitlines() if self.log.exists() else []

    def test_join_skipped_when_network_ok(self):
        write_script(self.bin / "zerotier-cli", FAKE_ZEROTIER)
        os.environ["FAKE_ZT_NETWORKS"] = f'[{{"nwid": "{NETWORK}", "status": "OK"}}]'
        cluster.join_network(NETWORK, skip=False)
        self.assertEqual(self.calls(), ["-j listnetworks"])

    def test_join_skipped_when_waiting_authorization(self):
        write_script(self.bin / "zerotier-cli", FAKE_ZEROTIER)
        os.environ["FAKE_ZT_NETWORKS"] = f'[{{"nwid": "{NETWORK}", "status": "ACCESS_DENIED"}}]'
        cluster.join_network(NETWORK, skip=False)
        self.assertNotIn(f"join {NETWORK}", self.calls())

    def test_join_runs_when_network_missing(self):
        write_script(self.bin / "zerotier-cli", FAKE_ZEROTIER)
        cluster.join_network(NETWORK, skip=False)
        self.assertEqual(self.calls(), ["-j listnetworks", f"join {NETWORK}"])

    def test_join_failure_reports_command_code_and_stderr(self):
        write_script(self.bin / "zerotier-cli", FAKE_ZEROTIER)
        os.environ["FAKE_ZT_JOIN_ERROR"] = "400 join invalid network id"
        with self.assertRaises(cluster.ClusterError) as caught:
            cluster.join_network(NETWORK, skip=False)
        message = caught.exception.message
        self.assertIn(f"zerotier-cli join {NETWORK}", message)
        self.assertIn("codigo 3", message)
        self.assertIn("400 join invalid network id", message)

    def test_authtoken_error_explains_fix(self):
        write_script(self.bin / "zerotier-cli", FAKE_ZEROTIER)
        os.environ["FAKE_ZT_LIST_ERROR"] = "Error: unable to read authtoken.secret (permission denied)"
        with self.assertRaises(cluster.ClusterError) as caught:
            cluster.join_network(NETWORK, skip=False)
        self.assertIn("codigo 2", caught.exception.message)
        self.assertIn("~/.zeroTierOneAuthToken", caught.exception.action)

    def test_distrobox_override(self):
        # zerotier-cli exists only on the "host"; the container reaches it via distrobox-host-exec.
        write_script(self.host_bin / "zerotier-cli", FAKE_ZEROTIER)
        write_script(self.bin / "distrobox-host-exec", FAKE_HOST_EXEC)
        os.environ["CONWAY_ZEROTIER_CLI"] = "distrobox-host-exec zerotier-cli"
        os.environ["FAKE_ZT_NETWORKS"] = f'[{{"nwid": "{NETWORK}", "status": "OK"}}]'
        self.assertEqual(cluster.zerotier_command(), ["distrobox-host-exec", "zerotier-cli"])
        cluster.join_network(NETWORK, skip=False)
        self.assertEqual(self.calls(), ["-j listnetworks"])

    def test_distrobox_autodetected(self):
        write_script(self.host_bin / "zerotier-cli", FAKE_ZEROTIER)
        write_script(self.bin / "distrobox-host-exec", FAKE_HOST_EXEC)
        self.assertEqual(cluster.zerotier_command(), ["distrobox-host-exec", "zerotier-cli"])
        cluster.join_network(NETWORK, skip=False)
        self.assertEqual(self.calls(), ["-j listnetworks", f"join {NETWORK}"])

    def test_missing_cli_explains_override(self):
        with self.assertRaises(cluster.ClusterError) as caught:
            cluster.zerotier_command()
        self.assertIn("CONWAY_ZEROTIER_CLI", caught.exception.action)

    def test_bad_override(self):
        os.environ["CONWAY_ZEROTIER_CLI"] = "no-such-host-exec zerotier-cli"
        with self.assertRaises(cluster.ClusterError) as caught:
            cluster.zerotier_command()
        self.assertIn("no-such-host-exec", caught.exception.message)


if __name__ == "__main__":
    unittest.main()
