#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Ratchet gate bounding raw Dialect:: / isXxxDialect() branches in core SQL files."""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from typing import Dict, List

ROOT = Path(__file__).resolve().parent.parent
BASELINE_PATH = ROOT / "scripts" / "sql-dialect-boundary-baseline.json"

DIALECT_NAME_RE = re.compile(
    r"^(?:mysql|postgres|postgresql|oracle|sqlserver|sqlite|firebird|dameng|"
    r"db2[iz]?|tidb|clickhouse|duckdb|cockroach|mariadb|vitess|spark|polardb|"
    r"yugabyte|opengauss|teradata|vertica|snowflake|spanner|trino|athena|druid|"
    r"pinot|yellowbrick|cql|iotdb|sap|fabric|oceanbase|doris|starrocks|timescale|"
    r"hive|presto|bigquery|redshift|informix|sybase|monetdb|exasol|greenplum|"
    r"hologres|singlestore|cratedb|ydb|gbase|xugu|golden|manticore|transwarp|"
    r"doltgres|ivorysql|sundb|oscar|vastbase|highgo|flink|babelfish|alloydb|"
    r"netezza|voltdb|timesten|synapse|aurora|couchbase|firebolt|cubrid|ksqldb|"
    r"drill|ignite|mimer|h2|hsqldb|derby|questdb|taos|tdengine|risingwave|"
    r"databend|greptime|influx|prometheus|victoria|kdb|pinot|starrocks|doris|"
    r"impala|kylin|phoenix|calcite|ansi|generic|mongo|redis|elastic|opensearch|"
    r"cassandra|scylla|neo4j|surreal|turso|libsql|d1|neon|planetscale)"
    r"(?:_.*)?\.cpp$",
    re.IGNORECASE,
)

EXCLUDED_EXACT = {
    "src/sql/compiler/parser/operator_catalog.cpp",
    "src/sql/compiler/lexer/lexical_rules.cpp",
    "src/sql/compiler/parser/function_signatures.cpp",
    "src/sql/optimizer/dialect_policy.cpp",
}

COMMENT_RE = re.compile(r"//[^\n]*|/\*.*?\*/", re.DOTALL)
STRING_RE = re.compile(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'')
DIALECT_REF_RE = re.compile(
    r"\bDialect::[A-Za-z0-9_]+\b|\bis[A-Z][A-Za-z0-9]*(?:Dialect|Engine|Family|Profile)\s*\("
)
EXTENSION_REF_RE = re.compile(
    r"\bSqlExtension::[A-Za-z0-9_]+\b|\bisDorisGrammar\s*\("
)


def strip_comments_and_strings(text: str) -> str:
    # Replace comments first, preserving newlines isn't necessary for counting.
    def _mask(match: re.Match[str]) -> str:
        s = match.group(0)
        if s.startswith("//") or s.startswith("/*"):
            return " "
        return '""'

    # Combine comment and string matching left-to-right so // inside strings is preserved.
    combined = re.compile(r"//[^\n]*|/\*.*?\*/|\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*'", re.DOTALL)
    return combined.sub(_mask, text)


def collect_target_files() -> List[Path]:
    files: List[Path] = []
    for rel in ("src/sql/lexer.cpp", "src/sql/script.cpp"):
        p = ROOT / rel
        if p.exists():
            files.append(p)
    for folder, recursive in ((ROOT / "src/sql/compiler", True), (ROOT / "src/sql/optimizer", False)):
        if not folder.exists():
            continue
        it = folder.rglob("*.cpp") if recursive else folder.glob("*.cpp")
        for p in sorted(it):
            rel = p.relative_to(ROOT).as_posix()
            if rel.startswith("src/sql/compiler/frontends/"):
                continue
            if rel in EXCLUDED_EXACT:
                continue
            if p.name.startswith("dialect_"):
                continue
            if DIALECT_NAME_RE.match(p.name):
                continue
            files.append(p)
    return sorted(set(files))


def scan_counts(pattern: re.Pattern[str] = DIALECT_REF_RE) -> Dict[str, int]:
    counts: Dict[str, int] = {}
    for path in collect_target_files():
        rel = path.relative_to(ROOT).as_posix()
        text = path.read_text(encoding="utf-8", errors="ignore")
        cleaned = strip_comments_and_strings(text)
        n = len(pattern.findall(cleaned))
        if n > 0:
            counts[rel] = n
    return dict(sorted(counts.items()))


