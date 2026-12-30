#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Quesail Contributors
"""Opt-in cross-dialect SQL differential oracle runner.

Safety invariant: NEVER auto-connects to any user database. Callers must pass
either ``--dry-run`` (offline synthesized suite inspection) or explicit
``--source-engine`` / ``--source-dsn`` and ``--target-engine`` / ``--target-dsn``.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Tuple

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BIN = ROOT / "build-sql" / "src" / "sql" / "optimizer" / "quesail-sql-v16-stage1-convergence"


def normalize_rows(raw_lines: List[str]) -> List[Tuple[str, ...]]:
    rows = []
    for line in raw_lines:
        stripped = line.strip()
        if not stripped:
            continue
        rows.append(tuple(part.strip() for part in stripped.split("|")))
    return sorted(rows)


def run_engine_sql(engine: str, dsn: str, sql: str) -> List[str]:
    if engine == "sqlite":
        cmd = ["sqlite3", "-batch", "-noheader", dsn, sql]
    elif engine == "postgres":
        cmd = ["psql", dsn, "-t", "-A", "-F", "|", "-v", "ON_ERROR_STOP=1", "-c", sql]
    elif engine in ("mysql", "doris"):
        # Expects host:port or mysql CLI compatible DSN flags in dsn string.
        cmd = ["mysql", "--batch", "--skip-column-names", "-e", sql]
        if dsn:
            cmd.extend(dsn.split())
    else:
        raise ValueError(f"Unsupported engine: {engine}")
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"{engine} failed ({proc.returncode}): {proc.stderr.strip()}")
    return proc.stdout.splitlines()


def load_offline_suite(oracle_bin: Path) -> List[Dict[str, object]]:
    if not oracle_bin.is_file():
        raise FileNotFoundError(
            f"Oracle suite generator not built at {oracle_bin}. "
            "Run: cmake --build build-sql --target quesail-sql-v16-stage1-convergence"
        )
    proc = subprocess.run(
        [str(oracle_bin), "--emit-oracle-json"],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"Oracle generator failed ({proc.returncode}): {proc.stderr.strip()}")
    return json.loads(proc.stdout)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dry-run", action="store_true", help="Emit & validate offline oracle suite without connecting to databases")
    parser.add_argument("--oracle-bin", type=Path, default=DEFAULT_BIN)
    parser.add_argument("--source-engine", choices=["postgres", "mysql", "doris", "sqlite"])
    parser.add_argument("--source-dsn", default="")
    parser.add_argument("--target-engine", choices=["postgres", "mysql", "doris", "sqlite"])
    parser.add_argument("--target-dsn", default="")
    parser.add_argument("--case-filter", default="", help="Only execute suites whose pair name contains this substring")
    args = parser.parse_args()

    suites = load_offline_suite(args.oracle_bin)
    if args.case_filter:
        suites = [s for s in suites if args.case_filter.lower() in str(s.get("pair", "")).lower()]

    if args.dry_run:
        summary = {
            "mode": "dry-run",
            "suiteCount": len(suites),
            "pairs": [
                {
                    "pair": s.get("pair"),
                    "hazards": len(s.get("hazards", [])),
                    "seedInserts": len(s.get("seedInserts", [])),
                }
                for s in suites
            ],
        }
        print(json.dumps(summary, indent=2))
        return 0 if suites else 1

    if not args.source_engine or not args.target_engine:
        print("Error: live mode requires --source-engine and --target-engine (or pass --dry-run).", file=sys.stderr)
        return 2

    mismatches = 0
    for suite in suites:
        pair = str(suite.get("pair", "unknown"))
        src_ddl = "\n".join(suite.get("sourceDdl", []))
        tgt_ddl = "\n".join(suite.get("targetDdl", []))
        inserts = "\n".join(suite.get("seedInserts", []))
        src_sql = str(suite.get("sourceSql", ""))
        tgt_sql = str(suite.get("targetSql", ""))

        run_engine_sql(args.source_engine, args.source_dsn, f"{src_ddl}\n{inserts}")
        run_engine_sql(args.target_engine, args.target_dsn, f"{tgt_ddl}\n{inserts}")
        src_rows = normalize_rows(run_engine_sql(args.source_engine, args.source_dsn, src_sql))
        tgt_rows = normalize_rows(run_engine_sql(args.target_engine, args.target_dsn, tgt_sql))
        if src_rows != tgt_rows:
            mismatches += 1
            print(f"[MISMATCH] {pair}: source={src_rows} target={tgt_rows}", file=sys.stderr)
        else:
            print(f"[OK] {pair}: {len(src_rows)} normalized row(s) matched")

    return 1 if mismatches else 0


if __name__ == "__main__":
    raise SystemExit(main())
