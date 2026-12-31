#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Quesail Contributors
"""Static guard for SQL dialect compatibility and folded-driver misuse.

Checks src/core and src/drivers for:
1. gauss-correlated-unnest: FROM pg_catalog.unnest(...) or CROSS JOIN unnest(c.reloptions)
   outside an explicit non-Gauss branch.
2. gauss-oracle-empty-coalesce: ',' || COALESCE(array_to_string(...), '') which evaluates
   to NULL under openGauss Oracle compatibility mode (dbcompatibility='A').
3. unguarded-relispartition: SQL literals referencing relispartition without a nearby
   PG >= 10 version/capability guard (legacy PG 10+-only files are ratcheted).
4. folded-driver-misuse: checks on a folded `p.driver` / `profile.driver` / `kind` after
   `viewSqlKind(...)` or `routineSqlKind(...)` testing a dialect or predicate that folding
   can collapse away.
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

SCAN_DIRS = ("src/core", "src/drivers")
SCAN_EXTS = (".cpp", ".hpp")

CORRELATED_UNNEST_RE = re.compile(
    r"FROM\s+pg_catalog\.unnest\(\s*[A-Za-z_]\w*\.[A-Za-z_]\w*\s*\)|"
    r"CROSS\s+JOIN\s+unnest\(\s*c\.reloptions",
    re.IGNORECASE,
)
ORACLE_EMPTY_COALESCE_RE = re.compile(
    r"',\s*'\s*\|\|\s*COALESCE\(\s*(?:pg_catalog\.)?array_to_string\([^)]*\)\s*,\s*''\s*\)",
    re.IGNORECASE,
)
RELISPARTITION_SQL_RE = re.compile(r'"[^"]*\brelispartition\b[^"]*"')
RELISPARTITION_GUARD_RE = re.compile(
    r"(majorVersion\s*\(\s*\)\s*>=\s*10|partitionCatalog|to_jsonb|"
    r"wantPartitionFlag|includeRelIsPartition|sql-compat-ok:)"
)

# Pre-existing PG 10+-only files (ratchet: no new files may be added here).
RELISPARTITION_LEGACY_ALLOWLIST = {
    "src/core/database_clone_metadata.cpp",
    "src/core/navigation_display.cpp",
    "src/core/partition_metadata.cpp",
    "src/core/table_actions.cpp",
}

FOLD_ASSIGN_RE = re.compile(
    r"\b(?P<var>\w+)\.driver\s*=\s*(?P<fn>viewSqlKind|routineSqlKind)\s*\("
)
ALIAS_ASSIGN_RE = re.compile(
    r"\bconst\s+auto\s+(?P<alias>\w+)\s*=\s*(?P<var>\w+)\.driver\s*;"
)

FOLDED_VIEW_TOKENS = (
    "CustomPostgres",
    "Doltgres",
    "HighGo",
    "Vastbase",
    "MogDb",
    "SelectDb",
    "GBase8a",
)
FOLDED_ROUTINE_TOKENS = (
    "TimescaleDb",
    "YugabyteDb",
    "CockroachDb",
    "Doltgres",
    "CustomPostgres",
    "HighGo",
    "Kingbase",
    "UxDb",
    "OpenGauss",
    "GaussDb",
    "Vastbase",
    "GBase8c",
    "MogDb",
    "IvorySql",
    "CustomMySql",
    "GoldenDb",
    "GBase8a",
    "Dameng",
    "YashanDb",
)
FOLD_SENSITIVE_PREDS = (
    "usesGaussCatalog",
    "usesGaussJdbc",
    "usesGaussWireCatalog",
    "hasGaussDatabaseNode",
    "usesRenamedPostgresCatalog",
    "usesPostgresDatabaseCatalogJdbc",
    "usesPostgresJdbcBindings",
    "usesPostgresCoordinator",
    "isDistributedPostgres",
    "usesGaussRoutines",
    "usesSchemaOnlyJdbc",
)
NON_FOLDED_KIND_RE = re.compile(
    r'(\bkind\s*==\s*"(?:materializedView|table|sequence|package|packageBody|trigger)"|'
    r'\bisPackageObject\s*\(|\bmaterializedViewSettingKey\s*\()'
)
# Only treat checks that are genuinely unsafe (dead or wrong-catalog) after folding,
# excluding harmless redundant guards paired with the canonical base predicate
# (e.g. `usesNativePostgres(x) || usesPostgresJdbcBindings(x)`).
REDUNDANT_WITH_BASE_RE = re.compile(
    r"usesOracleSql\([^)]*\)\s*\|\|\s*usesSchemaOnlyJdbc|"
    r"usesNativePostgres\([^)]*\)\s*\|\|\s*(?:usesGaussJdbc|usesPostgresJdbcBindings)|"
    r"!usesTypedPgwireValues\([^)]*\).*!usesGaussJdbc"
)
CHECK_TOKEN_RE = re.compile(
    r"\b("
    + "|".join(sorted(set(FOLDED_VIEW_TOKENS) | set(FOLDED_ROUTINE_TOKENS) | set(FOLD_SENSITIVE_PREDS)))
    + r")\b"
)


def is_in_else_of_gauss_guard(lines: list[str], idx: int) -> bool:
    """Return True if line idx (0-based) sits inside the else branch of usesGaussCatalog(...)."""
    brace_depth = 0
    for back in range(idx - 1, max(-1, idx - 35), -1):
        line = lines[back]
        brace_depth += line.count("}") - line.count("{")
        if brace_depth <= 0 and re.search(r"\belse\b", line):
            # Look just above for usesGaussCatalog
            for gback in range(back, max(-1, back - 25), -1):
                if "usesGaussCatalog(" in lines[gback]:
                    return True
    return False


def scan_text(rel_path: str, text: str) -> list[str]:
    issues: list[str] = []
    lines = text.splitlines()

    # Rules 1, 2, 3
    for i, line in enumerate(lines):
        if "sql-compat-ok:" in line:
            continue
        stripped = line.lstrip()
        if stripped.startswith("//"):
            continue
        if CORRELATED_UNNEST_RE.search(line) and not is_in_else_of_gauss_guard(lines, i):
            prev_window = "\n".join(lines[max(0, i - 4) : i])
            if "CROSS JOIN LATERAL" not in prev_window:
                issues.append(
                    f"  - [{rel_path}:{i + 1}] gauss-correlated-unnest: {stripped[:140]}"
                )
        if ORACLE_EMPTY_COALESCE_RE.search(line):
            issues.append(
                f"  - [{rel_path}:{i + 1}] gauss-oracle-empty-coalesce: {stripped[:140]}"
            )
        if rel_path not in RELISPARTITION_LEGACY_ALLOWLIST and RELISPARTITION_SQL_RE.search(line):
            lo = max(0, i - 30)
            hi = min(len(lines), i + 4)
            window = "\n".join(lines[lo:hi])
            if not RELISPARTITION_GUARD_RE.search(window):
                issues.append(
                    f"  - [{rel_path}:{i + 1}] unguarded-relispartition: {stripped[:140]}"
                )

    # Rule 4: folded-driver-misuse
    active_var: str | None = None
    active_aliases: set[str] = set()
    active_tokens: set[str] = set()
    block_is_non_folded_kind = False
    non_folded_depth = 0
    block_is_view_only = False
    view_only_depth = 0
    brace_depth = 0
    for i, line in enumerate(lines):
        stripped = line.lstrip()
        if stripped.startswith("//"):
            continue
        # Reset at top-level closing brace
        if line.startswith("}") and not line.startswith("} "):
            active_var = None
            active_aliases = set()
            active_tokens = set()
            block_is_non_folded_kind = False
            block_is_view_only = False
            brace_depth = 0
            continue

        fold_match = FOLD_ASSIGN_RE.search(line)
        if fold_match:
            active_var = fold_match.group("var")
            active_aliases = set()
            active_tokens = set(FOLD_SENSITIVE_PREDS)
            if "viewSqlKind" in line:
                active_tokens.update(FOLDED_VIEW_TOKENS)
            if "routineSqlKind" in line:
                active_tokens.update(FOLDED_ROUTINE_TOKENS)
            continue

        if not active_var:
            continue

        opens = line.count("{")
        closes = line.count("}")
        prev_line = lines[i - 1] if i > 0 else ""
        if block_is_non_folded_kind and brace_depth + opens - closes < non_folded_depth:
            block_is_non_folded_kind = False
        if block_is_view_only and brace_depth + opens - closes < view_only_depth:
            block_is_view_only = False
        if (NON_FOLDED_KIND_RE.search(line) or (i > 0 and NON_FOLDED_KIND_RE.search(prev_line) and not prev_line.rstrip().endswith(";"))) and "{" in line:
            block_is_non_folded_kind = True
            non_folded_depth = brace_depth + 1
        elif re.search(r'\bkind\s*==\s*"view"', line) and "{" in line:
            block_is_view_only = True
            view_only_depth = brace_depth + 1
        brace_depth += opens - closes

        if "folded-driver-ok:" in line or REDUNDANT_WITH_BASE_RE.search(line):
            continue

        alias_match = ALIAS_ASSIGN_RE.search(line)
        if alias_match and alias_match.group("var") == active_var:
            active_aliases.add(alias_match.group("alias"))

        if block_is_non_folded_kind or NON_FOLDED_KIND_RE.search(line) or (
            i > 0 and NON_FOLDED_KIND_RE.search(prev_line) and not prev_line.rstrip().endswith(";")
        ):
            continue

        is_view_line = block_is_view_only or bool(re.search(r'\bkind\s*==\s*"view"', line))
        # Ignore lines that are purely non-view/non-folded template or else-if branches for viewSqlKind-safe dialects.
        if re.search(r'^\s*(?:if|else\s+if)\s*\(.*\bkind\s*==\s*"(?:materializedView|package|trigger)"', line):
            continue

        refs_folded = bool(re.search(rf"\b{re.escape(active_var)}\.driver\b", line))
        if not refs_folded:
            for alias in active_aliases:
                if re.search(rf"\b{re.escape(alias)}\b", line):
                    refs_folded = True
                    break
        if not refs_folded:
            continue

        effective_tokens = active_tokens
        if is_view_line:
            effective_tokens = set(FOLDED_VIEW_TOKENS) | {
                "usesGaussCatalog",
                "usesGaussJdbc",
                "usesGaussWireCatalog",
                "hasGaussDatabaseNode",
                "usesPostgresDatabaseCatalogJdbc",
                "usesPostgresJdbcBindings",
            }
        # Flag only checks testing a folded enum or fold-sensitive predicate on the folded driver.
        matched_tokens = [
            m.group(1) for m in CHECK_TOKEN_RE.finditer(line) if m.group(1) in effective_tokens
        ]
        if not matched_tokens:
            continue
        # Require the folded driver variable itself to be the argument/operand of the token check.
        bad = False
        for tok in matched_tokens:
            targets = [rf"{re.escape(active_var)}\.driver"] + [
                re.escape(a) for a in active_aliases
            ]
            target_re = "|".join(targets)
            if re.search(
                rf"\b{tok}\s*\(\s*(?:{target_re})\b|"
                rf"\b(?:{target_re})\s*(?:==|!=)\s*(?:K::|DatabaseKind::){tok}\b|"
                rf"(?:K::|DatabaseKind::){tok}\s*(?:==|!=)\s*(?:{target_re})\b",
                line,
            ):
                bad = True
                break
        if bad:
            issues.append(
                f"  - [{rel_path}:{i + 1}] folded-driver-misuse ({','.join(sorted(set(matched_tokens)))}): {stripped[:140]}"
            )

    return issues


def list_target_files(mode: str, base: str | None) -> list[Path]:
    if mode == "all":
        files: list[Path] = []
        for d in SCAN_DIRS:
            root = ROOT / d
            if root.exists():
                for ext in SCAN_EXTS:
                    files.extend(sorted(root.rglob(f"*{ext}")))
        return files

    cmd = ["git", "diff", "--name-only", "--diff-filter=ACMR"]
    if mode == "staged":
        cmd.append("--cached")
    elif base:
        cmd.append(base)
    else:
        cmd.append("HEAD")
    cmd.extend(["--", *SCAN_DIRS])
    proc = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        return []
    out: list[Path] = []
    for raw in proc.stdout.splitlines():
        rel = raw.strip()
        if rel.endswith(SCAN_EXTS):
            p = ROOT / rel
            if p.is_file():
                out.append(p)
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description="Check SQL dialect compatibility & folded-driver hygiene.")
    parser.add_argument("--staged", action="store_true")
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--diff", nargs="?", const="", default=None)
    args = parser.parse_args()

    if args.all:
        mode, base = "all", None
    elif args.staged:
        mode, base = "staged", None
    elif args.diff is not None:
        mode, base = "diff", (args.diff or None)
    else:
        mode, base = "all", None

    files = list_target_files(mode, base)
    issues: list[str] = []
    for path in files:
        rel = path.relative_to(ROOT).as_posix()
        text = path.read_text(encoding="utf-8", errors="ignore")
        issues.extend(scan_text(rel, text))

    if issues:
        print(f"SQL compatibility check failed ({len(issues)} issue(s) in {len(files)} file(s)):")
        for item in issues:
            print(item)
        return 1

    print(f"SQL compatibility check passed ({len(files)} file(s) inspected, 0 issues).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
