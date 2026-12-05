#!/usr/bin/env python3
"""Bootstrap minimo del cluster de Conway Parallel.

Python prepara la red y lanza los procesos; el binario C++ forma el
MPI_Comm. No usa SSH ni mpirun entre nodos.

Uso:
    python3 cluster.py init
    python3 cluster.py doctor
    python3 cluster.py server
    python3 cluster.py client
    python3 cluster.py netcheck [IP_ZT ...]

Prueba local sin ZeroTier:
    python3 cluster.py --skip-zerotier --config /tmp/n0.json init ...
"""

import subprocess
import sys

from clusterlib.common import (
    DEFAULT_CONFIG,
    SCRIPT_DIR,
    REPO_ROOT,
    default_binary,
    DEFAULT_BINARY,
    ZT_API,
    DEFAULT_HTTP_PORT,
    DEFAULT_TIMEOUT,
    DEFAULT_BENCH_TIMEOUT,
    INTERACTIVE_PROTOCOL,
    PROGRESS_PROTOCOL,
    PROGRESS_STAGES,
    NODES_INTERVAL,
    HEALTH_INTERVAL,
    HEALTH_TIMEOUT,
    DEFAULT_STALL_WARNING,
    STALL_NS_PER_CELL,
    LOBBY_PROTOCOL,
    LOBBY_POLL_INTERVAL,
    MIN_LOBBY_CLIENTS,
    ClusterError,
    LobbyError,
    printable,
    run,
)
from clusterlib.lobby import (
    Lobby,
)
from clusterlib.config import (
    load_config,
    save_config,
    ask,
    init_config,
    cmd_init,
)
from clusterlib.zerotier import (
    AUTHTOKEN_HELP,
    zerotier_command,
    run_zerotier,
    zerotier_failure,
    zt_networks,
    network_status,
    zt_ip,
    wait_zt_ip,
    join_network,
    zt_members,
    authorize_pending,
)
from clusterlib.netcheck import (
    cmd_doctor,
    wsl_networking_mode,
    zerotier_peer_links,
    ping_rtt_ms,
    MTU_PROBE_PAYLOADS,
    MTU_FALLBACK_PAYLOAD,
    ICMP_OVERHEAD,
    zt_interfaces,
    ping_df,
    probe_path_mtu,
    mtu_report,
    cmd_netcheck,
    announced_ip,
)
from clusterlib.runtime import (
    ensure_binary,
    run_timeout,
    run_binary,
    plan_url,
    plan_ports,
)
from clusterlib.progress import (
    stall_warning_seconds,
    StageWatch,
    ClientProgress,
    parse_progress_query,
    NodeTracker,
)
from clusterlib.supervision import (
    monitor_client,
    stop_child,
)
from clusterlib.http_server import (
    ClusterHandler,
    make_cluster_server,
)
from clusterlib.terminal_server import (
    auto_authorize,
    terminal_lobby,
    run_cli_session,
    cmd_server,
)
from clusterlib.client import (
    LobbyClient,
    wait_for_assignment,
    run_assignment,
    cmd_client,
)
from clusterlib.app_protocol import (
    ui_message,
    ui_defaults,
    CommandReader,
    emit_lobby,
    lobby_phase,
)
from clusterlib.session_log import (
    bench_diag_dir,
    open_session_log,
    bench_rank_line,
    bench_stage_line,
)
from clusterlib.relay import (
    interactive_bench_timeout,
    relay_session,
)
from clusterlib.ui_server import (
    run_ui_session,
    ui_server,
)
from clusterlib.cli import (
    build_parser,
    main,
)

if __name__ == "__main__":
    raise SystemExit(main())
