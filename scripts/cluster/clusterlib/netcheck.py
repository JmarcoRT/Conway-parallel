"""Diagnostico del equipo y de la red: doctor, netcheck y MTU."""

import ipaddress
import json
import os
import shutil
from pathlib import Path

from .common import ClusterError, run
from .config import load_config
from .zerotier import AUTHTOKEN_HELP, network_status, run_zerotier, zt_ip, zt_networks


def cmd_doctor(args) -> int:
    config = load_config(args.config)
    errors = 0

    if args.skip_zerotier:
        print("[OK   ] ZeroTier: omitido")
    else:
        try:
            status = network_status(zt_networks(), config["network_id"])
            print(f"[{'OK   ' if status == 'OK' else 'AVISO'}] ZeroTier red {config['network_id']}: {status or 'sin unir'}")
            ip = zt_ip()
            if ip:
                print(f"[OK   ] ZeroTier: {ip}")
            else:
                print("[ERROR] ZeroTier: sin IP; falta autorizacion")
                errors += 1
        except ClusterError as exc:
            print(f"[ERROR] ZeroTier: {exc.message}")
            errors += 1

    interfaces = zt_interfaces()
    for name, mtu in interfaces:
        print(f"[OK   ] Interfaz {name}: MTU {mtu}")
    server_ip = config.get("server_ip")
    if config.get("role") == "client" and server_ip and not args.skip_zerotier:
        lines, _ = mtu_report(server_ip, interfaces)
        print("\n".join(lines))

    compiler = os.environ.get("MPICXX", "mpicxx")
    if not shutil.which(compiler):
        print(f"[ERROR] MPICH: no se encontro {compiler}")
        errors += 1
    else:
        shown = run([compiler, "-show"], capture_output=True).stdout.lower()
        is_mpich = "mpich" in shown or "mpich" in compiler.lower()
        if is_mpich:
            print("[OK   ] MPICH")
        else:
            print("[ERROR] mpicxx no apunta a MPICH")
            errors += 1

    if shutil.which("nvidia-smi"):
        print("[OK   ] CUDA: nvidia-smi disponible")
    else:
        print("[AVISO] CUDA: no se encontro nvidia-smi")

    if errors:
        print("\nRevisa los ERROR antes de iniciar el cluster.")
        return 1

    print("\nTodo listo.")
    return 0


def wsl_networking_mode() -> str | None:
    """None outside WSL; otherwise "mirrored", "nat" or "desconocido"."""
    try:
        release = Path("/proc/sys/kernel/osrelease").read_text().lower()
    except OSError:
        return None
    if "microsoft" not in release:
        return None
    if shutil.which("wslinfo"):
        result = run(["wslinfo", "--networking-mode"], capture_output=True)
        mode = result.stdout.strip().lower()
        if result.returncode == 0 and mode:
            return mode
    return "desconocido"


def zerotier_peer_links(peers: list[dict]) -> list[tuple[str, str, int | None]]:
    """(address, DIRECT|RELAY, latency ms) for every LEAF peer of `zerotier-cli -j peers`."""
    links = []
    for peer in peers:
        if peer.get("role", "LEAF") != "LEAF":
            continue
        direct = any(path.get("active") or path.get("preferred") for path in peer.get("paths") or [])
        latency = peer.get("latency")
        links.append((str(peer.get("address", "?")), "DIRECT" if direct else "RELAY",
                      latency if isinstance(latency, int) and latency >= 0 else None))
    return links


def ping_rtt_ms(output: str) -> float | None:
    """Average RTT from iputils/busybox ping summary lines."""
    for line in output.splitlines():
        if "min/avg/max" in line and "=" in line:
            try:
                return float(line.split("=", 1)[1].strip().split("/")[1])
            except (IndexError, ValueError):
                return None
    return None


