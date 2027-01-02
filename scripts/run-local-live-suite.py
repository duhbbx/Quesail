#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Quesail Contributors
"""Unified local/CI runner for Quesail live-db verification suites."""

from __future__ import annotations

import argparse
import dataclasses
import glob
import json
import os
import pathlib
import subprocess
import sys
import time
from typing import Dict, List, Optional, Sequence, Tuple


@dataclasses.dataclass(frozen=True)
class LiveSuiteSpec:
    key: str
    binary: str
    description: str


SUITES: Tuple[LiveSuiteSpec, ...] = (
    LiveSuiteSpec("top10-golden", "quesail-top10-golden-live-tests", "Top-10 mainstream J1-J11 + MySQL->PG"),
    LiveSuiteSpec("rbac-ops", "quesail-live-rbac-ops-tests", "Multi-role RBAC create/grant/deny/revoke/rotate"),
    LiveSuiteSpec("oracle-plsql", "quesail-oracle-plsql-migration-live-tests", "Oracle PL/SQL Test Window, Profiler, Compile, Rollback"),
    LiveSuiteSpec("storage-xmig", "quesail-live-storage-xmig-tests", "DBA storage/memory health + Oracle->openGauss/Dameng closed loop"),
    LiveSuiteSpec("business-ops", "quesail-live-business-ops-tests", "Schema/Data Diff+Sync, DBA Monitor/Locks/Explain, Dump/Export/Import/DataGen, Federated Join"),
)

# Ephemeral CI Docker Compose defaults matching deploy/docker/docker-compose.top20-live.yml.
COMPOSE_TIER_DEFAULTS: Dict[str, Dict[str, str]] = {
    "core": {
        "QUESAIL_LIVE_MYSQL_HOST": "127.0.0.1",
        "QUESAIL_LIVE_MYSQL_PORT": "33106",
        "QUESAIL_LIVE_MYSQL_USER": "root",
        "QUESAIL_LIVE_MYSQL_PASSWORD": "quesail_ci_only",
        "QUESAIL_LIVE_MYSQL_DB": "quesail",
        "QUESAIL_LIVE_PG_HOST": "127.0.0.1",
        "QUESAIL_LIVE_PG_PORT": "54432",
        "QUESAIL_LIVE_PG_USER": "postgres",
        "QUESAIL_LIVE_PG_PASSWORD": "quesail_ci_only",
        "QUESAIL_LIVE_PG_DB": "postgres",
    },
    "enterprise": {
        "QUESAIL_LIVE_SQLSERVER_HOST": "127.0.0.1",
        "QUESAIL_LIVE_SQLSERVER_PORT": "14433",
        "QUESAIL_LIVE_SQLSERVER_USER": "sa",
        "QUESAIL_LIVE_SQLSERVER_PASSWORD": "Quesail_CI_Only_1!",
        "QUESAIL_LIVE_SQLSERVER_DB": "master",
        "QUESAIL_LIVE_OPENGAUSS_HOST": "127.0.0.1",
        "QUESAIL_LIVE_OPENGAUSS_PORT": "55432",
        "QUESAIL_LIVE_OPENGAUSS_USER": "gaussdb",
        "QUESAIL_LIVE_OPENGAUSS_PASSWORD": "Quesail_CI_Only_1!",
        "QUESAIL_LIVE_OPENGAUSS_DB": "test",
    },
    "oracle": {
        "QUESAIL_LIVE_ORACLE_HOST": "127.0.0.1",
        "QUESAIL_LIVE_ORACLE_PORT": "15211",
        "QUESAIL_LIVE_ORACLE_USER": "quesail",
        "QUESAIL_LIVE_ORACLE_PASSWORD": "Quesail_CI_Only_1!",
        "QUESAIL_LIVE_ORACLE_DB": "FREEPDB1",
    },
    "olap": {
        "QUESAIL_LIVE_DORIS_HOST": "127.0.0.1",
        "QUESAIL_LIVE_DORIS_PORT": "39030",
        "QUESAIL_LIVE_DORIS_USER": "root",
        "QUESAIL_LIVE_DORIS_PASSWORD": "",
    },
}

