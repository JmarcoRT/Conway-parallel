"""Progreso del Benchmark y avisos de etapas detenidas."""

import os
import time
import urllib.parse

from . import netcheck
from .common import DEFAULT_STALL_WARNING, PROGRESS_STAGES, STALL_NS_PER_CELL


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
        interface = next(iter(netcheck.zt_interfaces()), ("ztXXXXXXXX", 0))[0]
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
