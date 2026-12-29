#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Quesail Contributors
"""Top-20 mainstream database live regression runner & scorecard generator."""

from __future__ import annotations

import argparse
import dataclasses
import json
import os
import pathlib
import socket
import subprocess
import sys
import time
from typing import Dict, List, Optional, Sequence, Tuple


@dataclasses.dataclass(frozen=True)
class EngineSpec:
    rank: int
    name: str
    kind_key: str
    tier: str
    category: str
    slot: str
    env_prefix: str
    default_port: int
    compose_service: str = ""
    compose_port: int = 0
    default_user: str = ""
    default_db: str = ""
    default_password: str = ""


REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_COMPOSE_FILE = REPO_ROOT / "deploy" / "docker" / "docker-compose.top20-live.yml"

ENGINES: Tuple[EngineSpec, ...] = (
    EngineSpec(1, "SQLite", "sqlite", "embedded", "embedded-sql", "live01SQLite", "QUESAIL_LIVE_SQLITE", 0),
    EngineSpec(2, "DuckDB", "duckdb", "embedded", "embedded-sql", "live02DuckDb", "QUESAIL_LIVE_DUCKDB", 0),
    EngineSpec(3, "MySQL", "mysql", "core", "relational-sql", "live03MySQL", "QUESAIL_LIVE_MYSQL", 3306, "mysql", 33106, "root", "quesail", "quesail_ci_only"),
    EngineSpec(4, "PostgreSQL", "postgres", "core", "relational-sql", "live04PostgreSQL", "QUESAIL_LIVE_PG", 5432, "postgres", 54432, "postgres", "postgres", "quesail_ci_only"),
    EngineSpec(5, "Oracle", "oracle", "external", "relational-sql", "live05Oracle", "QUESAIL_LIVE_ORACLE", 1521),
    EngineSpec(6, "SQLServer", "sqlserver", "extended", "relational-sql", "live06SQLServer", "QUESAIL_LIVE_SQLSERVER", 1433, "sqlserver", 14433, "sa", "master", "Quesail_CI_Only_1!"),
    EngineSpec(7, "Dameng", "dameng", "external", "relational-sql", "live07Dameng", "QUESAIL_LIVE_DAMENG", 5236, "", 0, "SYSDBA", ""),
    EngineSpec(8, "Kingbase", "kingbase", "external", "relational-sql", "live08Kingbase", "QUESAIL_LIVE_KINGBASE", 54321, "", 0, "system", "test"),
    EngineSpec(9, "OceanBase", "oceanbase", "external", "relational-sql", "live09OceanBase", "QUESAIL_LIVE_OB", 2881, "", 0, "root", "test"),
    EngineSpec(10, "ClickHouse", "clickhouse", "core", "olap-sql", "live10ClickHouse", "QUESAIL_LIVE_CLICKHOUSE", 9000, "clickhouse", 19000, "default", "default", "quesail_ci_only"),
    EngineSpec(11, "Doris", "doris", "olap", "olap-sql", "live11Doris", "QUESAIL_LIVE_DORIS", 9030, "doris", 39030, "root", ""),
    EngineSpec(12, "Redis", "redis", "core", "nosql-kv", "live12Redis", "QUESAIL_LIVE_REDIS", 6379, "redis", 16379, "", "", "quesail_ci_only"),
    EngineSpec(13, "MongoDb", "mongodb", "core", "nosql-document", "live13MongoDb", "QUESAIL_LIVE_MONGO", 27017, "mongo", 27117, "root", "admin", "quesail_ci_only"),
    EngineSpec(14, "Elasticsearch", "elasticsearch", "extended", "nosql-search", "live14Elasticsearch", "QUESAIL_LIVE_ES", 9200, "elasticsearch", 19200, "", ""),
    EngineSpec(15, "MariaDB", "mariadb", "core", "relational-sql", "live15MariaDB", "QUESAIL_LIVE_MARIADB", 3306, "mariadb", 33107, "root", "quesail", "quesail_ci_only"),
    EngineSpec(16, "TiDB", "tidb", "olap", "relational-sql", "live16TiDB", "QUESAIL_LIVE_TIDB", 4000, "tidb", 34000, "root", "test"),
    EngineSpec(17, "StarRocks", "starrocks", "olap", "olap-sql", "live17StarRocks", "QUESAIL_LIVE_STARROCKS", 9030, "", 0, "root", ""),
    EngineSpec(18, "OpenGauss", "opengauss", "olap", "relational-sql", "live18OpenGauss", "QUESAIL_LIVE_OPENGAUSS", 5432, "opengauss", 55432, "gaussdb", "postgres", "Quesail_CI_Only_1!"),
    EngineSpec(19, "Cassandra", "cassandra", "extended", "nosql-wide-column", "live19Cassandra", "QUESAIL_LIVE_CASSANDRA", 9042, "cassandra", 19042, "", ""),
    EngineSpec(20, "Neo4j", "neo4j", "extended", "nosql-graph", "live20Neo4j", "QUESAIL_LIVE_NEO4J", 7687, "neo4j", 17687, "neo4j", "neo4j", "quesail_ci_only"),
)


