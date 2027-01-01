#!/usr/bin/env python3
"""Enforce Database virtual method count & switch(DatabaseKind) ratchet (ADR-0006).

Freezes quesail::Database at 33 virtual methods (32 legacy + queryTrait) and
ratchets switch statements branching on driver/kind/DatabaseKind downward.
New engine capabilities must use Driver Traits (include/quesail/driver_traits.hpp)
and declarative manifests (resources/engines/*.json).
"""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DATABASE_HEADER = ROOT / "include/quesail/database.hpp"

SWITCH_RE = re.compile(r"\bswitch\s*\([^)]*(?:driver|kind|DatabaseKind)[^)]*\)")
LONGTAIL_EQ_RE = re.compile(r"(?:==|!=)\s*(?:quesail::)?(?:DatabaseKind|K)::([A-Z][A-Za-z0-9_]*)")
TOP20_FLAGSHIP_KINDS = {
    "MySQL", "MariaDB", "PostgreSQL", "OpenGauss", "Oracle", "SQLServer",
    "Dameng", "Kingbase", "OceanBase", "OceanBaseOracle", "TiDB", "ClickHouse",
    "Doris", "StarRocks", "SQLite", "DuckDb", "Redis", "MongoDB",
    "Elasticsearch", "HighGo", "GaussDb", "Db2", "Unknown",
}
LONGTAIL_EXEMPT_NAME_FRAGMENTS = (
    "catalog_surface_spec.",
    "query_surface_spec.",
    "connection_form",
    "connection_dialog",
    "connection_type",
    "driver_manager",
    "database_icons",
    "quick_action_icons",
)

# Ratchet ceilings (only tighten downward; never raise without an ADR update).
MAX_DATABASE_VIRTUALS = 33
SWITCH_LIMITS = {
    "src/core": 81,
    "src/drivers": 12,
    "apps/desktop": 51,
}
MAX_SWITCH_TOTAL = 144


def check_longtail_lines(rel_path: str, added_lines: list[tuple[int, str]]) -> list[str]:
    norm = rel_path.replace("\\", "/")
    if not norm.startswith("apps/desktop/") or not norm.endswith((".hpp", ".cpp")):
        return []
    if any(frag in norm for frag in LONGTAIL_EXEMPT_NAME_FRAGMENTS):
        return []
    errors: list[str] = []
    for line_no, text in added_lines:
        if "longtail-ok:" in text or text.lstrip().startswith("//"):
            continue
        for m in LONGTAIL_EQ_RE.finditer(text):
            kind = m.group(1)
            if kind not in TOP20_FLAGSHIP_KINDS:
                errors.append(
                    f"{norm}:{line_no}: new long-tail engine branch 'DatabaseKind::{kind}' "
                    "(use DriverTraits, EngineRegistry, or capability specs instead; "
                    "or annotate with '// longtail-ok: <reason>')"
                )
    return errors


def check_longtail_diff(staged: bool, diff_base: str | None) -> list[str]:
    cmd = ["git", "diff", "--unified=0", "--diff-filter=ACMR"]
    if staged:
        cmd.append("--cached")
    elif diff_base:
        cmd.append(diff_base)
    else:
        cmd.append("HEAD")
    cmd.extend(["--", "apps/desktop"])
    proc = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        return []

    by_file: dict[str, list[tuple[int, str]]] = {}
    cur_file: str | None = None
    cur_line = 0
    for line in proc.stdout.splitlines():
        if line.startswith("+++ b/"):
            rel = line[6:].strip()
            cur_file = rel if rel.endswith((".hpp", ".cpp")) else None
            if cur_file:
                by_file.setdefault(cur_file, [])
        elif line.startswith("@@ ") and cur_file:
            m = re.search(r"\+(\d+)(?:,\d+)?", line)
            if m:
                cur_line = int(m.group(1))
        elif cur_file and line.startswith("+") and not line.startswith("+++"):
            by_file[cur_file].append((cur_line, line[1:]))
            cur_line += 1

    errors: list[str] = []
    for rel, lines in sorted(by_file.items()):
        errors.extend(check_longtail_lines(rel, lines))
    return errors


def count_database_virtuals() -> int:
    text = DATABASE_HEADER.read_text(encoding="utf-8")
    match = re.search(r"class Database\s*\{(.*?)\n\};", text, re.S)
    if not match:
        raise RuntimeError("Could not locate class Database body in include/quesail/database.hpp")
    return len(re.findall(r"^\s*virtual\b", match.group(1), re.M))


def count_switches(rel_dir: str) -> int:
    base = ROOT / rel_dir
    total = 0
    for path in base.rglob("*"):
        if path.suffix in (".hpp", ".cpp"):
            total += len(SWITCH_RE.findall(path.read_text(encoding="utf-8", errors="ignore")))
    return total


def main() -> int:
    parser = argparse.ArgumentParser(description="Enforce ADR-0006 switch ratchet and long-tail engine freeze.")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--staged", action="store_true", help="Check staged apps/desktop diff for new long-tail engine branches.")
    group.add_argument("--diff", nargs="?", const="HEAD", default=None, help="Check apps/desktop diff vs REF for new long-tail engine branches.")
    args = parser.parse_args()

    virtuals = count_database_virtuals()
    counts = {d: count_switches(d) for d in SWITCH_LIMITS}
    total_switches = sum(counts.values())

    errors: list[str] = []
    if virtuals > MAX_DATABASE_VIRTUALS:
        errors.append(
            f"Database virtual methods={virtuals} exceeds ceiling {MAX_DATABASE_VIRTUALS} "
            "(add an opt-in Trait in include/quesail/driver_traits.hpp instead)"
        )
    for rel_dir, limit in SWITCH_LIMITS.items():
        if counts[rel_dir] > limit:
            errors.append(
                f"{rel_dir} switch(driver/kind)={counts[rel_dir]} exceeds ceiling {limit} "
                "(use EngineRegistry or Driver Traits instead)"
            )
    if total_switches > MAX_SWITCH_TOTAL:
        errors.append(
            f"total switch(driver/kind)={total_switches} exceeds ceiling {MAX_SWITCH_TOTAL}"
        )

    if args.staged or args.diff is not None:
        errors.extend(check_longtail_diff(args.staged, args.diff))

    if errors:
        print("Engine switch & Database virtual ratchet FAILED (ADR-0006):", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        return 1

    print(
        "Engine switch ratchet passed "
        f"(Database virtuals={virtuals}/{MAX_DATABASE_VIRTUALS}, "
        f"src/core={counts['src/core']}/{SWITCH_LIMITS['src/core']}, "
        f"src/drivers={counts['src/drivers']}/{SWITCH_LIMITS['src/drivers']}, "
        f"apps/desktop={counts['apps/desktop']}/{SWITCH_LIMITS['apps/desktop']}, "
        f"total={total_switches}/{MAX_SWITCH_TOTAL})."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
