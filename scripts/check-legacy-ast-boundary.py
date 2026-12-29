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
    (
        "Compilation::statements access",
        re.compile(
            r"\b(?:parsed|program|syntax|comp|compiled|c|body|owner|parsedExplain)(?:->|\.)statements\b(?!\s*\()"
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
    "completion_builtin_providers.cpp", "completion_builtin_contributors.cpp", "completion_provider_expected_type.cpp",
    "scope_resolver.cpp", "outline.cpp", "outline_procedural.cpp",
    "signature_help.cpp", "symbol_info.cpp", "symbol_info_routine.cpp",
    "symbol_info_rename.cpp", "symbol_graph.cpp", "quick_fix.cpp",
    "cpct_repair.cpp", "workspace_index.cpp", "workspace_index_parallel.cpp", "persistent_lineage_index.cpp",
    "refactoring_migration.cpp", "refactoring_engine.cpp",
    "refactoring_query_transforms.cpp", "format_style.cpp", "format_style_config.cpp",
    "doc_printer.cpp", "cst_formatter_tokens.cpp", "cst_formatter_doc.cpp",
    "cst_formatter_tree.cpp", "cst_formatter.cpp", "cst_formatter_postprocess.cpp",
    "cst_formatter_recovery.cpp", "cst_formatter_layout.cpp",
    "cst_formatter_driver.cpp", "formatter_ast_hints.cpp", "cst_editor.cpp",
)

IDE_HEADERS = (
    "completion.hpp", "completion_internal.hpp",
    "completion_contributors.hpp", "completion_dialect_state.hpp",
    "completion_dialect_tables.hpp", "completion_provider.hpp",
    "scope_resolver.hpp", "outline.hpp", "outline_internal.hpp",
    "signature_help.hpp", "symbol_info.hpp", "symbol_info_internal.hpp",
    "symbol_graph.hpp", "quick_fix.hpp", "workspace_index.hpp", "persistent_lineage_index.hpp",
    "refactoring_engine.hpp", "refactoring_migration.hpp",
    "formatter.hpp", "format_style.hpp",
    "cst_formatter_internal.hpp", "cst_formatter_tokens.hpp",
    "cst_formatter_doc.hpp", "cst_formatter_tree.hpp",
    "cst_formatter_postprocess.hpp", "cst_formatter_recovery.hpp",
    "formatter_ast_hints.hpp",
)

IDE_LEGACY_AST_RE = re.compile(
    r"\bASTContext\b|\bExprKind\b|\bStmtKind\b|\bRoutineAst\b|\brecoveredStatements\b|"
    r"(?:->|\.)\s*ast\b|"
    r"(?<!limits)(?:->|\.)\s*statements\b(?!\s*\()|"
    r"\bast\.(?:identifier|expression|query|queryCount|size)\b"
)

OPT_FORBIDDEN_PATTERNS: List[Tuple[str, re.Pattern[str]]] = [
    (
        "raw ast_*.hpp include in optimizer",
        re.compile(r'#\s*include\s*[<"]quesail/sql/compiler/ast[^>"]*[>"]'),
    ),
    ("ASTContext reference in optimizer", re.compile(r"\bASTContext\b")),
    (
        "StmtKind reference in optimizer",
        re.compile(r"\b(?:sql::compiler|sc|ast)::StmtKind\b|\bStmtKind::[A-Za-z0-9_]+\b"),
    ),
    (
        "Compilation::ast access in optimizer",
        re.compile(r"\b(?:parsed|comp|compiled)(?:->|\.)ast\b"),
    ),
]

OPT_ROUTINE_AST_RE = re.compile(r"\bRoutineAst\b|\b(?:rc|routine|batch|block)\.ast\b")
OPT_EXPR_KIND_RE = re.compile(r"\bExprKind\b")
NAKED_CURSOR_ASSIGN_RE = re.compile(
    r"(?:\bcursor_\s*(?:=(?!=)|\+=|-=|\+\+|--)|(?:\+\+|--)\s*cursor_\b)"
)
MODEL_AST_RE = re.compile(r"\bASTContext\b|(?:->|\.)\s*ast\b")


def scan_model_files() -> List[str]:
    hits: List[str] = []
    base = ROOT / "src" / "sql" / "compiler"
    if not base.exists():
        return hits
    candidates = sorted(base.rglob("model*.cpp"))
    internal_hdr = base / "model" / "model_internal.hpp"
    if internal_hdr.is_file():
        candidates.append(internal_hdr)
    for path in candidates:
        rel = path.relative_to(ROOT).as_posix()
        masked = strip_comments_and_strings(path.read_text(encoding="utf-8", errors="replace"))
        for match in MODEL_AST_RE.finditer(masked):
            lineno = masked.count("\n", 0, match.start()) + 1
            hits.append(
                f"{rel}:{lineno}: direct ASTContext/.ast access in model lowering "
                f"(use Pure-CST SyntaxRef/Model* builders)"
            )
    return hits


INTERNAL_DELETED_ARENA_HEADER = ROOT / "src" / "sql" / "compiler" / "parse_arena.hpp"
INTERNAL_DELETED_ARENA_INCLUDE_RE = re.compile(r"parse_arena\.hpp")
INTERNAL_FORBIDDEN_LEGACY_RE = re.compile(
    r"\bParseArena\b|\bparseArena_\b|\bensureParseArena\b|\btryParseArena\b|"
    r"\brequireParseArena\b|\breleaseParseArena\b|\bSelectStatement\b|"
    r"\bTableSource\b|\bDdlSyntax\b|\bDmlSyntax\b|\bIdentifierId\b|"
    r"\bsyntaxExpr\b|\bsyntaxQuery\b|\bsyntaxIdent\b|\bstruct\s+Expr\b"
)


def scan_internal_parse_arena_and_legacy_syntax() -> List[str]:
    hits: List[str] = []
    if INTERNAL_DELETED_ARENA_HEADER.exists():
        hits.append(
            "src/sql/compiler/parse_arena.hpp: deleted ParseArena header reappeared on disk"
        )
    for rel_dir in ("include/quesail/sql", "src/sql/compiler"):
        base = ROOT / rel_dir
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if not path.is_file() or path.suffix.lower() not in CPP_EXTS:
                continue
            rel = path.relative_to(ROOT).as_posix()
            raw = path.read_text(encoding="utf-8", errors="replace")
            for lineno, line in enumerate(raw.splitlines(), start=1):
                stripped = line.lstrip()
                if stripped.startswith("//") or stripped.startswith("/*") or stripped.startswith("*"):
                    continue
                if INTERNAL_DELETED_ARENA_INCLUDE_RE.search(line):
                    hits.append(f"{rel}:{lineno}: forbidden parse_arena.hpp reference")
            masked = strip_comments_and_strings(raw)
            for match in INTERNAL_FORBIDDEN_LEGACY_RE.finditer(masked):
                lineno = masked.count("\n", 0, match.start()) + 1
                hits.append(
                    f"{rel}:{lineno}: forbidden internal ParseArena/legacy-syntax ref ({match.group(0)})"
                )
    return hits


def scan_naked_cursor_assignments() -> List[str]:
    hits: List[str] = []
    base = ROOT / "src" / "sql" / "compiler"
    if not base.exists():
        return hits
    for path in sorted(base.rglob("*")):
        if not path.is_file() or path.suffix.lower() not in CPP_EXTS:
            continue
        rel = path.relative_to(ROOT).as_posix()
        # cst_formatter_tree.cpp defines its own local formatter cursor_ field.
        if rel == "src/sql/compiler/formatter/cst_formatter_tree.cpp":
            continue
        masked = strip_comments_and_strings(path.read_text(encoding="utf-8", errors="replace"))
        for match in NAKED_CURSOR_ASSIGN_RE.finditer(masked):
            lineno = masked.count("\n", 0, match.start()) + 1
            # Allow Parser core cursor primitives and Parser::cursor_ member initializer.
            if rel in {"src/sql/compiler/parser/parser.hpp", "src/sql/compiler/parser/parser_hooks.hpp"}:
                raw_line = path.read_text(encoding="utf-8", errors="replace").splitlines()[lineno - 1]
                if "std::size_t cursor_ = 0" in raw_line:
                    continue
            if rel == "src/sql/compiler/parser/parser.cpp":
                raw_line = path.read_text(encoding="utf-8", errors="replace").splitlines()[lineno - 1].strip()
                if raw_line in {
                    "cursor_=0;",
                    "cursor_=std::size_t(std::lower_bound(tokens_.begin(),tokens_.end(),byteOffset,",
                    "if(cursor_>=tokens_.size())cursor_=tokens_.size()-1;",
                    "cursor_ = tokens_.empty() ? 0 : std::min(nextCursor, tokens_.size() - 1);",
                    "++cursor_;",
                }:
                    continue
            if rel == "src/sql/compiler/parser/parser_checkpoint.cpp":
                raw_line = path.read_text(encoding="utf-8", errors="replace").splitlines()[lineno - 1].strip()
                if raw_line == "parser_->cursor_ = cursor_;":
                    continue
            hits.append(f"{rel}:{lineno}: naked Parser::cursor_ assignment (use ParserCheckpoint or advanceCursorTo)")
    return hits


def scan_optimizer_files() -> Tuple[List[str], Dict[str, int], Dict[str, int]]:
    forbidden: List[str] = []
    routine_counts: Dict[str, int] = {}
    expr_counts: Dict[str, int] = {}
    for rel_dir in ("src/sql/optimizer", "include/quesail/sql/optimizer"):
        base = ROOT / rel_dir
        if not base.exists():
            continue
        for path in sorted(base.rglob("*")):
            if not path.is_file() or path.suffix.lower() not in CPP_EXTS:
                continue
            rel = path.relative_to(ROOT).as_posix()
            raw = path.read_text(encoding="utf-8", errors="replace")
            for lineno, line in enumerate(raw.splitlines(), start=1):
                stripped = line.lstrip()
                if stripped.startswith("//") or stripped.startswith("/*") or stripped.startswith("*"):
                    continue
                if OPT_FORBIDDEN_PATTERNS[0][1].search(line):
                    forbidden.append(f"{rel}:{lineno}: {OPT_FORBIDDEN_PATTERNS[0][0]}")
            masked = strip_comments_and_strings(raw)
            for label, pat in OPT_FORBIDDEN_PATTERNS[1:]:
                for match in pat.finditer(masked):
                    lineno = masked.count("\n", 0, match.start()) + 1
                    forbidden.append(f"{rel}:{lineno}: {label} ({match.group(0)})")
            r_hits = len(OPT_ROUTINE_AST_RE.findall(masked))
            if r_hits > 0:
                routine_counts[rel] = r_hits
            e_hits = len(OPT_EXPR_KIND_RE.findall(masked))
            if e_hits > 0:
                expr_counts[rel] = e_hits
    return forbidden, dict(sorted(routine_counts.items())), dict(sorted(expr_counts.items()))


def scan_frontend_and_syntax_files() -> List[str]:
    hits: List[str] = []
    base = ROOT / "src" / "sql" / "compiler"
    if not base.exists():
        return hits
    excluded = {
        "parser.cpp", "context.cpp",
        "dump.cpp", "dump_query.cpp", "dump_dialects.cpp", "dump_dialect_ast.cpp",
        "dump_ddl.cpp", "dump_ddl_objects.cpp", "query_inspection.cpp",
        "ide_outline_bridge.cpp", "ide_routine_bridge.cpp",
        "procedural_cfg_builder.cpp", "procedural_flow_view.cpp",
        "script_context.cpp", "sqlserver_control_flow.cpp", "sqlserver_dynamic.cpp",
    } | set(IDE_FILES)
    candidates: List[Path] = []
    fe_dir = base / "frontends"
    if fe_dir.exists():
        candidates.extend(sorted(p for p in fe_dir.rglob("*") if p.is_file() and p.suffix.lower() in CPP_EXTS))
    for p in sorted(base.glob("*.cpp")):
        if p.name in excluded or p.name.startswith("routine") or p.name.startswith("model"):
            continue
        candidates.append(p)
    for path in candidates:
        rel = path.relative_to(ROOT).as_posix()
        masked = strip_comments_and_strings(path.read_text(encoding="utf-8", errors="replace"))
        for match in MODEL_AST_RE.finditer(masked):
            lineno = masked.count("\n", 0, match.start()) + 1
            hits.append(
                f"{rel}:{lineno}: direct ASTContext/.ast access in frontend/syntax unit "
                f"(use Parser::ast* or compilation* primitives)"
            )
    return hits


def scan_ide_files() -> Dict[str, int]:
    counts: Dict[str, int] = {}
    target_names = set(IDE_FILES + IDE_HEADERS)
    base = ROOT / "src" / "sql" / "compiler"
    if not base.is_dir():
        return counts
    for path in sorted(base.rglob("*")):
        if not path.is_file() or path.name not in target_names:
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


INTERNAL_COMPILER_AST_RE = re.compile(
    r"(?:\.ast\b|->ast\b|\bASTContext\b|"
    r"(?<!limits)(?<!plan)(?<!script)(?<!rootRef)(?<!result)(?<!slice)(?<!sliceOut)(?<!out)(?<!outRoot)(?<!astRef)(?<!cst)(?<!mid)(?<!tail)(?<!full)(?<!sub)(?<!arena)(?<!\))\.statements\b(?!\s*\()|"
    r"(?<!arena)->statements\b(?!\s*\()|\brecoveredStatements\b|\bRoutineAst\b)"
)

INTERNAL_COMPILER_EXCLUDED_FILES = {
    "src/sql/compiler/parser/parser.cpp",
    "src/sql/compiler/parser/parser.hpp",
    "src/sql/compiler/parser/context.cpp",
    "src/sql/compiler/dialects/ext/postgres_namespace.cpp",
}


def scan_internal_compiler_ast_consumers() -> Dict[str, int]:
    compiler_dir = ROOT / "src" / "sql" / "compiler"
    counts: Dict[str, int] = {}
    if not compiler_dir.is_dir():
        return counts
    for path in sorted(compiler_dir.rglob("*")):
        if not path.is_file() or path.suffix.lower() not in CPP_EXTS:
            continue
        rel = path.relative_to(ROOT).as_posix()
        if rel.startswith("src/sql/compiler/frontends/") or rel in INTERNAL_COMPILER_EXCLUDED_FILES:
            continue
        masked = strip_comments_and_strings(path.read_text(encoding="utf-8", errors="replace"))
        hits = len(INTERNAL_COMPILER_AST_RE.findall(masked))
        if hits > 0:
            counts[rel] = hits
    return dict(sorted(counts.items()))


def load_baseline() -> Tuple[Dict[str, int], int, Dict[str, int], int, Dict[str, int], int, Dict[str, int], int, Dict[str, int], int]:
    if not BASELINE_PATH.is_file():
        return {}, 0, {}, 0, {}, 0, {}, 0, {}, 0
    data = json.loads(BASELINE_PATH.read_text(encoding="utf-8"))
    files = {str(k): int(v) for k, v in data.get("max_routine_ast_refs", {}).items()}
    total = int(data.get("max_total_routine_ast_refs", sum(files.values())))
    ide_files = {str(k): int(v) for k, v in data.get("max_ide_legacy_ast_refs", {}).items()}
    ide_total = int(data.get("max_total_ide_legacy_ast_refs", sum(ide_files.values())))
    opt_r_files = {str(k): int(v) for k, v in data.get("max_optimizer_routine_ast_refs", {}).items()}
    opt_r_total = int(data.get("max_total_optimizer_routine_ast_refs", sum(opt_r_files.values())))
    opt_e_files = {str(k): int(v) for k, v in data.get("max_optimizer_expr_kind_refs", {}).items()}
    opt_e_total = int(data.get("max_total_optimizer_expr_kind_refs", sum(opt_e_files.values())))
    int_files = {str(k): int(v) for k, v in data.get("max_internal_compiler_ast_refs", {}).items()}
    int_total = int(data.get("max_total_internal_compiler_ast_refs", sum(int_files.values())))
    return files, total, ide_files, ide_total, opt_r_files, opt_r_total, opt_e_files, opt_e_total, int_files, int_total


def write_baseline(
    counts: Dict[str, int],
    ide_counts: Dict[str, int],
    opt_r_counts: Dict[str, int],
    opt_e_counts: Dict[str, int],
    int_counts: Dict[str, int],
) -> None:
    payload = {
        "max_total_routine_ast_refs": sum(counts.values()),
        "max_routine_ast_refs": counts,
        "max_total_ide_legacy_ast_refs": sum(ide_counts.values()),
        "max_ide_legacy_ast_refs": ide_counts,
        "max_total_optimizer_routine_ast_refs": sum(opt_r_counts.values()),
        "max_optimizer_routine_ast_refs": opt_r_counts,
        "max_total_optimizer_expr_kind_refs": sum(opt_e_counts.values()),
        "max_optimizer_expr_kind_refs": opt_e_counts,
        "max_total_internal_compiler_ast_refs": sum(int_counts.values()),
        "max_internal_compiler_ast_refs": int_counts,
    }
    BASELINE_PATH.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--ratchet",
        action="store_true",
        help="Write/tighten baseline JSON from current legacy AST counts.",
    )
    args = parser.parse_args()

    forbidden_hits, routine_counts = scan_repo()
    ide_counts = scan_ide_files()
    for rel, count in ide_counts.items():
        forbidden_hits.append(f"{rel}: {count} legacy AST reference(s) in hard-zero quesail_sql_ide")
    opt_forbidden, opt_r_counts, opt_e_counts = scan_optimizer_files()
    forbidden_hits.extend(opt_forbidden)
    for rel, count in opt_r_counts.items():
        forbidden_hits.append(f"{rel}: {count} RoutineAst reference(s) in hard-zero optimizer")
    for rel, count in opt_e_counts.items():
        forbidden_hits.append(f"{rel}: {count} ExprKind reference(s) in hard-zero optimizer")
    forbidden_hits.extend(scan_naked_cursor_assignments())
    forbidden_hits.extend(scan_model_files())
    forbidden_hits.extend(scan_frontend_and_syntax_files())
    forbidden_hits.extend(scan_internal_parse_arena_and_legacy_syntax())
    int_counts = scan_internal_compiler_ast_consumers()
    if forbidden_hits:
        print("Legacy SQL AST boundary violations (hard-zero zone):", file=sys.stderr)
        for hit in forbidden_hits:
            print(f"  {hit}", file=sys.stderr)
        return 1

    if args.ratchet:
        write_baseline(routine_counts, ide_counts, opt_r_counts, opt_e_counts, int_counts)
        print(
            f"Legacy AST baseline updated: {sum(routine_counts.values())} "
            f"RoutineCompilation::ast refs across {len(routine_counts)} file(s); "
            f"{sum(ide_counts.values())} IDE legacy AST refs across {len(ide_counts)} file(s); "
            f"{sum(opt_r_counts.values())} optimizer RoutineAst refs across {len(opt_r_counts)} file(s); "
            f"{sum(opt_e_counts.values())} optimizer ExprKind refs across {len(opt_e_counts)} file(s); "
            f"{sum(int_counts.values())} internal compiler AST refs across {len(int_counts)} file(s)."
        )
        return 0

    if not BASELINE_PATH.is_file():
        print(
            f"Missing baseline file: {BASELINE_PATH.relative_to(ROOT)}",
            file=sys.stderr,
        )
        return 1

    (
        max_files,
        max_total,
        max_ide_files,
        max_ide_total,
        max_opt_r_files,
        max_opt_r_total,
        max_opt_e_files,
        max_opt_e_total,
        max_int_files,
        max_int_total,
    ) = load_baseline()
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

    for rel, count in opt_r_counts.items():
        if rel not in max_opt_r_files:
            errors.append(f"new optimizer RoutineAst file not in baseline: {rel} ({count})")
        elif count > max_opt_r_files[rel]:
            errors.append(
                f"optimizer RoutineAst grew in {rel}: {count} > baseline {max_opt_r_files[rel]}"
            )
    opt_r_total = sum(opt_r_counts.values())
    if opt_r_total > max_opt_r_total:
        errors.append(
            f"total optimizer RoutineAst refs grew: {opt_r_total} > baseline {max_opt_r_total}"
        )

    for rel, count in opt_e_counts.items():
        if rel not in max_opt_e_files:
            errors.append(f"new optimizer ExprKind file not in baseline: {rel} ({count})")
        elif count > max_opt_e_files[rel]:
            errors.append(
                f"optimizer ExprKind grew in {rel}: {count} > baseline {max_opt_e_files[rel]}"
            )
    opt_e_total = sum(opt_e_counts.values())
    if opt_e_total > max_opt_e_total:
        errors.append(
            f"total optimizer ExprKind refs grew: {opt_e_total} > baseline {max_opt_e_total}"
        )

    for rel, count in int_counts.items():
        if rel not in max_int_files:
            errors.append(f"new internal compiler AST file not in baseline: {rel} ({count})")
        elif count > max_int_files[rel]:
            errors.append(
                f"internal compiler AST grew in {rel}: {count} > baseline {max_int_files[rel]}"
            )
    deleted_ast_re = re.compile(
        r"\bRoutineAst\b|\brecoveredStatements\b|\bASTContext\b|"
        r"\bidentifierRanges\b|\bddlOptionLists\b|\bddlOptionKeywords\b|"
        r"legacy_ast_context\.hpp|legacy_ast_expr\.hpp|model_syntax_bridge|"
        r"\bparseSqlCstDirect\b|cst_direct_parser|"
        r"cst_model_lowering|cst_graduated_policy|\blowerCstToModel\b|\bcompileCstDirectFromGreen\b|\bisStrictCstGraduated\b"
    )
    for rel_root in ("include", "src", "apps"):
        base_dir = ROOT / rel_root
        if not base_dir.exists():
            continue
        for p in sorted(base_dir.rglob("*")):
            if not p.is_file() or p.suffix.lower() not in CPP_EXTS:
                continue
            raw_text = p.read_text(encoding="utf-8", errors="replace")
            if re.search(r"legacy_ast_context\.hpp|legacy_ast_expr\.hpp|model_syntax_bridge", raw_text):
                errors.append(f"deleted legacy AST header/bridge reappeared in {p.relative_to(ROOT).as_posix()}")
                continue
            masked = strip_comments_and_strings(raw_text)
            m = deleted_ast_re.search(masked)
            if m:
                errors.append(f"deleted {m.group(0)} reappeared in {p.relative_to(ROOT).as_posix()}")
    int_total = sum(int_counts.values())
    if int_total > max_int_total:
        errors.append(
            f"total internal compiler AST refs grew: {int_total} > baseline {max_int_total}"
        )

    if errors:
        print("Legacy SQL AST ratchet boundary exceeded:", file=sys.stderr)
        for err in errors:
            print(f"  {err}", file=sys.stderr)
        return 1

    print(
        f"Legacy SQL AST boundary OK: 0 forbidden raw AST refs; "
        f"0 forbidden internal ParseArena/legacy-syntax refs; "
        f"0 forbidden raw cursor_ mutations; "
        f"{total} ratcheted RoutineCompilation::ast refs across {len(routine_counts)} file(s) "
        f"(baseline {max_total}); "
        f"{ide_total} ratcheted IDE legacy AST refs across {len(ide_counts)} file(s) "
        f"(baseline {max_ide_total}); "
        f"{opt_r_total} optimizer RoutineAst refs across {len(opt_r_counts)} file(s) "
        f"(baseline {max_opt_r_total}); "
        f"{opt_e_total} optimizer ExprKind refs across {len(opt_e_counts)} file(s) "
        f"(baseline {max_opt_e_total}); "
        f"{int_total} internal compiler AST refs across {len(int_counts)} file(s) "
        f"(baseline {max_int_total})."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
