#!/usr/bin/env python3
"""Inventory and run Phase 5B priority-datasource boundary & live regression checks."""

from __future__ import annotations

import argparse
import glob
import os
import pathlib
import platform
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

MATRIX = [
    {
        "driver": "PostgreSQL",
        "kind": "postgresql",
        "existing_suite": "quesail-postgres",
        "priority_slot": "livePostgreSqlBoundaries",
        "env_prefix": "QUESAIL_LIVE_PG",
        "default_port": 5432,
    },
    {
        "driver": "MySQL",
        "kind": "mysql",
        "existing_suite": "quesail-mysql-schema",
        "priority_slot": "liveMySqlBoundaries",
        "env_prefix": "QUESAIL_LIVE_MYSQL",
        "default_port": 3306,
    },
    {
        "driver": "Oracle",
        "kind": "oracle",
        "existing_suite": "quesail-oracle",
        "priority_slot": "liveOracleBoundaries",
        "env_prefix": "QUESAIL_LIVE_ORACLE",
        "default_port": 1521,
    },
    {
        "driver": "SQL Server",
        "kind": "sqlserver",
        "existing_suite": "quesail-native-drivers",
        "priority_slot": "liveSqlServerBoundaries",
        "env_prefix": "QUESAIL_LIVE_MSSQL",
        "default_port": 1433,
    },
    {
        "driver": "Dameng (达梦 DM8)",
        "kind": "dameng",
        "existing_suite": "quesail-native-drivers",
        "priority_slot": "liveDamengBoundaries",
        "env_prefix": "QUESAIL_LIVE_DAMENG",
        "default_port": 5236,
    },
    {
        "driver": "Kingbase (人大金仓)",
        "kind": "kingbase",
        "existing_suite": "quesail-schema-compare / quesail-routines",
        "priority_slot": "liveKingbaseBoundaries",
        "env_prefix": "QUESAIL_LIVE_KINGBASE",
        "default_port": 54321,
    },
    {
        "driver": "OceanBase",
        "kind": "oceanbase",
        "existing_suite": "quesail-agent / quesail-routines",
        "priority_slot": "liveOceanBaseBoundaries",
        "env_prefix": "QUESAIL_LIVE_OCEANBASE",
        "default_port": 2881,
    },
    {
        "driver": "ClickHouse",
        "kind": "clickhouse",
        "existing_suite": "quesail-priority-datasources",
        "priority_slot": "liveClickHouseBoundaries",
        "env_prefix": "QUESAIL_LIVE_CLICKHOUSE",
        "default_port": 9000,
    },
    {
        "driver": "Redis",
        "kind": "redis",
        "existing_suite": "quesail-native-drivers",
        "priority_slot": "liveRedisBoundaries",
        "env_prefix": "QUESAIL_LIVE_REDIS",
        "default_port": 6379,
    },
    {
        "driver": "Elasticsearch",
        "kind": "elasticsearch",
        "existing_suite": "quesail-priority-datasources",
        "priority_slot": "liveElasticsearchBoundaries",
        "env_prefix": "QUESAIL_LIVE_ES",
        "default_port": 9200,
    },
    {
        "driver": "Kafka",
        "kind": "kafka",
        "existing_suite": "quesail-native-drivers",
        "priority_slot": "liveKafkaBoundaries",
        "env_prefix": "QUESAIL_LIVE_KAFKA",
        "default_port": 9092,
    },
    {
        "driver": "MongoDB",
        "kind": "mongodb",
        "existing_suite": "quesail-priority-datasources",
        "priority_slot": "liveMongoDbBoundaries",
        "env_prefix": "QUESAIL_LIVE_MONGO",
        "default_port": 27017,
    },
]


def print_inventory() -> int:
    print("Priority Datasources Regression Matrix (12 High-Frequency Engines)")
    print(f"{'Datasource':<22} {'Env Gate':<26} {'Configured':<12} {'Boundary Slot'}")
    print("-" * 92)
    for row in MATRIX:
        port_var = f"{row['env_prefix']}_PORT"
        configured = "YES" if os.environ.get(port_var, "").strip() else "no (opt-in)"
        print(f"{row['driver']:<22} {port_var:<26} {configured:<12} {row['priority_slot']}")
    print("\nNote: Zero auto-connect policy applies. Unset live slots QSKIP safely while offline/loopback boundaries always run.")
    return 0