# ICMP payloads for packets of 1200, 1280, 1400 and 1500 bytes (payload + 28).
MTU_PROBE_PAYLOADS = (1172, 1252, 1372, 1472)
MTU_FALLBACK_PAYLOAD = 1072  # 1100-byte packets, when even 1200 is lost.
ICMP_OVERHEAD = 28


def zt_interfaces() -> list[tuple[str, int]]:
    """(name, mtu) of every ZeroTier interface (zt*) from `ip -o link show`."""
    try:
        result = run(["ip", "-o", "link", "show"], capture_output=True)
    except OSError:
        return []
    interfaces = []
    for line in result.stdout.splitlines():
        parts = line.split()
        if len(parts) < 2 or not parts[1].startswith("zt"):
            continue
        name = parts[1].rstrip(":").split("@")[0]
        try:
            mtu = int(parts[parts.index("mtu") + 1])
        except (ValueError, IndexError):
            continue
        interfaces.append((name, mtu))
    return interfaces


def ping_df(ip: str, payload: int) -> bool | None:
    """True if a packet with Don't Fragment and this ICMP payload gets a reply; None if unsupported."""
    try:
        result = run(["ping", "-M", "do", "-s", str(payload), "-c", "3", "-W", "2", "-q", ip], capture_output=True)
    except OSError:
        return None
    if result.returncode == 0:
        return True
    error = (result.stderr or "").lower()
    if "invalid" in error or "usage" in error or "unrecognized" in error:
        return None
    return False


def probe_path_mtu(ip: str, interface_mtu: int) -> tuple[int | None, int | None] | None:
    """(largest packet that passes, smallest that is lost), in bytes; None if ping lacks -M do."""
    largest_ok = smallest_lost = None
    sizes = sorted({p for p in MTU_PROBE_PAYLOADS if p + ICMP_OVERHEAD <= interface_mtu}
                   | {interface_mtu - ICMP_OVERHEAD})
    for payload in sizes:
        passed = ping_df(ip, payload)
        if passed is None:
            return None
        if not passed:
            smallest_lost = payload + ICMP_OVERHEAD
            break
        largest_ok = payload + ICMP_OVERHEAD
    if largest_ok is None and smallest_lost is not None:
        passed = ping_df(ip, MTU_FALLBACK_PAYLOAD)
        if passed:
            largest_ok = MTU_FALLBACK_PAYLOAD + ICMP_OVERHEAD
    return largest_ok, smallest_lost


def mtu_report(ip: str, interfaces: list[tuple[str, int]]) -> tuple[list[str], int]:
    """Printable lines and warning count for the effective MTU towards one peer."""
    if not interfaces:
        return ([f"[AVISO] MTU hacia {ip}: no hay interfaz zt* en este sistema (ZeroTier en Windows?); "
                 "no se comprobo."], 1)
    name, mtu = interfaces[0]
    probe = probe_path_mtu(ip, mtu)
    if probe is None:
        return ([f"[AVISO] MTU hacia {ip}: este ping no admite `-M do`; instala iputils-ping para comprobarlo."], 1)
    largest_ok, smallest_lost = probe
    if smallest_lost is None:
        return ([f"[OK   ] MTU hacia {ip}: pasan paquetes de {largest_ok} bytes (interfaz {name}, MTU {mtu})."], 0)
    if largest_ok is None:
        return ([f"[ERROR] MTU hacia {ip}: se pierden incluso paquetes de {MTU_FALLBACK_PAYLOAD + ICMP_OVERHEAD} "
                 f"bytes con DF (interfaz {name}, MTU {mtu}).",
                 "        Revisa la ruta (netcheck sin RELAY, firewall) antes de ajustar el MTU."], 1)
    return ([
        f"[AVISO] MTU hacia {ip}: pasan paquetes de {largest_ok} bytes y se pierden los de {smallest_lost} "
        f"(interfaz {name} con MTU {mtu}).",
        "        Con paquetes grandes TCP se queda colgado (p. ej. en \"simulation begin\").",
        "        Ejecuta en ESTE equipo y en el otro (Linux/WSL):",
        f"          sudo ip link set dev {name} mtu {largest_ok}",
        "        Se pierde al reiniciar ZeroTier o WSL: vuelve a aplicarlo tras reiniciar.",
    ], 1)