@dataclasses.dataclass(frozen=True)
class ExtendedHookSpec:
    name: str
    env_prefix: str
    default_port: int
    compose_service: str
    compose_port: int
    notes: str


EXTENDED_HOOKS: Tuple[ExtendedHookSpec, ...] = (
    ExtendedHookSpec(
        "GaussDB",
        "QUESAIL_LIVE_GAUSSDB",
        8000,
        "",
        0,
        "SELECT version(), SHOW sql_compatibility (A/B/C/PG/M), multi-variant JAR via QUESAIL_LIVE_GAUSSDB_JAR",
    ),
    ExtendedHookSpec(
        "ClickHouse-ALTER",
        "QUESAIL_LIVE_CLICKHOUSE",
        9000,
        "clickhouse",
        19000,
        "MergeTree CREATE -> ALTER ADD/MODIFY/COMMENT/TTL -> re-read -> DROP",
    ),
    ExtendedHookSpec(
        "Doris-ALTER",
        "QUESAIL_LIVE_DORIS",
        9030,
        "doris",
        39030,
        "CREATE -> ALTER ADD/MODIFY COMMENT -> re-read -> DROP",
    ),
    ExtendedHookSpec(
        "StarRocks-ALTER",
        "QUESAIL_LIVE_STARROCKS",
        9030,
        "",
        0,
        "External StarRocks ALTER column/comment lifecycle",
    ),
    ExtendedHookSpec(
        "Kafka",
        "QUESAIL_LIVE_KAFKA",
        9092,
        "kafka",
        19092,
        "KRaft cluster status, topic listing, resetOffset contract",
    ),
    ExtendedHookSpec(
        "RabbitMQ",
        "QUESAIL_LIVE_RABBITMQ",
        15672,
        "rabbitmq",
        15672,
        "HTTP management API overview, vhosts, topology & replayDlq contracts",
    ),
    ExtendedHookSpec(
        "RocketMQ",
        "QUESAIL_LIVE_ROCKETMQ",
        9876,
        "",
        0,
        "External RocketMQ DLQ replay, trace & resetOffsetByTime contracts",
    ),
    ExtendedHookSpec(
        "SQLite-SSH-Python3",
        "QUESAIL_LIVE_SQLITE_SSH",
        22,
        "",
        0,
        "Local python3 sqlite3 JSON/SQL fallback probe (optional SSH remote host/port)",
    ),
)


