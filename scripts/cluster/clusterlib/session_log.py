"""Registro de cada sesion y lineas de diagnostico del Benchmark."""

import os
import tempfile
import time
from pathlib import Path

from .common import DEFAULT_CONFIG


def bench_diag_dir() -> Path:
    """Fixed, documented folder for the per-session Benchmark diagnostics."""
    override = os.environ.get("CONWAY_CLUSTER_DIAG_DIR")
    return Path(override).expanduser() if override else DEFAULT_CONFIG.parent / "runtime" / "bench-diag"


def open_session_log(log_path, nodes, names):
    """(file, path) for one group session; a temporary file only if the folder fails."""
    if log_path:
        path = Path(log_path)
    else:
        folder = bench_diag_dir()
        stamp = time.strftime("%Y%m%d-%H%M%S")
        path = folder / f"sesion-{stamp}-P{nodes}.log"
        try:
            folder.mkdir(parents=True, exist_ok=True)
            suffix = 1
            while path.exists():
                suffix += 1
                path = folder / f"sesion-{stamp}-P{nodes}-{suffix}.log"
        except OSError:
            return tempfile.TemporaryFile(buffering=0), None
    try:
        log = open(path, "a+b", buffering=0)
    except OSError:
        return tempfile.TemporaryFile(buffering=0), None
    members = " ".join(f"{rank}={name}" for rank, name in sorted(names.items()))
    settings = " ".join(f"{key}={os.environ[key]}" for key in (
        "CONWAY_CLUSTER_BENCH_DIAG", "CONWAY_CLUSTER_HALO_DEPTH", "CONWAY_CLUSTER_BENCH_WINDOW")
        if key in os.environ)
    log.write(f"# Sesion del cluster {time.strftime('%Y-%m-%d %H:%M:%S')} P={nodes} ranks: {members}"
              f"{' ' + settings if settings else ''}\n".encode())
    return log, path


def bench_rank_line(fields, names) -> str | None:
    """Readable per-rank summary from BENCHRANK id rank rows compute halo total prepare collect."""
    try:
        rank = int(fields[2])
        rows, compute, halo, total, prepare, collect = (float(v) for v in fields[3:9])
    except (IndexError, ValueError):
        return None
    host = names.get(rank, "?")
    return (f"[bench id={fields[1]} rank={rank} host={host} resumen] rows={rows:.0f} compute_ms={compute:.1f} "
            f"halo_ms={halo:.1f} transfer_ms={prepare + collect:.1f} reparto_ms={prepare:.1f} "
            f"recoleccion_ms={collect:.1f} total_ms={total:.1f}")


def bench_stage_line(fields) -> str:
    """Stage times of BENCHED id G P width height simulation_ms prepare_ms collect_ms."""
    try:
        simulation, prepare, collect = (float(v) for v in fields[6:9])
        return (f"[bench id={fields[1]} etapas] P={fields[3]} N={fields[4]}x{fields[5]} G={fields[2]} "
                f"reparto_ms={prepare:.1f} simulacion_ms={simulation:.1f} recoleccion_ms={collect:.1f}")
    except (IndexError, ValueError):
        return "[bench] " + " ".join(fields)