def load_baseline() -> tuple[Dict[str, int], Dict[str, int]]:
    if not BASELINE_PATH.exists():
        return {}, {}
    data = json.loads(BASELINE_PATH.read_text(encoding="utf-8"))
    raw_d = data.get("max_dialect_refs", {})
    raw_e = data.get("max_extension_refs", {})
    return (
        {str(k): int(v) for k, v in raw_d.items()},
        {str(k): int(v) for k, v in raw_e.items()},
    )


def save_baseline(dialect_counts: Dict[str, int], ext_counts: Dict[str, int]) -> None:
    payload = {
        "description": (
            "Ratchet baseline for raw Dialect::/isXxxDialect/Engine/Family/Profile() and "
            "SqlExtension::/isDorisGrammar() references in core non-registry SQL files. "
            "Counts must only decrease; new non-registry files must use DialectSpec / "
            "DialectCapabilityTraits / DialectManifest / FunctionSignatureTable."
        ),
        "max_dialect_refs": dict(sorted(dialect_counts.items())),
        "max_extension_refs": dict(sorted(ext_counts.items())),
    }
    BASELINE_PATH.write_text(json.dumps(payload, indent=2, sort_keys=False) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--update-baseline", action="store_true", help="Write current counts as baseline.")
    parser.add_argument("--ratchet", action="store_true", help="Tighten baseline for shrunk/removed entries.")
    args = parser.parse_args()

    cur_dialect = scan_counts(DIALECT_REF_RE)
    cur_ext = scan_counts(EXTENSION_REF_RE)

    if args.update_baseline:
        save_baseline(cur_dialect, cur_ext)
        print(
            f"Updated {BASELINE_PATH.relative_to(ROOT)}: "
            f"dialect={sum(cur_dialect.values())} ({len(cur_dialect)} files), "
            f"extension={sum(cur_ext.values())} ({len(cur_ext)} files)."
        )
        return 0

    base_dialect, base_ext = load_baseline()
    if not BASELINE_PATH.exists():
        print(f"ERROR: Missing baseline file {BASELINE_PATH.relative_to(ROOT)}", file=sys.stderr)
        return 1

    def tighten(cur: Dict[str, int], base: Dict[str, int]) -> tuple[Dict[str, int], int]:
        out: Dict[str, int] = {}
        reduced = 0
        for rel, limit in base.items():
            val = cur.get(rel, 0)
            if val == 0:
                reduced += limit
            elif val < limit:
                out[rel] = val
                reduced += limit - val
            else:
                out[rel] = limit
        return out, reduced

    if args.ratchet:
        tight_d, red_d = tighten(cur_dialect, base_dialect)
        tight_e, red_e = tighten(cur_ext, base_ext)
        save_baseline(tight_d, tight_e)
        print(
            f"Ratcheted {BASELINE_PATH.relative_to(ROOT)}: "
            f"dialect reduced by {red_d} ({sum(tight_d.values())} total), "
            f"extension reduced by {red_e} ({sum(tight_e.values())} total)."
        )
        return 0

    def check_bucket(label: str, cur: Dict[str, int], base: Dict[str, int]) -> List[str]:
        bad: List[str] = []
        for rel, val in cur.items():
            limit = base.get(rel, 0)
            if val > limit:
                if limit == 0:
                    bad.append(f"  NEW VIOLATION {rel}: {val} {label} refs (limit 0 for new core files)")
                else:
                    bad.append(f"  REGRESSION    {rel}: {val} {label} refs > baseline {limit}")
        return bad

    violations = check_bucket("Dialect::/isXxx()", cur_dialect, base_dialect)
    violations.extend(check_bucket("SqlExtension::/isDorisGrammar()", cur_ext, base_ext))

    if violations:
        print("SQL dialect boundary ratchet FAILED:", file=sys.stderr)
        for v in violations:
            print(v, file=sys.stderr)
        print(
            f"Total core dialect refs: {sum(cur_dialect.values())} (baseline {sum(base_dialect.values())}); "
            f"extension refs: {sum(cur_ext.values())} (baseline {sum(base_ext.values())}). "
            "Route dialect checks through DialectSpec/DialectCapabilityTraits/DialectManifest.",
            file=sys.stderr,
        )
        return 1

    print(
        f"SQL dialect boundary OK: {sum(cur_dialect.values())} dialect refs across {len(cur_dialect)} files "
        f"(baseline {sum(base_dialect.values())}); "
        f"{sum(cur_ext.values())} extension refs across {len(cur_ext)} files "
        f"(baseline {sum(base_ext.values())})."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