def _probe_command(cmd: list[str], timeout_sec: float = 3.0) -> tuple[bool, str]:
    try:
        proc = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            timeout=timeout_sec,
            check=False,
        )
        out = (proc.stdout or proc.stderr or "").strip().splitlines()
        summary = out[0] if out else f"exit={proc.returncode}"
        return proc.returncode == 0, summary
    except (OSError, subprocess.TimeoutExpired) as exc:
        return False, str(exc)


def _find_oracle_instant_client_libs() -> list[str]:
    system = platform.system()
    if system == "Darwin":
        patterns = ["libclntsh*.dylib"]
    elif system == "Windows":
        patterns = ["oci.dll"]
    else:
        patterns = ["libclntsh.so*"]

    search_dirs: list[pathlib.Path] = []
    for env_key in ("ORACLE_HOME", "OCI_LIB_DIR", "DYLD_LIBRARY_PATH", "LD_LIBRARY_PATH"):
        raw = os.environ.get(env_key, "")
        for part in raw.split(os.pathsep):
            part = part.strip()
            if part:
                p = pathlib.Path(part)
                search_dirs.append(p)
                search_dirs.append(p / "lib")

    home = pathlib.Path.home()
    search_dirs.extend([
        pathlib.Path("/opt/oracle"),
        pathlib.Path("/usr/local/lib"),
        pathlib.Path("/opt/homebrew/lib"),
        home / "Downloads",
    ])
    for instant_glob in ("/opt/oracle/instantclient*", str(home / "Downloads" / "instantclient*")):
        for match in glob.glob(instant_glob):
            search_dirs.append(pathlib.Path(match))

    found: list[str] = []
    seen: set[str] = set()
    for directory in search_dirs:
        if not directory.is_dir():
            continue
        for pat in patterns:
            for item in directory.glob(pat):
                resolved = str(item)
                if resolved not in seen and item.is_file():
                    seen.add(resolved)
                    found.append(resolved)
    return sorted(found)


def check_prereqs() -> int:
    print("Priority 5-Engine & Offline Bundle Prerequisites Check")
    print("=" * 72)

    # 1. Container runtimes: docker / orbstack
    docker_bin = shutil.which("docker")
    orbctl_bin = shutil.which("orbctl")
    orbstack_app = pathlib.Path("/Applications/OrbStack.app")
    if docker_bin:
        daemon_ok, info = _probe_command([docker_bin, "version", "--format", "{{.Server.Version}}"])
        status = f"daemon reachable (server {info})" if daemon_ok else f"installed at {docker_bin}, daemon not running ({info})"
        print(f"  docker          : {status}")
    else:
        print("  docker          : NOT FOUND")

    if orbctl_bin or orbstack_app.exists():
        orb_ok, orb_info = _probe_command([orbctl_bin, "status"]) if orbctl_bin else (False, "app present")
        print(f"  orbstack        : {'running' if orb_ok else 'present'} ({orb_info})")
    else:
        print("  orbstack        : not detected")

    # 2. Maven (mvn) & Python 3
    mvn_bin = shutil.which("mvn")
    if mvn_bin:
        _, mvn_ver = _probe_command([mvn_bin, "-version"])
        print(f"  mvn             : {mvn_bin} ({mvn_ver})")
    else:
        print("  mvn             : NOT FOUND (optional for local offline Maven bundle staging)")

    py_bin = shutil.which("python3") or sys.executable
    print(f"  python3         : {py_bin} ({platform.python_version()})")

    # 3. Managed driver directories
    home = pathlib.Path.home()
    driver_dirs = [
        home / ".local" / "share" / "Quesail" / "drivers",
        home / ".local" / "share" / "Quesail" / "components",
        home / "Library" / "Application Support" / "Quesail" / "drivers",
        home / "Library" / "Application Support" / "Quesail" / "components",
    ]
    print("\nManaged Driver / Component Directories:")
    for d in driver_dirs:
        if d.is_dir():
            jars = list(d.rglob("*.jar"))
            workers = [p.name for p in d.rglob("quesail-*-worker*")]
            print(f"  [EXISTS] {d} (jars={len(jars)}, workers={len(workers)})")
        else:
            print(f"  [absent] {d}")

    # 4. Oracle Instant Client
    oci_libs = _find_oracle_instant_client_libs()
    print("\nOracle Instant Client Libraries:")
    if oci_libs:
        for lib in oci_libs:
            print(f"  [FOUND]  {lib}")
    else:
        print("  [absent] No libclntsh / oci.dll detected in ORACLE_HOME, OCI_LIB_DIR, or standard paths.")
        print("           Note: Quesail can use managed ojdbc11 (JDBC Thin) without Instant Client if Java 17+ is installed.")
    return 0