def print_extended_hooks() -> None:
    headers = ("Hook", "EnvPrefix", "DefaultPort", "ComposePort", "Verification")
    rows = [
        (
            h.name,
            h.env_prefix,
            str(h.default_port) if h.default_port else "-",
            str(h.compose_port) if h.compose_port else "-",
            h.notes,
        )
        for h in EXTENDED_HOOKS
    ]
    widths = [max(len(hdr), *(len(r[i]) for r in rows)) for i, hdr in enumerate(headers)]
    fmt = "  ".join(f"{{:<{w}}}" for w in widths)
    print(fmt.format(*headers))
    print("  ".join("-" * w for w in widths))
    for row in rows:
        print(fmt.format(*row))


def print_engine_table() -> None:
    headers = ("#", "Engine", "KindKey", "Tier", "Category", "EnvPrefix", "DefaultPort", "ComposePort")
    rows = [
        (
            str(e.rank),
            e.name,
            e.kind_key,
            e.tier,
            e.category,
            e.env_prefix,
            str(e.default_port) if e.default_port else "-",
            str(e.compose_port) if e.compose_port else "-",
        )
        for e in ENGINES
    ]
    widths = [max(len(h), *(len(r[i]) for r in rows)) for i, h in enumerate(headers)]
    fmt = "  ".join(f"{{:<{w}}}" for w in widths)
    print(fmt.format(*headers))
    print("  ".join("-" * w for w in widths))
    for row in rows:
        print(fmt.format(*row))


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


def select_engines(tier: str, engine_csv: Optional[str]) -> List[EngineSpec]:
    if engine_csv:
        wanted = {tok.strip().lower() for tok in engine_csv.split(",") if tok.strip()}
        selected = [e for e in ENGINES if e.name.lower() in wanted or e.kind_key.lower() in wanted]
        unknown = wanted - {e.name.lower() for e in selected} - {e.kind_key.lower() for e in selected}
        if unknown:
            raise ValueError(f"Unknown engine(s): {', '.join(sorted(unknown))}")
        return selected

    if tier == "embedded":
        return [e for e in ENGINES if e.tier == "embedded"]
    if tier == "core":
        return [e for e in ENGINES if e.tier in ("embedded", "core")]
    if tier == "extended":
        return [e for e in ENGINES if e.tier in ("embedded", "core", "extended")]
    if tier == "olap":
        return [e for e in ENGINES if e.tier in ("embedded", "olap")]
    if tier == "mq":
        return [e for e in ENGINES if e.tier == "embedded"]
    return list(ENGINES)


def run_compose(action: str, tier: str, compose_file: pathlib.Path, env: Dict[str, str]) -> int:
    profiles: List[str] = []
    if tier == "all":
        profiles = ["--profile", "all"]
    elif tier in ("core", "olap", "mq"):
        profiles = ["--profile", tier]
    elif tier == "extended":
        profiles = ["--profile", "core", "--profile", "extended"]
    else:
        return 0

    cmd = ["docker", "compose", "-f", str(compose_file), *profiles]
    if action == "up":
        cmd += ["up", "-d", "--wait"]
    elif action == "down":
        cmd += ["down", "-v", "--remove-orphans"]
    else:
        raise ValueError(f"Unsupported compose action: {action}")

    print(f"[compose] {' '.join(cmd)}", flush=True)
    proc = subprocess.run(cmd, env=env)
    return proc.returncode


def apply_compose_defaults(selected: Sequence[EngineSpec], env: Dict[str, str]) -> None:
    for e in selected:
        if not e.compose_service or e.compose_port <= 0:
            continue
        env.setdefault(f"{e.env_prefix}_HOST", "127.0.0.1")
        env.setdefault(f"{e.env_prefix}_PORT", str(e.compose_port))
        if e.default_user:
            env.setdefault(f"{e.env_prefix}_USER", e.default_user)
        if e.default_db:
            env.setdefault(f"{e.env_prefix}_DB", e.default_db)
        if e.default_password:
            env.setdefault(f"{e.env_prefix}_PASSWORD", e.default_password)


