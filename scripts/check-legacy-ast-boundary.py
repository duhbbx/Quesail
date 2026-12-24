#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Seal gate preventing legacy SQL ASTContext/ExprKind/StmtKind leakage outside src/sql/."""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from typing import Dict, List, Tuple

ROOT = Path(__file__).resolve().parent.parent
BASELINE_PATH = ROOT / "scripts" / "legacy-ast-boundary-baseline.json"

SCAN_DIRS = ("apps", "src/core", "src/drivers", "include/quesail")
EXCLUDED_PREFIX = "include/quesail/sql/"
CPP_EXTS = {".cpp", ".cc", ".cxx", ".hpp", ".h", ".hh", ".hxx", ".mm"}

STRING_COMMENT_RE = re.compile(
    r"//[^\n]*|/\*.*?\*/|\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*'",
    re.DOTALL,
)

FORBIDDEN_PATTERNS: List[Tuple[str, re.Pattern[str]]] = [
    (
        "raw ast_*.hpp include",
        re.compile(r'#\s*include\s*[<"]quesail/sql/compiler/ast[^>"]*[>"]'),
    ),
    ("ASTContext reference", re.compile(r"\bASTContext\b")),
    (
        "ExprKind reference",
        re.compile(r"\b(?:sql::compiler|sc|ast)::ExprKind\b|\bExprKind::[A-Za-z0-9_]+\b"),
    ),
    (
        "StmtKind reference",
        re.compile(r"\b(?:sql::compiler|sc|ast)::StmtKind\b|\bStmtKind::[A-Za-z0-9_]+\b"),
    ),
    (
        "ExprId reference",
        re.compile(r"\b(?:sql::compiler|sc|ast)::ExprId\b"),
    ),
    (
        "StatementId reference",
        re.compile(r"\b(?:sql::compiler|sc|ast)::StatementId\b"),
    ),
    (
        "Compilation::ast access",
        re.compile(
            r"\b[A-Za-z_][A-Za-z0-9_]*->ast\b|"
            r"\b[A-Za-z_][A-Za-z0-9_]*\.ast\.(?:expression|identifier|query|queryCount|size)\b"
        ),
    ),
]

ROUTINE_AST_RE = re.compile(r"\b(?:routine|block|batch|parsed|compiled)\.ast\b")


def strip_comments_and_strings(text: str) -> str:
    def _mask(match: re.Match[str]) -> str:
        s = match.group(0)
        if s.startswith("//") or s.startswith("/*"):
            return re.sub(r"[^\n]", " ", s)
        return '"' + (" " * max(0, len(s) - 2)) + '"'

    return STRING_COMMENT_RE.sub(_mask, text)


def iter_target_files() -> List[Path]:
    files: List[Path] = []
    for rel_dir in SCAN_DIRS:
        base = ROOT / rel_dir
        if not base.exists():
            continue
        for path in sorted(base.rglob("*")):
            if not path.is_file() or path.suffix.lower() not in CPP_EXTS:
                continue
            rel = path.relative_to(ROOT).as_posix()
            if rel.startswith(EXCLUDED_PREFIX):
                continue
            files.append(path)
    return files


def scan_repo() -> Tuple[List[str], Dict[str, int]]:
    forbidden_hits: List[str] = []
    routine_counts: Dict[str, int] = {}

    for path in iter_target_files():
        rel = path.relative_to(ROOT).as_posix()
        raw = path.read_text(encoding="utf-8", errors="replace")
        raw_lines = raw.splitlines()
        masked = strip_comments_and_strings(raw)

        # Check #include on raw lines so quoted header names are preserved.
        for lineno, line in enumerate(raw_lines, start=1):
            stripped = line.lstrip()
            if stripped.startswith("//") or stripped.startswith("/*") or stripped.startswith("*"):
                continue
            if FORBIDDEN_PATTERNS[0][1].search(line):
                forbidden_hits.append(f"{rel}:{lineno}: {FORBIDDEN_PATTERNS[0][0]}")

        for label, pattern in FORBIDDEN_PATTERNS[1:]:
            for match in pattern.finditer(masked):
                lineno = masked.count("\n", 0, match.start()) + 1
                forbidden_hits.append(f"{rel}:{lineno}: {label} ({match.group(0)})")

        routine_hits = len(ROUTINE_AST_RE.findall(masked))
        if routine_hits > 0:
            routine_counts[rel] = routine_hits

    return forbidden_hits, dict(sorted(routine_counts.items()))


def load_baseline() -> Tuple[Dict[str, int], int]:
    if not BASELINE_PATH.is_file():
        return {}, 0
    data = json.loads(BASELINE_PATH.read_text(encoding="utf-8"))
    files = {str(k): int(v) for k, v in data.get("max_routine_ast_refs", {}).items()}
    total = int(data.get("max_total_routine_ast_refs", sum(files.values())))
    return files, total


def write_baseline(counts: Dict[str, int]) -> None:
    payload = {
        "max_total_routine_ast_refs": sum(counts.values()),
        "max_routine_ast_refs": counts,
    }
    BASELINE_PATH.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--ratchet",
        action="store_true",
        help="Write/tighten baseline JSON from current RoutineCompilation::ast counts.",
    )
    args = parser.parse_args()

    forbidden_hits, routine_counts = scan_repo()
    if forbidden_hits:
        print("Legacy SQL AST boundary violations (hard-zero zone):", file=sys.stderr)
        for hit in forbidden_hits:
            print(f"  {hit}", file=sys.stderr)
        return 1

    if args.ratchet:
        write_baseline(routine_counts)
        print(
            f"Legacy AST baseline updated: {sum(routine_counts.values())} "
            f"RoutineCompilation::ast refs across {len(routine_counts)} file(s)."
        )
        return 0

    if not BASELINE_PATH.is_file():
        print(
            f"Missing baseline file: {BASELINE_PATH.relative_to(ROOT)}",
            file=sys.stderr,
        )
        return 1

    max_files, max_total = load_baseline()
    errors: List[str] = []
    for rel, count in routine_counts.items():
        if rel not in max_files:
            errors.append(f"new RoutineCompilation::ast file not in baseline: {rel} ({count})")
        elif count > max_files[rel]:
            errors.append(
                f"RoutineCompilation::ast grew in {rel}: {count} > baseline {max_files[rel]}"
            )
    total = sum(routine_counts.values())
    if total > max_total:
        errors.append(
            f"total RoutineCompilation::ast refs grew: {total} > baseline {max_total}"
        )

    if errors:
        print("Legacy SQL AST ratchet boundary exceeded:", file=sys.stderr)
        for err in errors:
            print(f"  {err}", file=sys.stderr)
        return 1

    print(
        f"Legacy SQL AST boundary OK: 0 forbidden raw AST refs; "
        f"{total} ratcheted RoutineCompilation::ast refs across {len(routine_counts)} file(s) "
        f"(baseline {max_total})."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
