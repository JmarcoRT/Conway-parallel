"""Acceso a ZeroTier: CLI local y API de la red."""

import json
import os
import shlex
import shutil
import subprocess
import time
import urllib.error
import urllib.request

from .common import ClusterError, ZT_API, run

AUTHTOKEN_HELP = (
    "zerotier-cli no responde con tu usuario normal. Copia el token una vez "
    "(en el host, no dentro del contenedor):\n"
    "  sudo cp /var/lib/zerotier-one/authtoken.secret ~/.zeroTierOneAuthToken\n"
    "  sudo chown \"$USER\" ~/.zeroTierOneAuthToken && chmod 600 ~/.zeroTierOneAuthToken"
)


def zerotier_command() -> list[str]:
    """Command prefix for zerotier-cli.

    CONWAY_ZEROTIER_CLI overrides it (e.g. "distrobox-host-exec zerotier-cli"
    inside a distrobox container); otherwise zerotier-cli from PATH, or the
    host's one through distrobox-host-exec when only that is available.
    """
    override = os.environ.get("CONWAY_ZEROTIER_CLI", "").strip()
    if override:
        command = shlex.split(override)
        if not shutil.which(command[0]):
            raise ClusterError(
                f"CONWAY_ZEROTIER_CLI apunta a un comando inexistente: {command[0]}",
                "Corrige la variable, por ejemplo: export CONWAY_ZEROTIER_CLI='distrobox-host-exec zerotier-cli'",
            )
        return command
    path = shutil.which("zerotier-cli")
    if path:
        return [path]
    if shutil.which("distrobox-host-exec"):
        return ["distrobox-host-exec", "zerotier-cli"]
    raise ClusterError(
        "ZeroTier no esta instalado o zerotier-cli no esta en el PATH.",
        "Instala con: curl -s https://install.zerotier.com | sudo bash. Si ZeroTier esta en el host "
        "de un contenedor, exporta CONWAY_ZEROTIER_CLI='distrobox-host-exec zerotier-cli'.",
    )


def run_zerotier(arguments: list[str]) -> subprocess.CompletedProcess:
    """Run zerotier-cli as the normal user; `sudo -n` only if it needs no password."""
    command = zerotier_command() + arguments
    try:
        result = run(command, capture_output=True)
    except OSError as exc:
        raise ClusterError(f"No se pudo ejecutar `{shlex.join(command)}`: {exc}.") from exc
    if result.returncode != 0 and shutil.which("sudo") and command[0] != "distrobox-host-exec":
        try:
            elevated = run(["sudo", "-n"] + command, capture_output=True)
        except OSError:
            elevated = None
        if elevated is not None and elevated.returncode == 0:
            return elevated
    return result


def zerotier_failure(command: list[str], result: subprocess.CompletedProcess, what: str) -> ClusterError:
    detail = (result.stderr or result.stdout or "").strip() or "sin salida"
    lowered = detail.lower()
    action = (AUTHTOKEN_HELP if "authtoken" in lowered or "permission" in lowered or
              "unable to read" in lowered or "missing" in lowered else
              "Revisa que el servicio zerotier-one este activo (sudo systemctl status zerotier-one).")
    return ClusterError(
        f"{what}: `{shlex.join(command)}` termino con codigo {result.returncode}: {detail}",
        action,
    )


def zt_networks() -> list[dict]:
    command = zerotier_command() + ["-j", "listnetworks"]
    result = run_zerotier(["-j", "listnetworks"])
    if result.returncode != 0:
        raise zerotier_failure(command, result, "No se pudo consultar las redes de ZeroTier")
    try:
        networks = json.loads(result.stdout)
    except ValueError as exc:
        raise ClusterError(f"`{shlex.join(command)}` devolvio una respuesta no JSON: {result.stdout.strip()[:200]}") from exc
    return networks if isinstance(networks, list) else []


def network_status(networks: list[dict], network_id: str) -> str | None:
    wanted = network_id.strip().lower()
    for network in networks:
        if str(network.get("nwid", network.get("id", ""))).lower() == wanted:
            return str(network.get("status", "")).upper() or "DESCONOCIDO"
    return None


def zt_ip() -> str | None:
    result = run(["ip", "-o", "-4", "addr", "show"], capture_output=True)
    for line in result.stdout.splitlines():
        parts = line.split()
        if len(parts) < 4 or not parts[1].startswith("zt"):
            continue
        if "inet" in parts:
            return parts[parts.index("inet") + 1].split("/")[0]
    return None


def wait_zt_ip(timeout: int = 120) -> str:
    for _ in range(timeout):
        ip = zt_ip()
        if ip:
            return ip
        time.sleep(1)
    raise ClusterError(
        "ZeroTier no tiene IP en este nodo.",
        "El nodo aun no esta autorizado. Ejecuta el servidor para autorizarlo "
        "o autorizalo en el panel de ZeroTier.",
    )


def join_network(network_id: str, skip: bool) -> None:
    if skip:
        return
    status = network_status(zt_networks(), network_id)
    if status == "OK":
        print(f"ZeroTier: ya unido a {network_id}")
        return
    if status is not None:
        # Already joined: joining again does not change authorization.
        print(f"AVISO: la red {network_id} esta en estado {status}; autoriza este nodo en el panel de ZeroTier.")
        return
    command = zerotier_command() + ["join", network_id]
    result = run_zerotier(["join", network_id])
    if result.returncode != 0 and "already" not in (result.stdout + result.stderr).lower():
        raise zerotier_failure(command, result, f"No se pudo unir a la red {network_id}")
    print(f"ZeroTier: unido a {network_id}")


def zt_members(network_id: str, token: str) -> list[dict]:
    request = urllib.request.Request(
        f"{ZT_API}/network/{network_id}/member",
        headers={"Authorization": f"Bearer {token}"},
    )
    with urllib.request.urlopen(request, timeout=15) as response:
        return json.load(response)


def authorize_pending(config: dict, timeout: int = 30) -> None:
    """Autoriza a los miembros pendientes, incluido el propio servidor.

    Se ejecuta antes de esperar la IP local para evitar el bloqueo cuando la
    red es privada y el nodo servidor todavia no esta autorizado.
    """
    token = config.get("api_token", "")
    if not token:
        print("AVISO: no hay API token; autoriza este nodo en el panel de ZeroTier.")
        return

    network_id = config["network_id"]
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            members = zt_members(network_id, token)
        except (urllib.error.HTTPError, urllib.error.URLError, OSError) as exc:
            print(f"AVISO: no se pudo consultar ZeroTier: {exc}")
            time.sleep(2)
            continue

        pending = [
            m for m in members if not m.get("config", {}).get("authorized", False)
        ]
        if not pending:
            return
        for member in pending:
            member_id = member["id"]
            request = urllib.request.Request(
                f"{ZT_API}/network/{network_id}/member/{member_id}",
                data=json.dumps({"config": {"authorized": True}}).encode(),
                headers={
                    "Authorization": f"Bearer {token}",
                    "Content-Type": "application/json",
                },
                method="POST",
            )
            urllib.request.urlopen(request, timeout=15).read()
            print(f"Autorizando nodo {member_id}...")
        return

    print("AVISO: no se pudo confirmar la autorizacion del nodo servidor.")
