#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Opt-in differential SQL syntax oracle comparing Quesail CLI vs local test containers.

SAFETY: Never connects to user databases automatically. Only runs against an
explicitly specified local Docker/OrbStack test container (--container) using
read-only syntax validation (EXPLAIN / PREPARE), or runs in --dry-run mode.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Optional

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_CORPUS: List[Dict[str, str]] = [
    {"dialect": "postgresql", "sql": "SELECT id, name FROM (VALUES (1, 'a')) AS t(id, name) WHERE id = 1 ORDER BY id"},
    {"dialect": "postgresql", "sql": "SELECT 1 + 2 * 3 AS val"},
    {"dialect": "postgresql", "sql": "SELECT (1 = 1) AND NOT (2 < 1)"},
    {"dialect": "postgresql", "sql": "SELECT CASE WHEN 1 = 1 THEN 'ok' ELSE 'no' END"},
    {"dialect": "mysql", "sql": "SELECT 1 + 2 * 3 AS val"},
    {"dialect": "mysql", "sql": "SELECT 1 <=> 1 AS eq"},
    {"dialect": "mysql", "sql": "SELECT 10 DIV 3 AS q"},
    {"dialect": "oracle", "sql": "SELECT 1 FROM dual"},
    {"dialect": "sqlite", "sql": "SELECT 1 + 2 AS s"},
    {"dialect": "sqlserver", "sql": "SELECT TOP (1) 1 AS x"},
]


def run_quesail_check(cli_path: Path, dialect: str, sql: str) -> Dict[str, object]:
    cmd = [str(cli_path), "check", "--dialect", dialect, "--json"]
    try:
        proc = subprocess.run(cmd, input=sql, text=True, capture_output=True, timeout=10)
        return {
            "accepted": proc.returncode == 0,
            "returncode": proc.returncode,
            "stdout": proc.stdout.strip()[:400],
            "stderr": proc.stderr.strip()[:400],
        }
    except Exception as exc:
        return {"accepted": False, "returncode": -1, "error": str(exc)}


def run_container_explain(container: str, dialect: str, sql: str) -> Optional[Dict[str, object]]:
    # Read-only syntax validation inside an explicitly opt-in local test container.
    if dialect == "postgresql":
        cmd = ["docker", "exec", "-i", container, "psql", "-U", "postgres", "-v", "ON_ERROR_STOP=1", "-c", f"EXPLAIN {sql};"]
    elif dialect == "mysql":
        cmd = ["docker", "exec", "-i", container, "mysql", "-u", "root", "-e", f"EXPLAIN {sql};"]
    else:
        return None
    try:
        proc = subprocess.run(cmd, text=True, capture_output=True, timeout=10)
        return {
            "accepted": proc.returncode == 0,
            "returncode": proc.returncode,
            "stderr": proc.stderr.strip()[:400],
        }
    except Exception as exc:
        return {"accepted": False, "returncode": -1, "error": str(exc)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cli", type=Path, default=ROOT / "build-sql" / "bin" / "quesail-sql")
    parser.add_argument("--dialect", help="Filter corpus to a single dialect.")
    parser.add_argument("--container", help="Explicit local Docker/OrbStack test container name (opt-in).")
    parser.add_argument("--corpus", type=Path, help="Optional JSON file of {dialect, sql} entries.")
    parser.add_argument("--report", type=Path, help="Optional path to write JSON diff report.")
    parser.add_argument("--dry-run", action="store_true", help="Run Quesail oracle only without touching containers.")
    args = parser.parse_args()

    corpus = DEFAULT_CORPUS
    if args.corpus:
        corpus = json.loads(args.corpus.read_text(encoding="utf-8"))
    if args.dialect:
        corpus = [c for c in corpus if c["dialect"].lower() == args.dialect.lower()]

    if not args.cli.exists():
        print(f"Quesail CLI not found at {args.cli}. Build with -DQUESAIL_COMPILER_ONLY=ON first.", file=sys.stderr)
        return 2

    results: List[Dict[str, object]] = []
    mismatches = 0
    for item in corpus:
        dialect = item["dialect"]
        sql = item["sql"]
        q_res = run_quesail_check(args.cli, dialect, sql)
        db_res = None
        if not args.dry_run and args.container:
            db_res = run_container_explain(args.container, dialect, sql)
        mismatch = db_res is not None and (bool(q_res.get("accepted")) != bool(db_res.get("accepted")))
        if mismatch:
            mismatches += 1
        results.append({
            "dialect": dialect,
            "sql": sql,
            "quesail": q_res,
            "container": db_res,
            "mismatch": mismatch,
        })

    summary = {
        "mode": "dry-run" if args.dry_run or not args.container else f"container:{args.container}",
        "total": len(results),
        "mismatches": mismatches,
        "results": results,
    }
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Differential oracle ({summary['mode']}): {len(results)} cases, {mismatches} mismatches.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
