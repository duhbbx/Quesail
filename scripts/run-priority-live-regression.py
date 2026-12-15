#!/usr/bin/env python3
"""Inventory and run Phase 5B priority-datasource boundary & live regression checks."""

from __future__ import annotations

import argparse
import os
import pathlib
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
    parser.add_argument("--run", action="store_true", help="Execute deterministic offline/loopback boundary tests (add --live for env-gated containers).")
    parser.add_argument("--live", action="store_true", help="Include opt-in live container slots gated by QUESAIL_LIVE_*.")
    parser.add_argument("--build-dir", type=pathlib.Path, default=ROOT / "build", help="CMake build directory (default: ./build).")
    args = parser.parse_args()

    if args.inventory or not args.run:
        rc = print_inventory()
        if not args.run:
            return rc
    return run_suite(args.build_dir, args.live)


if __name__ == "__main__":
    raise SystemExit(main())
