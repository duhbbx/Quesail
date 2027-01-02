#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Quesail Contributors
"""Top-10 mainstream database 6-golden-journey live regression runner & scorecard generator."""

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

JOURNEY_KEYS: Tuple[Tuple[str, str], ...] = (
    ("catalog_metadata", "J1 Catalog"),
    ("grid_query_edit", "J2 Grid Edit"),
    ("table_designer_ddl", "J3 Table DDL"),
    ("export_dump_datagen", "J4 Export/Gen"),
    ("schema_data_compare", "J5 Compare"),
    ("migration_e2e", "J6 Migration"),
    ("objects_programmable", "J7 Objects"),
    ("tx_cancel_limits", "J8 Tx/Cancel"),
    ("types_identifiers", "J9 Types"),
    ("dump_restore_ops", "J10 Ops/Prof"),
    ("rename_preflight_cross_mig", "J11 Rename/XMig"),
)


@dataclasses.dataclass(frozen=True)
class GoldenEngine:
    rank: int
    name: str
    kind_key: str
    tier: str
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

ENGINES: Tuple[GoldenEngine, ...] = (
    GoldenEngine(1, "SQLite", "sqlite", "embedded", "golden01SQLite", "QUESAIL_LIVE_SQLITE", 0),
    GoldenEngine(2, "MySQL", "mysql", "core", "golden02MySQL", "QUESAIL_LIVE_MYSQL", 3306, "mysql", 33106, "root", "quesail", "quesail_ci_only"),
    GoldenEngine(3, "PostgreSQL", "postgres", "core", "golden03PostgreSQL", "QUESAIL_LIVE_PG", 5432, "postgres", 54432, "postgres", "postgres", "quesail_ci_only"),
    GoldenEngine(4, "Oracle", "oracle", "enterprise", "golden04Oracle", "QUESAIL_LIVE_ORACLE", 1521, "oracle-free", 15211, "quesail", "FREEPDB1", "Quesail_CI_Only_1!"),
    GoldenEngine(5, "SQLServer", "sqlserver", "enterprise", "golden05SQLServer", "QUESAIL_LIVE_SQLSERVER", 1433, "sqlserver", 14433, "sa", "master", "Quesail_CI_Only_1!"),
    GoldenEngine(6, "Dameng", "dameng", "domestic", "golden06Dameng", "QUESAIL_LIVE_DAMENG", 5236, "", 0, "SYSDBA", ""),
    GoldenEngine(7, "OpenGauss", "opengauss", "enterprise", "golden07OpenGauss", "QUESAIL_LIVE_OPENGAUSS", 5432, "opengauss", 55432, "gaussdb", "test", "Quesail_CI_Only_1!"),
    GoldenEngine(8, "Kingbase", "kingbase", "domestic", "golden08Kingbase", "QUESAIL_LIVE_KINGBASE", 54321, "", 0, "system", "test"),
    GoldenEngine(9, "OceanBase", "oceanbase", "enterprise", "golden09OceanBase", "QUESAIL_LIVE_OB", 2881, "oceanbase", 28811, "root@test", "test", ""),
    GoldenEngine(10, "ClickHouse", "clickhouse", "core", "golden10ClickHouse", "QUESAIL_LIVE_CLICKHOUSE", 8123, "clickhouse", 18123, "default", "default", "quesail_ci_only"),
    GoldenEngine(11, "Doris", "doris", "olap", "golden11Doris", "QUESAIL_LIVE_DORIS", 9030, "doris", 39030, "root", ""),
    GoldenEngine(12, "Redis", "redis", "core", "golden12Redis", "QUESAIL_LIVE_REDIS", 6379, "redis", 16379, "", "", "quesail_ci_only"),
)