DRIVER_JAR_COMPONENTS: Tuple[Tuple[str, str, str], ...] = (
    ("QUESAIL_LIVE_ORACLE_JAR", "oracle", "ojdbc11*.jar"),
    ("QUESAIL_LIVE_OPENGAUSS_JAR", "opengauss", "opengauss-jdbc*.jar"),
    ("QUESAIL_LIVE_DAMENG_JAR", "dameng", "DmJdbcDriver*.jar"),
    ("QUESAIL_LIVE_KINGBASE_JAR", "kingbase", "kingbase*.jar"),
)


def render_env_template() -> str:
    return "\n".join([
        "# Quesail Local Live-DB Test Suite env template",
        "# Copy to an untracked file (e.g. ~/.config/quesail/live-test.env) and pass via --env-file.",
        "# Never commit real passwords or read user profile databases.",
        "",
        "# Oracle 26ai Free",
        "# QUESAIL_LIVE_ORACLE_HOST=127.0.0.1",
        "# QUESAIL_LIVE_ORACLE_PORT=1521",
        "# QUESAIL_LIVE_ORACLE_USER=quesail",
        "# QUESAIL_LIVE_ORACLE_PASSWORD=",
        "# QUESAIL_LIVE_ORACLE_DB=FREEPDB1",
        "",
        "# openGauss",
        "# QUESAIL_LIVE_OPENGAUSS_HOST=127.0.0.1",
        "# QUESAIL_LIVE_OPENGAUSS_PORT=25432",
        "# QUESAIL_LIVE_OPENGAUSS_USER=gaussdb",
        "# QUESAIL_LIVE_OPENGAUSS_PASSWORD=",
        "# QUESAIL_LIVE_OPENGAUSS_DB=postgres",
        "",
        "# Dameng DM8",
        "# QUESAIL_LIVE_DAMENG_HOST=127.0.0.1",
        "# QUESAIL_LIVE_DAMENG_PORT=5236",
        "# QUESAIL_LIVE_DAMENG_USER=SYSDBA",
        "# QUESAIL_LIVE_DAMENG_PASSWORD=",
        "",
        "# MySQL / PostgreSQL / SQL Server / Doris",
        "# QUESAIL_LIVE_MYSQL_PORT=3306",
        "# QUESAIL_LIVE_MYSQL_USER=root",
        "# QUESAIL_LIVE_MYSQL_PASSWORD=",
        "# QUESAIL_LIVE_PG_PORT=5432",
        "# QUESAIL_LIVE_PG_USER=postgres",
        "# QUESAIL_LIVE_PG_PASSWORD=",
        "# QUESAIL_LIVE_SQLSERVER_PORT=1433",
        "# QUESAIL_LIVE_SQLSERVER_USER=sa",
        "# QUESAIL_LIVE_SQLSERVER_PASSWORD=",
        "# QUESAIL_LIVE_DORIS_PORT=9030",
        "# QUESAIL_LIVE_DORIS_USER=root",
        "# QUESAIL_LIVE_DORIS_PASSWORD=",
        "",
    ])


def load_env_file(path: pathlib.Path, env: Dict[str, str]) -> None:
    if not path.is_file():
        raise FileNotFoundError(f"Env file not found: {path}")
    for raw_line in path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, val = line.split("=", 1)
        key = key.strip()
        val = val.strip()
        if len(val) >= 2 and val[0] == val[-1] and val[0] in ("'", '"'):
            val = val[1:-1]
        if key and key not in env:
            env[key] = val


def apply_compose_tier_defaults(tier: str, env: Dict[str, str]) -> None:
    for key, val in COMPOSE_TIER_DEFAULTS.get(tier, {}).items():
        env.setdefault(key, val)


def populate_driver_jars_only(env: Dict[str, str]) -> None:
    """Resolve installed JDBC driver binary paths only (never credentials or profiles)."""
    components_root = pathlib.Path.home() / "Library" / "Application Support" / "Quesail" / "Quesail" / "components"
    for env_key, subdir, pattern in DRIVER_JAR_COMPONENTS:
        if env.get(env_key):
            continue
        matches = sorted(glob.glob(str(components_root / subdir / pattern)))
        if matches:
            env[env_key] = matches[-1]
    if not env.get("QUESAIL_LIVE_ORACLE_JAR"):
        fallback = pathlib.Path.home() / "Library" / "Application Support" / "Harbor" / "instantclient" / "ojdbc11.jar"
        if fallback.is_file():
            env["QUESAIL_LIVE_ORACLE_JAR"] = str(fallback)
    ic_dir = pathlib.Path.home() / "Library" / "Application Support" / "Harbor" / "instantclient"
    if (ic_dir / "libclntsh.dylib").exists() and not env.get("DYLD_LIBRARY_PATH"):
        env["DYLD_LIBRARY_PATH"] = str(ic_dir)