def print_docker_plan() -> int:
    print("Ephemeral Single-Shot Container & Env Templates (5 Deferred Engines)")
    print("Policy: Always bind 127.0.0.1, use --rm, and generate an ephemeral password at runtime.")
    print("Example password generation: export TEST_PASSWORD=\"$(openssl rand -hex 12)\"\n")

    plans = [
        (
            "Oracle (Free 23 / JDBC Thin or OCI)",
            "docker run --rm -d --name quesail-oracle-ephemeral -p 127.0.0.1:1521:1521 \\\n"
            "  -e ORACLE_PASSWORD=\"${TEST_PASSWORD}\" gvenzl/oracle-free:23-slim",
            [
                "export QUESAIL_LIVE_ORACLE_HOST=127.0.0.1",
                "export QUESAIL_LIVE_ORACLE_PORT=1521",
                "export QUESAIL_LIVE_ORACLE_USER=system",
                "export QUESAIL_LIVE_ORACLE_PASSWORD=\"${TEST_PASSWORD}\"",
                "export QUESAIL_LIVE_ORACLE_DB=FREEPDB1",
            ],
            "quesail-oracle-ephemeral",
        ),
        (
            "Dameng DM8 (达梦 DM8)",
            "docker run --rm -d --name quesail-dm8-ephemeral -p 127.0.0.1:5236:5236 \\\n"
            "  -e CASE_SENSITIVE=0 -e SYSDBA_PWD=\"${TEST_PASSWORD}\" <your-registry>/dm8:latest",
            [
                "export QUESAIL_LIVE_DAMENG_HOST=127.0.0.1",
                "export QUESAIL_LIVE_DAMENG_PORT=5236",
                "export QUESAIL_LIVE_DAMENG_USER=SYSDBA",
                "export QUESAIL_LIVE_DAMENG_PASSWORD=\"${TEST_PASSWORD}\"",
                "export QUESAIL_LIVE_DAMENG_JAR=/path/to/DmJdbcDriver18.jar",
            ],
            "quesail-dm8-ephemeral",
        ),
        (
            "KingbaseES (人大金仓 V8/V9)",
            "docker run --rm -d --name quesail-kingbase-ephemeral -p 127.0.0.1:54321:54321 \\\n"
            "  -e KINGBASE_USER=system -e KINGBASE_PASSWORD=\"${TEST_PASSWORD}\" <your-registry>/kingbase-es:v8",
            [
                "export QUESAIL_LIVE_KINGBASE_HOST=127.0.0.1",
                "export QUESAIL_LIVE_KINGBASE_PORT=54321",
                "export QUESAIL_LIVE_KINGBASE_USER=system",
                "export QUESAIL_LIVE_KINGBASE_PASSWORD=\"${TEST_PASSWORD}\"",
                "export QUESAIL_LIVE_KINGBASE_DB=test",
                "export QUESAIL_LIVE_KINGBASE_JAR=/path/to/kingbase8.jar",
            ],
            "quesail-kingbase-ephemeral",
        ),
        (
            "OceanBase (CE Slim, MySQL/Oracle Mode; cold start >90s)",
            "docker run --rm -d --name quesail-ob-ephemeral -p 127.0.0.1:2881:2881 \\\n"
            "  -e MODE=slim -e OB_SYS_PASSWORD=\"${TEST_PASSWORD}\" oceanbase/oceanbase-ce:latest",
            [
                "export QUESAIL_LIVE_OCEANBASE_HOST=127.0.0.1",
                "export QUESAIL_LIVE_OCEANBASE_PORT=2881",
                "export QUESAIL_LIVE_OCEANBASE_USER=root@sys",
                "export QUESAIL_LIVE_OCEANBASE_PASSWORD=\"${TEST_PASSWORD}\"",
                "export QUESAIL_LIVE_OCEANBASE_MODE=mysql",
            ],
            "quesail-ob-ephemeral",
        ),
        (
            "Apache Kafka (Single-Node KRaft, requires librdkafka or KafkaWorker)",
            "docker run --rm -d --name quesail-kafka-ephemeral -p 127.0.0.1:9092:9092 \\\n"
            "  -e KAFKA_NODE_ID=1 -e KAFKA_PROCESS_ROLES=broker,controller \\\n"
            "  -e KAFKA_LISTENERS=PLAINTEXT://0.0.0.0:9092,CONTROLLER://0.0.0.0:9093 \\\n"
            "  -e KAFKA_ADVERTISED_LISTENERS=PLAINTEXT://127.0.0.1:9092 \\\n"
            "  -e KAFKA_CONTROLLER_LISTENER_NAMES=CONTROLLER \\\n"
            "  -e KAFKA_LISTENER_SECURITY_PROTOCOL_MAP=CONTROLLER:PLAINTEXT,PLAINTEXT:PLAINTEXT \\\n"
            "  -e KAFKA_CONTROLLER_QUORUM_VOTERS=1@127.0.0.1:9093 \\\n"
            "  -e KAFKA_OFFSETS_TOPIC_REPLICATION_FACTOR=1 apache/kafka:latest",
            [
                "export QUESAIL_LIVE_KAFKA_HOST=127.0.0.1",
                "export QUESAIL_LIVE_KAFKA_PORT=9092",
            ],
            "quesail-kafka-ephemeral",
        ),
    ]

    for idx, (title, docker_cmd, env_lines, cname) in enumerate(plans, start=1):
        print(f"[{idx}/5] {title}")
        print(f"  Start : {docker_cmd}")
        for line in env_lines:
            print(f"  Env   : {line}")
        print(f"  Stop  : docker stop {cname}  # auto-removed via --rm")
        print()

    print("Run gated live checks after container readiness:")
    print("  python3 scripts/run-priority-live-regression.py --run --live --build-dir build")
    return 0