def cmd_netcheck(args) -> int:
    warnings = 0
    mode = wsl_networking_mode()
    if mode is None:
        print("[OK   ] Linux nativo (sin NAT de WSL)")
    elif mode == "mirrored":
        print("[OK   ] WSL2 en modo mirrored")
    else:
        warnings += 1
        print(f"[AVISO] WSL2 con red '{mode}': ZeroTier queda detras del NAT de Windows y suele caer a RELAY.")
        print("        Solucion: en Windows, %UserProfile%\\.wslconfig con [wsl2] networkingMode=mirrored,")
        print("        luego `wsl --shutdown` y reiniciar ZeroTier. Alternativa: ZeroTier instalado en Windows.")

    if not args.skip_zerotier:
        peers = None
        result = run_zerotier(["-j", "peers"])
        if result.returncode == 0:
            try:
                peers = json.loads(result.stdout)
            except ValueError:
                peers = None
        if peers is None:
            warnings += 1
            print("[AVISO] No se pudo leer `zerotier-cli -j peers`.")
            print("        " + AUTHTOKEN_HELP.replace("\n", "\n        "))
        else:
            links = zerotier_peer_links(peers)
            if not links:
                print("[AVISO] ZeroTier no ve otros nodos todavia.")
            for address, link, latency in links:
                shown = f"{latency} ms" if latency is not None else "sin medir"
                if link == "RELAY":
                    warnings += 1
                print(f"[{'OK   ' if link == 'DIRECT' else 'AVISO'}] Par {address}: {link}, latencia {shown}")
            if any(link == "RELAY" for _, link, _ in links):
                print("        RELAY = trafico por servidores de ZeroTier: mucha latencia y ~decenas de KB/s.")
                print("        Pongan los equipos en la misma red/hotspot y usen WSL mirrored para lograr DIRECT.")

    rtts = []
    interfaces = zt_interfaces()
    for name, mtu in interfaces:
        print(f"[OK   ] Interfaz {name}: MTU {mtu}")
    for ip in args.ips:
        result = run(["ping", "-c", str(args.count), "-q", ip], capture_output=True)
        rtt = ping_rtt_ms(result.stdout)
        if rtt is None:
            warnings += 1
            print(f"[ERROR] ping {ip}: sin respuesta")
            continue
        rtts.append(rtt)
        print(f"[{'OK   ' if rtt < 20 else 'AVISO'}] ping {ip}: RTT medio {rtt:.1f} ms")
        if not args.skip_mtu:
            lines, count = mtu_report(ip, interfaces)
            warnings += count
            print("\n".join(lines))
    if rtts:
        worst = max(rtts)
        # Original loop: two chained Sendrecv per generation (~1 RTT); ghost
        # zones of depth k: one non-blocking exchange (~RTT/2) every k generations.
        print(f"\nCoste de red estimado por generacion: ~{worst:.1f} ms con CONWAY_CLUSTER_HALO_DEPTH=0, "
              f"~{worst / 2 / 16:.2f} ms con la profundidad por defecto (16).")

    print("\nRed lista para el benchmark." if not warnings else f"\n{warnings} aviso(s) de red.")
    return 0 if not warnings else 1


def announced_ip(destination: str) -> str:
    if ipaddress.IPv4Address(destination).is_loopback:
        return destination
    try:
        result = run(["ip", "-o", "-4", "route", "get", destination], capture_output=True)
    except OSError:
        return ""
    tokens = result.stdout.split()
    fields = dict(zip(tokens, tokens[1:]))
    if fields.get("dev", "").startswith("zt"):
        return fields.get("src", "")
    return ""