def print_engine_table() -> None:
    headers = ("#", "Engine", "KindKey", "Tier", "EnvPrefix", "DefaultPort", "ComposeService", "ComposePort")
    rows = [
        (
            str(e.rank),
            e.name,
            e.kind_key,
            e.tier,
            e.env_prefix,
            str(e.default_port) if e.default_port else "-",
            e.compose_service or "-",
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


def render_env_template() -> str:
    lines = [
        "# Quesail Top-10 Golden Journeys Live Regression env template",
        "# Copy to a local untracked file and pass via --env-file <path>.",
        "# Never commit real credentials.",
        "",
    ]
    for e in ENGINES:
        if e.tier == "embedded":
            continue
        lines.append(f"# {e.name} (tier={e.tier})")
        lines.append(f"# {e.env_prefix}_HOST=127.0.0.1")
        lines.append(f"# {e.env_prefix}_PORT={e.compose_port or e.default_port}")
        if e.default_user:
            lines.append(f"# {e.env_prefix}_USER={e.default_user}")
        lines.append(f"# {e.env_prefix}_PASSWORD=")
        if e.default_db:
            lines.append(f"# {e.env_prefix}_DB={e.default_db}")
        if e.kind_key == "opengauss":
            lines.append("# QUESAIL_LIVE_OPENGAUSS_ORACLE_DB=test_ora")
        if e.kind_key in ("oracle", "dameng", "kingbase", "opengauss"):
            lines.append(f"# {e.env_prefix}_JAR=/path/to/jdbc-driver.jar")
        lines.append("")
    return "\n".join(lines)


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


def select_engines(tier: str, engine_csv: Optional[str]) -> List[GoldenEngine]:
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
    if tier == "enterprise":
        return [e for e in ENGINES if e.kind_key in ("sqlite", "sqlserver", "opengauss")]
    if tier == "oracle":
        return [e for e in ENGINES if e.kind_key in ("sqlite", "oracle")]
    if tier == "olap":
        return [e for e in ENGINES if e.kind_key in ("sqlite", "doris")]
    if tier == "domestic":
        return [e for e in ENGINES if e.kind_key in ("sqlite", "dameng", "kingbase", "opengauss")]
    return list(ENGINES)


def apply_compose_defaults(selected: Sequence[GoldenEngine], env: Dict[str, str]) -> None:
    for e in selected:
        if not e.compose_service or e.compose_port <= 0:
            continue
        env.setdefault(f"{e.env_prefix}_HOST", "127.0.0.1")
        if e.kind_key == "clickhouse":
            env.setdefault("QUESAIL_LIVE_CLICKHOUSE_HTTP_PORT", str(e.compose_port))
        else:
            env.setdefault(f"{e.env_prefix}_PORT", str(e.compose_port))
        if e.default_user:
            env.setdefault(f"{e.env_prefix}_USER", e.default_user)
        if e.default_db:
            env.setdefault(f"{e.env_prefix}_DB", e.default_db)
        if e.default_password:
            env.setdefault(f"{e.env_prefix}_PASSWORD", e.default_password)


def apply_test_runtime_env(selected: Sequence[GoldenEngine], env: Dict[str, str]) -> Dict[str, str]:
    test_env = dict(env)
    for e in selected:
        if e.kind_key == "clickhouse" and "QUESAIL_LIVE_CLICKHOUSE_PORT" not in test_env:
            http_port = test_env.get("QUESAIL_LIVE_CLICKHOUSE_HTTP_PORT", str(e.compose_port))
            if http_port:
                test_env["QUESAIL_LIVE_CLICKHOUSE_PORT"] = http_port
        if e.kind_key == "oracle":
            comp_dir = pathlib.Path.home() / "Library" / "Application Support" / "Quesail" / "Quesail" / "components" / "oracle"
            if comp_dir.is_dir() and not test_env.get("QUESAIL_LIVE_ORACLE_JAR"):
                jars = sorted(comp_dir.glob("ojdbc11*.jar"))
                if jars:
                    test_env["QUESAIL_LIVE_ORACLE_JAR"] = str(jars[-1])
            ic_dir = pathlib.Path.home() / "Library" / "Application Support" / "Harbor" / "instantclient"
            if (ic_dir / "libclntsh.dylib").exists() and not test_env.get("DYLD_LIBRARY_PATH"):
                test_env["DYLD_LIBRARY_PATH"] = str(ic_dir)
            if (ic_dir / "ojdbc11.jar").exists() and not test_env.get("QUESAIL_LIVE_ORACLE_JAR"):
                test_env["QUESAIL_LIVE_ORACLE_JAR"] = str(ic_dir / "ojdbc11.jar")
    return test_env


def run_compose(
    action: str,
    tier: str,
    selected: Sequence[GoldenEngine],
    engine_csv: Optional[str],
    compose_file: pathlib.Path,
    env: Dict[str, str],
) -> int:
    services = [e.compose_service for e in selected if e.compose_service]
    if not services:
        return 0

    if engine_csv:
        profiles = ["--profile", "all"]
    elif tier == "all":
        profiles = ["--profile", "all"]
    elif tier in ("core", "enterprise", "oracle", "olap"):
        profiles = ["--profile", tier]
    else:
        return 0

    cmd = ["docker", "compose", "-f", str(compose_file), *profiles]
    if action == "up":
        cmd += ["up", "-d", "--wait"]
        if engine_csv:
            cmd += services
    elif action == "down":
        cmd += ["down", "-v", "--remove-orphans"]
    else:
        raise ValueError(f"Unsupported compose action: {action}")

    print(f"[compose] {' '.join(cmd)}", flush=True)
    proc = subprocess.run(cmd, env=env)
    return proc.returncode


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


def wait_for_selected_services(selected: Sequence[GoldenEngine], env: Dict[str, str], wait_seconds: int) -> List[str]:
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
        build_dir / "quesail-top10-golden-live-tests",
        build_dir / "tests" / "quesail-top10-golden-live-tests",
        build_dir / "Release" / "quesail-top10-golden-live-tests.exe",
        build_dir / "Debug" / "quesail-top10-golden-live-tests.exe",
    ]
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    raise FileNotFoundError(f"Could not locate quesail-top10-golden-live-tests under {build_dir}")


def build_scorecard_markdown(records: Sequence[dict], tier: str) -> str:
    badge = {
        "pass": "PASS",
        "fail": "FAIL",
        "skip": "SKIP",
        "na": "N/A",
    }
    passed = sum(1 for r in records if r.get("status") == "pass")
    skipped = sum(1 for r in records if r.get("status") == "skip")
    failed = sum(1 for r in records if r.get("status") == "fail")

    header_cols = ["# ", "Engine", "Tier", "Status"] + [label for _, label in JOURNEY_KEYS] + ["Latency (ms)", "Version", "Notes"]
    align_cols = ["---:", "---", "---", "---"] + [":---:" for _ in JOURNEY_KEYS] + ["---:", "---", "---"]

    lines = [
        f"## Quesail Top-10 Golden Journeys Scorecard (`tier={tier}`)",
        "",
        f"- Summary: **{passed} PASS** / **{skipped} SKIP** / **{failed} FAIL** (total {len(records)} recorded)",
        "",
        "| " + " | ".join(header_cols) + " |",
        "|" + "|".join(align_cols) + "|",
    ]
    for r in sorted(records, key=lambda x: (int(x.get("rank", 999)), str(x.get("engine", "")))):
        jmap = {str(j.get("key", "")): j for j in (r.get("journeys") or [])}
        jcells = []
        for jkey, _ in JOURNEY_KEYS:
            jr = jmap.get(jkey)
            st = str(jr.get("status", "-")) if jr else "-"
            jcells.append(badge.get(st, st.upper()))
        ver = str(r.get("serverVersion", "") or "-").replace("|", "\\|")
        detail = str(r.get("detail", "") or "-").replace("|", "\\|").replace("\n", " ")
        st_all = str(r.get("status", ""))
        row = [
            str(r.get("rank", "-")),
            str(r.get("engine", "-")),
            str(r.get("tier", "-")),
            badge.get(st_all, st_all.upper()),
            *jcells,
            str(r.get("elapsedMs", 0)),
            ver,
            detail,
        ]
        lines.append("| " + " | ".join(row) + " |")
    lines.append("")
    return "\n".join(lines)


def evaluate_ci_gate(records: Sequence[dict], required_keys: Sequence[str], ci_gate: bool) -> Tuple[bool, str]:
    by_key = {str(r.get("kindKey", "")): r for r in records}
    failures = [str(r.get("engine", r.get("kindKey", "?"))) for r in records if r.get("status") == "fail"]
    if failures:
        return False, f"Golden journey failures detected: {', '.join(failures)}"
    if ci_gate:
        missing_or_skipped = []
        for key in required_keys:
            rec = by_key.get(key)
            if rec is None or rec.get("status") != "pass":
                state = "missing" if rec is None else str(rec.get("status", "unknown"))
                missing_or_skipped.append(f"{key}({state})")
        if missing_or_skipped:
            return False, f"CI gate failed (required engine not PASS): {', '.join(missing_or_skipped)}"
    return True, "ok"


def parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Run Quesail Top-10 mainstream database 6-golden-journey live tests."
    )
    parser.add_argument("--build-dir", type=pathlib.Path, default=REPO_ROOT / "build")
    parser.add_argument("--engines", type=str, default=None, help="Comma-separated engine names or kind keys")
    parser.add_argument(
        "--tier",
        choices=("embedded", "core", "enterprise", "domestic", "all"),
        default="embedded",
        help="Engine tier when --engines is omitted",
    )
    parser.add_argument("--compose-up", action="store_true", help="Start Docker Compose services before tests")
    parser.add_argument("--compose-down", action="store_true", help="Tear down Docker Compose services after tests")
    parser.add_argument("--compose-file", type=pathlib.Path, default=DEFAULT_COMPOSE_FILE)
    parser.add_argument("--wait-seconds", type=int, default=60, help="TCP readiness timeout per service")
    parser.add_argument("--env-file", type=pathlib.Path, default=None, help="Optional KEY=VALUE env file")
    parser.add_argument("--report-json", type=pathlib.Path, default=None, help="Output JSON report path")
    parser.add_argument("--report-md", type=pathlib.Path, default=None, help="Output Markdown scorecard path")
    parser.add_argument("--ci-gate", action="store_true", help="Fail if any selected engine is not PASS")
    parser.add_argument("--list-engines", action="store_true", help="Print engine matrix and exit")
    parser.add_argument("--print-env-template", action="store_true", help="Print .env template and exit")
    return parser.parse_args(argv)


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = parse_args(argv)
    if args.list_engines:
        print_engine_table()
        return 0
    if args.print_env_template:
        print(render_env_template())
        return 0

    env = dict(os.environ)
    if args.env_file is not None:
        load_env_file(args.env_file, env)

    selected = select_engines(args.tier, args.engines)
    selected_keys = [e.kind_key for e in selected]
    skipped_keys = [e.kind_key for e in ENGINES if e.kind_key not in selected_keys and e.kind_key != "sqlite"]
    if skipped_keys:
        existing = env.get("QUESAIL_LIVE_SKIP_ENGINES", "").strip()
        merged = [t for t in (existing.split(",") + skipped_keys) if t.strip()]
        env["QUESAIL_LIVE_SKIP_ENGINES"] = ",".join(dict.fromkeys(t.strip() for t in merged))

    report_json = args.report_json or (args.build_dir / "top10-golden-report.json")
    report_json.parent.mkdir(parents=True, exist_ok=True)
    if report_json.exists():
        report_json.unlink()
    env["QUESAIL_TOP10_GOLDEN_REPORT_JSON"] = str(report_json)

    compose_started = False
    exit_code = 0
    try:
        if args.compose_up and (args.tier != "embedded" or args.engines):
            apply_compose_defaults(selected, env)
            rc = run_compose("up", args.tier, selected, args.engines, args.compose_file, env)
            if rc != 0:
                print(f"[error] docker compose up failed with code {rc}", file=sys.stderr)
                return rc
            compose_started = True

        test_env = apply_test_runtime_env(selected, env)
        not_ready = wait_for_selected_services(selected, test_env, args.wait_seconds)
        if not_ready:
            print(f"[warn] services not reachable before timeout: {', '.join(not_ready)}", file=sys.stderr)

        binary = find_test_binary(args.build_dir)
        cmd = [str(binary)]
        print(f"[run] {' '.join(cmd)}", flush=True)
        proc = subprocess.run(cmd, env=test_env)
        exit_code = proc.returncode

        records: List[dict] = []
        if report_json.is_file():
            data = json.loads(report_json.read_text(encoding="utf-8"))
            records = list(data.get("engines") or [])

        scorecard = build_scorecard_markdown(records, args.tier if not args.engines else f"engines={args.engines}")
        print("\n" + scorecard, flush=True)
        if args.report_md is not None:
            args.report_md.parent.mkdir(parents=True, exist_ok=True)
            args.report_md.write_text(scorecard, encoding="utf-8")

        ok, reason = evaluate_ci_gate(records, selected_keys, args.ci_gate)
        if not ok:
            print(f"[gate] {reason}", file=sys.stderr)
            return exit_code if exit_code != 0 else 1
        return exit_code
    finally:
        if args.compose_down and (compose_started or args.tier != "embedded" or args.engines):
            run_compose("down", args.tier, selected, args.engines, args.compose_file, env)


if __name__ == "__main__":
    raise SystemExit(main())
