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
    ("RoutineAst reference", re.compile(r"\bRoutineAst\b")),
    (
        "RoutineCompilation::ast access",
        re.compile(r"\b(?:routine|block|batch|parsed|compiled)\.ast\b"),
    ),
]

ROUTINE_AST_RE = re.compile(r"(?!x)x")  # Promoted to FORBIDDEN_PATTERNS (hard zero).

IDE_FILES = (
    "completion.cpp", "completion_recovery_scopes.cpp", "completion_terminator.cpp",
    "completion_clauses.cpp", "completion_dialects.cpp", "completion_ddl.cpp",
    "completion_cst_providers.cpp", "completion_dialect_tables.cpp",
    "completion_provider_columns.cpp", "completion_provider_scope_symbols.cpp",
    "completion_provider_olap_dialects.cpp", "completion_provider_query_grammar.cpp",
    "completion_provider_enterprise_dialects.cpp", "completion_provider_ddl_table.cpp",
    "completion_provider_ddl_admin.cpp", "completion_provider_registry.cpp",
    "completion_builtin_providers.cpp", "completion_provider_expected_type.cpp",
    "scope_resolver.cpp", "outline.cpp", "outline_procedural.cpp",
    "signature_help.cpp", "symbol_info.cpp", "symbol_info_routine.cpp",
    "symbol_info_rename.cpp", "symbol_graph.cpp", "quick_fix.cpp",
    "cpct_repair.cpp", "workspace_index.cpp", "workspace_index_parallel.cpp",
    "refactoring_migration.cpp", "refactoring_engine.cpp",
    "refactoring_query_transforms.cpp", "format_style.cpp", "format_style_config.cpp",
    "doc_printer.cpp", "cst_formatter_tokens.cpp", "cst_formatter_doc.cpp",
    "cst_formatter_tree.cpp", "cst_formatter.cpp", "cst_formatter_postprocess.cpp",
    "cst_formatter_recovery.cpp", "cst_formatter_layout.cpp",
    "cst_formatter_driver.cpp", "cst_editor.cpp",
)

IDE_LEGACY_AST_RE = re.compile(
    r"\bASTContext\b|\bExprKind\b|\bStmtKind\b|"
    r"\b(?:parsed|comp|rc|compiled|program|routine|batch|block|owner)(?:->|\.)ast\b|"
    r"\bast\.(?:identifier|expression|query|queryCount|size)\b"
)


def scan_ide_files() -> Dict[str, int]:
    counts: Dict[str, int] = {}
    for name in IDE_FILES:
        path = ROOT / "src" / "sql" / "compiler" / name
        if not path.is_file():
            continue
        rel = path.relative_to(ROOT).as_posix()
        masked = strip_comments_and_strings(path.read_text(encoding="utf-8", errors="replace"))
        hits = len(IDE_LEGACY_AST_RE.findall(masked))
        if hits > 0:
            counts[rel] = hits
    return dict(sorted(counts.items()))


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


def load_baseline() -> Tuple[Dict[str, int], int, Dict[str, int], int]:
    if not BASELINE_PATH.is_file():
        return {}, 0, {}, 0
    data = json.loads(BASELINE_PATH.read_text(encoding="utf-8"))
    files = {str(k): int(v) for k, v in data.get("max_routine_ast_refs", {}).items()}
    total = int(data.get("max_total_routine_ast_refs", sum(files.values())))
    ide_files = {str(k): int(v) for k, v in data.get("max_ide_legacy_ast_refs", {}).items()}
    ide_total = int(data.get("max_total_ide_legacy_ast_refs", sum(ide_files.values())))
    return files, total, ide_files, ide_total


def write_baseline(counts: Dict[str, int], ide_counts: Dict[str, int]) -> None:
    payload = {
        "max_total_routine_ast_refs": sum(counts.values()),
        "max_routine_ast_refs": counts,
        "max_total_ide_legacy_ast_refs": sum(ide_counts.values()),
        "max_ide_legacy_ast_refs": ide_counts,
    }
    BASELINE_PATH.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--ratchet",
        action="store_true",
        help="Write/tighten baseline JSON from current RoutineCompilation::ast and IDE legacy AST counts.",
    )
    args = parser.parse_args()

    forbidden_hits, routine_counts = scan_repo()
    ide_counts = scan_ide_files()
    if forbidden_hits:
        print("Legacy SQL AST boundary violations (hard-zero zone):", file=sys.stderr)
        for hit in forbidden_hits:
            print(f"  {hit}", file=sys.stderr)
        return 1

    if args.ratchet:
        write_baseline(routine_counts, ide_counts)
        print(
            f"Legacy AST baseline updated: {sum(routine_counts.values())} "
            f"RoutineCompilation::ast refs across {len(routine_counts)} file(s); "
            f"{sum(ide_counts.values())} IDE legacy AST refs across {len(ide_counts)} file(s)."
        )
        return 0

    if not BASELINE_PATH.is_file():
        print(
            f"Missing baseline file: {BASELINE_PATH.relative_to(ROOT)}",
            file=sys.stderr,
        )
        return 1

    max_files, max_total, max_ide_files, max_ide_total = load_baseline()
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

    for rel, count in ide_counts.items():
        if rel not in max_ide_files:
            errors.append(f"new IDE legacy AST file not in baseline: {rel} ({count})")
        elif count > max_ide_files[rel]:
            errors.append(
                f"IDE legacy AST grew in {rel}: {count} > baseline {max_ide_files[rel]}"
            )
    ide_total = sum(ide_counts.values())
    if ide_total > max_ide_total:
        errors.append(
            f"total IDE legacy AST refs grew: {ide_total} > baseline {max_ide_total}"
        )

    if errors:
        print("Legacy SQL AST ratchet boundary exceeded:", file=sys.stderr)
        for err in errors:
            print(f"  {err}", file=sys.stderr)
        return 1

    print(
        f"Legacy SQL AST boundary OK: 0 forbidden raw AST refs; "
        f"{total} ratcheted RoutineCompilation::ast refs across {len(routine_counts)} file(s) "
        f"(baseline {max_total}); "
        f"{ide_total} ratcheted IDE legacy AST refs across {len(ide_counts)} file(s) "
        f"(baseline {max_ide_total})."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