def select_suites(suite_csv: str) -> List[LiveSuiteSpec]:
    token = (suite_csv or "all").strip().lower()
    if token == "all":
        return list(SUITES)
    wanted = [t.strip().lower() for t in token.split(",") if t.strip()]
    by_key = {s.key: s for s in SUITES}
    unknown = [w for w in wanted if w not in by_key]
    if unknown:
        raise ValueError(f"Unknown suite(s): {', '.join(unknown)}")
    return [by_key[w] for w in wanted]


def render_markdown_report(results: Sequence[Dict[str, object]]) -> str:
    lines = [
        "### Live-DB Suites Scorecard",
        "",
        "| Suite | Binary | Status | Elapsed |",
        "| --- | --- | --- | --- |",
    ]
    for r in results:
        lines.append(f"| `{r['key']}` | `{r['binary']}` | **{r['status']}** | {r['elapsedMs']} ms |")
    lines.append("")
    return "\n".join(lines)


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Run Quesail live-db test suites")
    parser.add_argument("--list", action="store_true", help="List available live suites")
    parser.add_argument("--print-env-template", action="store_true", help="Print safe zero-credential env template")
    parser.add_argument("--env-file", type=pathlib.Path, help="Load env vars from untracked file")
    parser.add_argument("--compose-tier", choices=("core", "enterprise", "oracle", "olap"), default="", help="Apply CI Compose defaults")
    parser.add_argument("--suites", default="all", help="Comma-separated suite keys or 'all'")
    parser.add_argument("--build-dir", type=pathlib.Path, default=pathlib.Path("build"))
    parser.add_argument("--report-json", type=pathlib.Path)
    parser.add_argument("--report-md", type=pathlib.Path)
    parser.add_argument("--ci-gate", action="store_true", help="Exit non-zero if any executed suite fails")
    args = parser.parse_args(argv)

    if args.list:
        for s in SUITES:
            print(f"{s.key:<16} {s.binary:<42} {s.description}")
        return 0
    if args.print_env_template:
        print(render_env_template())
        return 0

    selected = select_suites(args.suites)
    env = dict(os.environ)
    if args.env_file:
        load_env_file(args.env_file, env)
    if args.compose_tier:
        apply_compose_tier_defaults(args.compose_tier, env)
    populate_driver_jars_only(env)

    results: List[Dict[str, object]] = []
    any_failed = False
    for s in selected:
        exe = args.build_dir / s.binary
        if not exe.is_file():
            results.append({"key": s.key, "binary": s.binary, "status": "missing", "elapsedMs": 0, "returncode": 127})
            any_failed = True
            print(f"[MISSING] {s.key}: {exe}", flush=True)
            continue
        start = time.monotonic()
        print(f"[RUN] {s.key} ({exe})", flush=True)
        proc = subprocess.run([str(exe)], env=env)
        elapsed_ms = int((time.monotonic() - start) * 1000)
        status = "pass" if proc.returncode == 0 else "fail"
        if proc.returncode != 0:
            any_failed = True
        results.append({
            "key": s.key,
            "binary": s.binary,
            "status": status,
            "elapsedMs": elapsed_ms,
            "returncode": proc.returncode,
        })

    if args.report_json:
        args.report_json.parent.mkdir(parents=True, exist_ok=True)
        args.report_json.write_text(json.dumps({"suites": results}, indent=2), encoding="utf-8")
    md = render_markdown_report(results)
    if args.report_md:
        args.report_md.parent.mkdir(parents=True, exist_ok=True)
        args.report_md.write_text(md, encoding="utf-8")
    print(md, flush=True)
    return 1 if (args.ci_gate and any_failed) else 0


if __name__ == "__main__":
    sys.exit(main())