def wait_for_tcp(host: str, port: int, timeout_s: int) -> bool:
    deadline = time.monotonic() + max(0, timeout_s)
    while True:
        try:
            with socket.create_connection((host, port), timeout=2.0):
                return True
        except OSError:
            if time.monotonic() >= deadline:
                return False
            time.sleep(1.0)


def wait_for_selected_services(selected: Sequence[EngineSpec], env: Dict[str, str], wait_seconds: int) -> List[str]:
    if wait_seconds <= 0:
        return []
    not_ready: List[str] = []
    for e in selected:
        if e.tier == "embedded":
            continue
        port_raw = env.get(f"{e.env_prefix}_PORT", "").strip()
        if not port_raw:
            continue
        try:
            port = int(port_raw)
        except ValueError:
            continue
        if port <= 0:
            continue
        host = env.get(f"{e.env_prefix}_HOST", "127.0.0.1").strip() or "127.0.0.1"
        if not wait_for_tcp(host, port, wait_seconds):
            not_ready.append(f"{e.name} ({host}:{port})")
    return not_ready


def find_test_binary(build_dir: pathlib.Path) -> pathlib.Path:
    candidates = [
        build_dir / "quesail-top20-live-regression-tests",
        build_dir / "tests" / "quesail-top20-live-regression-tests",
        build_dir / "Release" / "quesail-top20-live-regression-tests.exe",
        build_dir / "Debug" / "quesail-top20-live-regression-tests.exe",
    ]
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    raise FileNotFoundError(
        f"Could not locate quesail-top20-live-regression-tests under {build_dir}"
    )


def find_extended_test_binary(build_dir: pathlib.Path) -> Optional[pathlib.Path]:
    candidates = [
        build_dir / "quesail-extended-live-regression-tests",
        build_dir / "tests" / "quesail-extended-live-regression-tests",
        build_dir / "Release" / "quesail-extended-live-regression-tests.exe",
        build_dir / "Debug" / "quesail-extended-live-regression-tests.exe",
    ]
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return None


def apply_extended_compose_defaults(tier: str, env: Dict[str, str]) -> None:
    if tier in ("mq", "all"):
        env.setdefault("QUESAIL_LIVE_KAFKA_HOST", "127.0.0.1")
        env.setdefault("QUESAIL_LIVE_KAFKA_PORT", "19092")
        env.setdefault("QUESAIL_LIVE_RABBITMQ_HOST", "127.0.0.1")
        env.setdefault("QUESAIL_LIVE_RABBITMQ_PORT", "15672")
        env.setdefault("QUESAIL_LIVE_RABBITMQ_USER", "quesail")
        env.setdefault("QUESAIL_LIVE_RABBITMQ_PASSWORD", "quesail_ci_only")


def build_markdown_scorecard(records: Sequence[dict], tier: str) -> str:
    status_badge = {
        "pass": "PASS",
        "skip": "SKIP",
        "fail": "FAIL",
    }
    passed = sum(1 for r in records if r.get("status") == "pass")
    skipped = sum(1 for r in records if r.get("status") == "skip")
    failed = sum(1 for r in records if r.get("status") == "fail")

    lines = [
        f"## Quesail Top-20 Live-DB Regression Scorecard (`tier={tier}`)",
        "",
        f"- Summary: **{passed} PASS** / **{skipped} SKIP** / **{failed} FAIL** (total {len(records)} recorded)",
        "",
        "| # | Engine | Tier | Status | Latency (ms) | Version | Checks | Notes |",
        "|---:|---|---|---|---:|---|---|---|",
    ]
    for r in sorted(records, key=lambda x: (int(x.get("rank", 999)), str(x.get("engine", "")))):
        checks = f"{r.get('checksPassed', 0)}/{r.get('checksTotal', 0)}"
        ver = str(r.get("serverVersion", "") or "-").replace("|", "\\|")
        detail = str(r.get("detail", "") or "-").replace("|", "\\|").replace("\n", " ")
        badge = status_badge.get(str(r.get("status", "")), str(r.get("status", "")).upper())
        lines.append(
            f"| {r.get('rank', '-')} | {r.get('engine', '-')} | {r.get('tier', '-')} "
            f"| {badge} | {r.get('elapsedMs', 0)} | {ver} | {checks} | {detail} |"
        )
    lines.append("")
    return "\n".join(lines)


