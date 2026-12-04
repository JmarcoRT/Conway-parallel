"""Vigilancia y parada del proceso MPI."""

import http.client
import os
import selectors
import subprocess
import sys
import time
import urllib.parse
import urllib.request

from .common import ClusterError, DEFAULT_TIMEOUT, HEALTH_INTERVAL, HEALTH_TIMEOUT
from .progress import ClientProgress, StageWatch, stall_warning_seconds


def monitor_client(child, health_url, session_id, report_progress=False):
    """Monitor the server out of band, even while the local rank is blocked in MPI."""
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    last_contact = next_probe = time.monotonic()
    join_deadline = last_contact + DEFAULT_TIMEOUT
    pending = b""
    joined = closed = False
    host = urllib.parse.urlsplit(health_url).hostname or "IP_DEL_SERVIDOR"
    watch = StageWatch(host, stall_warning_seconds(),
                       say=lambda text: print(text, file=sys.stderr, flush=True))
    progress = ClientProgress()
    with selectors.DefaultSelector() as selector:
        selector.register(child.stdout, selectors.EVENT_READ)
        while True:
            now = time.monotonic()
            wake = next_probe if joined else min(join_deadline, next_probe)
            if selector.select(max(0, wake - now)):
                chunk = os.read(child.stdout.fileno(), 4096)
                if not chunk:
                    code = child.wait(timeout=1)
                    if code or not closed:
                        raise ClusterError(f"El proceso MPI del cliente terminó ({code}). Cierre colectivo no confirmado.")
                    return code
                sys.stdout.buffer.write(chunk)
                sys.stdout.buffer.flush()
                pending += chunk
                while b"\n" in pending:
                    line, pending = pending.split(b"\n", 1)
                    if line.startswith(b"Grupo listo:"):
                        joined = True
                    elif line == "Sesión cerrada".encode():
                        closed = True
                    elif joined:
                        text = line.decode(errors="replace")
                        watch.line(text)
                        progress.line(text)
                if len(pending) > 8192:
                    pending = pending[-8192:]
            now = time.monotonic()
            watch.check()
            if not joined and now >= join_deadline:
                raise ClusterError("Plazo agotado conectando por MPI. Cierre colectivo no confirmado.")
            if now >= next_probe and not closed:
                try:
                    query = progress.query() if report_progress else ""
                    with opener.open(health_url + (f"?{query}" if query else ""), timeout=1) as response:
                        if response.read(64) == session_id.encode():
                            last_contact = time.monotonic()
                except (OSError, http.client.HTTPException):
                    pass
                next_probe = time.monotonic() + HEALTH_INTERVAL
                if time.monotonic() - last_contact >= HEALTH_TIMEOUT:
                    raise ClusterError("Se perdió la sesión del servidor. Se detuvo el MPI local. Cierre colectivo no confirmado.")
            elif closed:
                next_probe = now + HEALTH_INTERVAL


def stop_child(child):
    if child.poll() is None:
        child.terminate()
        try:
            child.wait(timeout=1)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()