def run_suite(build_dir: pathlib.Path, live: bool) -> int:
    exe = build_dir / "quesail-priority-datasources-tests"
    if os.name == "nt" and not exe.is_file():
        exe = build_dir / "Release" / "quesail-priority-datasources-tests.exe"
    if not exe.is_file():
        print(f"ERROR: test executable not found in {build_dir}: {exe}", file=sys.stderr)
        return 2

    cmd = [str(exe)]
    if not live:
        cmd.extend([
            "priorityDialectSafetyAndEditBoundaries",
            "sqliteAndDuckDbBoundedResultsLobCancellation",
            "elasticsearchHttpLoopbackBoundaryRegression",
            "clickHouseBoundariesAndSafeCatalogSettings",
            "mongoDbDocumentCommandAndFormattingBoundaries",
        ])

    env = dict(os.environ)
    env.setdefault("QT_QPA_PLATFORM", "offscreen")
    print(f"Running: {' '.join(cmd)}")
    proc = subprocess.run(cmd, env=env, text=True)
    return proc.returncode


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inventory", action="store_true", help="Display the 12-datasource matrix and opt-in env status.")
    parser.add_argument("--check-prereqs", action="store_true", help="Inspect docker/orbstack, mvn, python3, managed driver dirs, and Oracle Instant Client libs.")
    parser.add_argument("--docker-plan", action="store_true", help="Print non-destructive ephemeral single-shot container startup & env var templates for the 5 deferred engines.")
    parser.add_argument("--run", action="store_true", help="Execute deterministic offline/loopback boundary tests (add --live for env-gated containers).")
    parser.add_argument("--live", action="store_true", help="Include opt-in live container slots gated by QUESAIL_LIVE_*.")
    parser.add_argument("--build-dir", type=pathlib.Path, default=ROOT / "build", help="CMake build directory (default: ./build).")
    args = parser.parse_args()

    did_action = False
    if args.inventory:
        print_inventory()
        did_action = True
    if args.check_prereqs:
        check_prereqs()
        did_action = True
    if args.docker_plan:
        print_docker_plan()
        did_action = True
    if args.run:
        return run_suite(args.build_dir, args.live)
    if not did_action:
        return print_inventory()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