def evaluate_ci_gate(
    records: Sequence[dict],
    required_keys: Sequence[str],
    ci_gate: bool,
) -> Tuple[bool, str]:
    by_key = {str(r.get("kindKey", "")): r for r in records}
    failures = [r.get("engine", r.get("kindKey", "?")) for r in records if r.get("status") == "fail"]
    missing_or_skipped = []
    if ci_gate:
        for key in required_keys:
            rec = by_key.get(key)
            if rec is None or rec.get("status") != "pass":
                state = "missing" if rec is None else rec.get("status", "unknown")
                missing_or_skipped.append(f"{key}({state})")
    if failures:
        return False, f"Engine failures detected: {', '.join(str(x) for x in failures)}"
    if ci_gate and missing_or_skipped:
        return False, f"CI gate failed (required engine not PASS): {', '.join(missing_or_skipped)}"
    return True, "ok"


def parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Run Quesail Top-20 live database regression matrix and generate scorecards."
    )
    parser.add_argument("--build-dir", type=pathlib.Path, default=REPO_ROOT / "build")
    parser.add_argument("--engines", type=str, default=None, help="Comma-separated engine names or kind keys")
    parser.add_argument(
        "--tier",
        choices=("embedded", "core", "extended", "olap", "mq", "all"),
        default="embedded",
        help="Engine tier to select when --engines is omitted",
    )
    parser.add_argument("--compose-up", action="store_true", help="Start Docker Compose profile before tests")
    parser.add_argument("--compose-down", action="store_true", help="Tear down Docker Compose profile after tests")
    parser.add_argument("--compose-file", type=pathlib.Path, default=DEFAULT_COMPOSE_FILE)
    parser.add_argument("--wait-seconds", type=int, default=60, help="TCP readiness timeout per service")
    parser.add_argument("--env-file", type=pathlib.Path, default=None, help="Optional KEY=VALUE env file")
    parser.add_argument("--report-json", type=pathlib.Path, default=None, help="Output JSON scorecard path")
    parser.add_argument("--report-md", type=pathlib.Path, default=None, help="Output Markdown scorecard path")
    parser.add_argument("--ci-gate", action="store_true", help="Fail on any failure or skipped required engine")
    parser.add_argument("--list-engines", action="store_true", help="Print Top-20 engine matrix table and exit")
    parser.add_argument("--list-extended-hooks", action="store_true", help="Print extended live verification hooks and exit")
    parser.add_argument(
        "--include-extended-live",
        action="store_true",
        help="Also run quesail-extended-live-regression-tests (GaussDB, ClickHouse/Doris ALTER, MQ, SQLite python3)",
    )
    parser.add_argument(
        "--include-existing-live-ctest",
        action="store_true",
        help="Also run existing ctest -L live-db suite after Top-20 test binary",
    )
    return parser.parse_args(argv)


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = parse_args(argv)
    if args.list_engines:
        print_engine_table()
        return 0
    if args.list_extended_hooks:
        print_extended_hooks()
        return 0

    env = dict(os.environ)
    if args.env_file is not None:
        load_env_file(args.env_file, env)

    selected = select_engines(args.tier, args.engines)
    selected_keys = [e.kind_key for e in selected]
    skipped_keys = [e.kind_key for e in ENGINES if e.kind_key not in selected_keys and e.kind_key != "sqlite"]
    if skipped_keys:
        existing_skip = env.get("QUESAIL_LIVE_SKIP_ENGINES", "").strip()
        merged = [t for t in (existing_skip.split(",") + skipped_keys) if t.strip()]
        env["QUESAIL_LIVE_SKIP_ENGINES"] = ",".join(dict.fromkeys(t.strip() for t in merged))

    report_json = args.report_json
    if report_json is None:
        report_json = args.build_dir / "top20-live-report.json"
    report_json.parent.mkdir(parents=True, exist_ok=True)
    if report_json.exists():
        report_json.unlink()
    env["QUESAIL_TOP20_REPORT_JSON"] = str(report_json)

    compose_started = False
    exit_code = 0
    try:
        if args.compose_up and args.tier != "embedded":
            apply_compose_defaults(selected, env)
            apply_extended_compose_defaults(args.tier, env)
            rc = run_compose("up", args.tier, args.compose_file, env)
            if rc != 0:
                print(f"[error] docker compose up failed with code {rc}", file=sys.stderr)
                return rc
            compose_started = True

        not_ready = wait_for_selected_services(selected, env, args.wait_seconds)
        if not_ready:
            print(f"[warn] Services not TCP-ready within {args.wait_seconds}s: {', '.join(not_ready)}", file=sys.stderr)

        binary = find_test_binary(args.build_dir)
        test_cmd = [str(binary), "matrixCoverageAndConfigContracts"]
        test_cmd.extend(e.slot for e in selected)
        print(f"[run] {' '.join(test_cmd)}", flush=True)
        proc = subprocess.run(test_cmd, env=env)
        if proc.returncode != 0:
            exit_code = proc.returncode

        if args.include_extended_live or args.tier == "mq":
            ext_binary = find_extended_test_binary(args.build_dir)
            if ext_binary is None:
                print(
                    f"[warn] quesail-extended-live-regression-tests not found under {args.build_dir}",
                    file=sys.stderr,
                )
            else:
                print(f"[run-extended] {ext_binary}", flush=True)
                ext_proc = subprocess.run([str(ext_binary)], env=env)
                if ext_proc.returncode != 0 and exit_code == 0:
                    exit_code = ext_proc.returncode

        if args.include_existing_live_ctest:
            ctest_cmd = ["ctest", "--test-dir", str(args.build_dir), "-L", "live-db", "--output-on-failure"]
            print(f"[ctest] {' '.join(ctest_cmd)}", flush=True)
            ctest_proc = subprocess.run(ctest_cmd, env=env)
            if ctest_proc.returncode != 0 and exit_code == 0:
                exit_code = ctest_proc.returncode

        records: List[dict] = []
        if report_json.is_file():
            try:
                loaded = json.loads(report_json.read_text(encoding="utf-8"))
                if isinstance(loaded, list):
                    records = loaded
            except json.JSONDecodeError as exc:
                print(f"[warn] Failed to parse report JSON: {exc}", file=sys.stderr)

        markdown = build_markdown_scorecard(records, args.tier)
        if args.report_md is not None:
            args.report_md.parent.mkdir(parents=True, exist_ok=True)
            args.report_md.write_text(markdown, encoding="utf-8")
        print("\n" + markdown)

        required_for_gate: List[str] = []
        if args.engines:
            required_for_gate = [e.kind_key for e in selected]
        elif args.tier == "embedded":
            required_for_gate = ["sqlite"]
        elif args.compose_up:
            required_for_gate = [e.kind_key for e in selected if e.tier == "embedded" and e.kind_key == "sqlite"]
            required_for_gate.extend(e.kind_key for e in selected if e.compose_service)

        gate_ok, gate_msg = evaluate_ci_gate(records, required_for_gate, args.ci_gate)
        if not gate_ok:
            print(f"[gate] {gate_msg}", file=sys.stderr)
            if exit_code == 0:
                exit_code = 1
    finally:
        if args.compose_down or (compose_started and args.compose_down):
            if args.tier != "embedded":
                run_compose("down", args.tier, args.compose_file, env)

    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())
