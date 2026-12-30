#!/usr/bin/env python3
"""Enforce layer and dependency boundaries across C/C++ source and header files."""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

EXCLUDED_DIRS = {
    ".git",
    "build",
    "_deps",
    "node_modules",
    "dist",
    "third_party",
    "vendor",
    "generated",
}

CPP_EXTS = {".cpp", ".cc", ".cxx", ".c", ".mm", ".m", ".hpp", ".h", ".hh", ".hxx"}

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]')
ALLOW_RE = re.compile(r"(?://|/\*)\s*arch-boundary-allow:\s*(.+)")

QT_ANY_RE = re.compile(r"^(?:Q[A-Z]|Qt[A-Z0-9]|qt_)")
QT_WIDGET_EXACT = {
    "QtWidgets",
    "QtUiTools",
    "QtQuickWidgets",
    "QAbstractButton",
    "QAbstractItemView",
    "QAbstractScrollArea",
    "QAction",
    "QApplication",
    "QBoxLayout",
    "QButtonGroup",
    "QCheckBox",
    "QComboBox",
    "QDialog",
    "QDialogButtonBox",
    "QDockWidget",
    "QDoubleSpinBox",
    "QFileDialog",
    "QFormLayout",
    "QFrame",
    "QGraphicsScene",
    "QGraphicsView",
    "QGridLayout",
    "QGroupBox",
    "QHBoxLayout",
    "QHeaderView",
    "QInputDialog",
    "QLabel",
    "QLayout",
    "QLineEdit",
    "QListView",
    "QListWidget",
    "QMainWindow",
    "QMenu",
    "QMenuBar",
    "QMessageBox",
    "QPlainTextEdit",
    "QProgressBar",
    "QPushButton",
    "QRadioButton",
    "QScrollArea",
    "QScrollBar",
    "QSpinBox",
    "QSplitter",
    "QStackedWidget",
    "QStatusBar",
    "QStyledItemDelegate",
    "QStyle",
    "QStyleFactory",
    "QTabBar",
    "QTabWidget",
    "QTableView",
    "QTableWidget",
    "QTextBrowser",
    "QTextEdit",
    "QToolBar",
    "QToolButton",
    "QToolTip",
    "QTreeView",
    "QTreeWidget",
    "QVBoxLayout",
    "QWidget",
}


def normalize_path(rel_path: str) -> str:
    return rel_path.replace("\\", "/").lstrip("./")


def is_cpp_file(rel_path: str) -> bool:
    rel_path = normalize_path(rel_path)
    parts = rel_path.split("/")
    if any(part in EXCLUDED_DIRS for part in parts[:-1]):
        return False
    return pathlib.Path(rel_path).suffix.lower() in CPP_EXTS


def layer_for_file(rel_path: str) -> str | None:
    rel_path = normalize_path(rel_path)
    if rel_path.startswith("src/sql/") or rel_path.startswith("include/quesail/sql/"):
        return "sql"
    if rel_path.startswith("include/quesail/"):
        return "public_header"
    if rel_path.startswith("src/core/") or rel_path.startswith("src/drivers/"):
        return "core_backend"
    return None


def is_qt_widget_include(header: str) -> bool:
    base = header.rsplit("/", 1)[-1]
    if header.startswith("QtWidgets/") or base in QT_WIDGET_EXACT:
        return True
    return False


def strip_line_comments_state(lines: list[str]) -> list[tuple[int, str, bool]]:
    """Return (lineno, text, inside_block_comment_only) to skip block-commented examples."""
    result: list[tuple[int, str, bool]] = []
    in_block = False
    for idx, line in enumerate(lines, start=1):
        stripped = line.lstrip()
        if in_block:
            end_pos = line.find("*/")
            if end_pos >= 0:
                in_block = False
            result.append((idx, line, True))
            continue
        if stripped.startswith("/*"):
            if "*/" not in stripped[2:]:
                in_block = True
            result.append((idx, line, True))
            continue
        result.append((idx, line, False))
    return result


def sql_sublayer(rel_path: str) -> str | None:
    norm = normalize_path(rel_path)
    name = norm.rsplit("/", 1)[-1]
    ide_sources = {
        "completion.cpp", "completion_driver.cpp", "completion_recovery_scopes.cpp", "completion_clauses.cpp", "completion_dialects.cpp",
        "completion_ddl.cpp", "completion_cst_providers.cpp",
        "completion_cst_context.cpp", "completion_scoring.cpp",
        "completion_dialect_tables.cpp", "completion_provider_columns.cpp",
        "completion_provider_scope_symbols.cpp", "completion_provider_olap_dialects.cpp",
        "completion_provider_query_grammar.cpp", "completion_provider_enterprise_dialects.cpp",
        "completion_provider_ddl_table.cpp", "completion_provider_ddl_admin.cpp",
        "completion_provider_registry.cpp", "completion_builtin_providers.cpp",
        "completion_provider_expected_type.cpp",
        "scope_resolver.cpp", "scope_resolver_cst_recovery.cpp",
        "completion_contributors.cpp",
        "completion_builtin_contributors.cpp",
        "outline.cpp", "outline_procedural.cpp", "signature_help.cpp", "symbol_info.cpp", "symbol_info_routine.cpp", "symbol_info_rename.cpp", "symbol_graph.cpp",
        "quick_fix.cpp", "workspace_index.cpp", "workspace_index_parallel.cpp", "persistent_lineage_index.cpp", "refactoring_migration.cpp",
        "refactoring_engine.cpp", "refactoring_query_transforms.cpp", "format_style.cpp",
        "format_style_config.cpp",
        "cst_formatter_tokens.cpp", "cst_formatter_doc.cpp", "cst_formatter_tree.cpp", "cst_formatter.cpp", "cst_formatter_postprocess.cpp", "cst_formatter_recovery.cpp", "cst_formatter_layout.cpp",
        "cst_formatter_driver.cpp", "cst_formatter_range.cpp", "cst_editor.cpp",
        "formatter_v16.cpp", "ide_v16_intellisense.cpp",
    }
    ide_headers = {
        "completion.hpp", "completion_internal.hpp",
        "completion_contributors.hpp", "completion_dialect_state.hpp",
        "completion_cst_context.hpp", "completion_scoring.hpp",
        "completion_dialect_tables.hpp", "completion_provider.hpp",
        "scope_resolver.hpp", "scope_resolver_cst_recovery.hpp", "outline.hpp", "outline_internal.hpp",
        "signature_help.hpp", "symbol_info.hpp", "symbol_info_internal.hpp", "symbol_graph.hpp",
        "quick_fix.hpp", "workspace_index.hpp", "persistent_lineage_index.hpp", "refactoring_engine.hpp",
        "refactoring_migration.hpp", "formatter.hpp", "format_style.hpp",
        "cst_formatter_internal.hpp", "cst_formatter_tokens.hpp", "cst_formatter_doc.hpp", "cst_formatter_tree.hpp", "cst_formatter_postprocess.hpp", "cst_formatter_recovery.hpp",
        "formatter_v16.hpp", "ide_v16_intellisense.hpp",
    }
    if norm.startswith("src/sql/optimizer/") or norm.startswith("include/quesail/sql/optimizer/"):
        ir_names = {
            "rex.hpp", "rex.cpp",
            "rex_algebra.hpp", "rex_algebra.cpp",
            "rex_equivalence.hpp", "rex_equivalence.cpp",
            "rex_lowering.hpp", "rex_lowering.cpp",
            "rex_semantic.hpp", "rex_semantic.cpp",
            "rex_dialect_render.hpp", "rex_dialect_render.cpp",
            "rex_model_bridge.hpp", "rex_model_bridge.cpp",
            "dialect_spec.hpp", "dialect_spec.cpp",
            "dialect_policy.hpp", "dialect_policy.cpp",
            "ir_flat_render.hpp", "ir_flat_render.cpp",
            "ir_rel_to_sql.hpp", "ir_rel_to_sql.cpp",
            "ir_rel_to_sql_advanced.hpp", "ir_rel_to_sql_advanced.cpp",
            "ir_rel_to_sql_canonical.hpp", "ir_rel_to_sql_canonical_expr.cpp",
            "ir_rel_to_sql_canonical_ops.cpp",
            "ir_model_helpers.cpp",
            "cst_to_rel.hpp", "cst_to_rel.cpp",
            "cst_to_rel_internal.hpp", "cst_to_rel_expr.cpp",
        }
        if name in ir_names:
            return "sql_ir"
        return "sql_optimizer_or_lint"
    sema_prefixes = (
        "model", "semantic", "grouping", "type_inference", "conversion", "refinement_type",
        "schema_migration_pipeline", "printer", "dump", "routine",
        "script_context", "incremental", "sqlserver_dynamic", "sqlserver_control_flow",
        "compile_driver", "embedded_sql_literal_check", "sema_dialect_checks",
        "postgres_distinct_on", "procedural_portable", "procedural_advanced",
        "query_inspection",
        "formatter_ast_hints",
        "ide_outline_bridge",
        "ide_routine_bridge",
        "procedural_cfg",
        "procedural_flow_view",
        "procedural_rvsdg",
    )
    if norm.startswith("src/sql/compiler/") or norm.startswith("include/quesail/sql/compiler/"):
        if name in ide_sources or name in ide_headers:
            return "sql_ide"
        if name.endswith(".cpp") and name.startswith(sema_prefixes):
            return "sql_sema"
        if name in {
            "conversion.hpp", "conversion_matrix.hpp", "schema_migration_pipeline.hpp",
            "script_context.hpp", "incremental_script_cache.hpp", "conversion_internal.hpp", "conversion_canonical.hpp",
            "conversion_helpers_internal.hpp", "conversion_dialect_rules.hpp", "model_internal.hpp", "printer_internal.hpp", "printer_ddl_internal.hpp",
            "dump_internal.hpp", "dump_ddl_internal.hpp", "routine_internal.hpp", "type_inference_internal.hpp",
            "script_context_internal.hpp", "script_context_observe_internal.hpp", "sqlserver_dynamic.hpp", "sqlserver_control_flow.hpp",
            "procedural_portable_converter.hpp", "procedural_rvsdg.hpp",
            "procedural_taint_ai.hpp", "procedural_deep_lowering.hpp",
            "overlay_catalog.hpp", "semistructured_fd_analysis.hpp", "query_inspection.hpp",
            "formatter_ast_hints.hpp",
            "ide_outline_bridge.hpp",
            "ide_routine_bridge.hpp",
            "procedural_flow_view.hpp",
        }:
            return "sql_sema"
        return "sql_syntax"
    if norm.startswith("include/quesail/sql/cst/"):
        if name in {"formatter.hpp", "editor.hpp"}:
            return "sql_ide"
        return "sql_syntax"
    return None


def check_file_content(rel_path: str, data: bytes) -> list[str]:
    layer = layer_for_file(rel_path)
    if layer is None:
        return []
    sublayer = sql_sublayer(rel_path)
    text = data.decode("utf-8", errors="replace")
    violations: list[str] = []

    norm_rel = normalize_path(rel_path)
    base_name = norm_rel.rsplit("/", 1)[-1]
    if norm_rel.startswith("src/sql/compiler/completion/") and base_name.endswith((".cpp", ".hpp")):
        for lineno, raw_line, in_block_comment in strip_line_comments_state(text.splitlines()):
            if in_block_comment:
                continue
            code = raw_line.split("//", 1)[0]
            if "Dialect::" in code:
                violations.append(
                    f"  {rel_path}:{lineno}: completion files must not branch on Dialect:: directly; use DialectCompletionPack / completionDialectTraits"
                )
    dialect_traits_locked_files = {
        "src/sql/compiler/parser/types.cpp",
        "src/sql/compiler/sema/type_inference.cpp",
        "src/sql/compiler/sema/type_inference_calls.cpp",
        "src/sql/compiler/sema/type_inference_rules.cpp",
        "src/sql/compiler/conversion/conversion.cpp",
        "src/sql/compiler/conversion/conversion_dialect_rules.cpp",
        "src/sql/compiler/conversion/conversion_helpers.cpp",
        "src/sql/compiler/conversion/conversion_matrix.cpp",
        "src/sql/compiler/conversion/conversion_script.cpp",
        "src/sql/compiler/parser/parser.cpp",
        "src/sql/compiler/parser/parser_clauses.cpp",
        "src/sql/compiler/parser/parser_dialect_bridge.cpp",
        "src/sql/compiler/lexer/lexer.cpp",
        "src/sql/compiler/parser/dml.cpp",
        "src/sql/compiler/parser/ddl.cpp",
        "src/sql/compiler/parser/ddl_table_options.cpp",
        "src/sql/compiler/parser/ddl_alter_index.cpp",
        "src/sql/compiler/parser/query_extensions.cpp",
        "src/sql/compiler/routine/routine.cpp",
        "src/sql/compiler/routine/routine_blocks.cpp",
        "src/sql/compiler/routine/routine_blocks_control.cpp",
        "src/sql/compiler/routine/routine_printer.cpp",
        "src/sql/compiler/printer/printer.cpp",
        "src/sql/compiler/printer/printer_ddl.cpp",
        "src/sql/compiler/printer/printer_ddl_table.cpp",
        "src/sql/compiler/printer/printer_ddl_alter.cpp",
        "src/sql/compiler/printer/printer_ddl_internal.hpp",
        "src/sql/compiler/printer/printer_ddl_objects.cpp",
        "src/sql/compiler/printer/printer_query.cpp",
        "src/sql/compiler/printer/printer_expr.cpp",
        "src/sql/compiler/formatter/cst_formatter_layout.cpp",
        "src/sql/compiler/formatter/cst_formatter_tokens.cpp",
        "src/sql/compiler/formatter/cst_formatter_tree.cpp",
        "src/sql/optimizer/memo_rules.cpp",
        "src/sql/compiler/sema/semantic.cpp",
        "src/sql/compiler/sema/semantic_checks.cpp",
        "src/sql/compiler/sema/routine_semantic.cpp",
        "src/sql/compiler/sema/routine_semantic_checks.cpp",
        "src/sql/compiler/model/model.cpp",
        "src/sql/compiler/model/model_expr.cpp",
        "src/sql/compiler/model/model_select.cpp",
        "src/sql/compiler/model/model_select_clauses.cpp",
        "src/sql/compiler/model/model_select_commands.cpp",
        "src/sql/compiler/model/model_dml_ddl.cpp",
        "src/sql/compiler/model/model_ddl_lowering.cpp",
        "src/sql/compiler/sema/script_context.cpp",
        "src/sql/compiler/sema/script_context_cache.cpp",
        "src/sql/compiler/sema/script_context_observe.cpp",
        "src/sql/compiler/sema/script_context_observe_ddl.cpp",
        "src/sql/compiler/conversion/conversion_ddl_rewrite.cpp",
        "src/sql/compiler/parser/transaction.cpp",
        "src/sql/compiler/dialects/ext/temporal.cpp",
    }
    if norm_rel in dialect_traits_locked_files:
        for lineno, raw_line, in_block_comment in strip_line_comments_state(text.splitlines()):
            if in_block_comment:
                continue
            code = raw_line.split("//", 1)[0]
            if "Dialect::" in code:
                violations.append(
                    f"  {rel_path}:{lineno}: frontend file must not branch on Dialect:: directly; use dialect_capability_traits"
                )
    if (
        norm_rel.startswith(("include/quesail/sql/optimizer/", "src/sql/optimizer/"))
        and base_name.endswith((".cpp", ".hpp"))
    ):
        for lineno, raw_line, in_block_comment in strip_line_comments_state(text.splitlines()):
            if in_block_comment:
                continue
            code = raw_line.split("//", 1)[0]
            if "class PlanRenderer" in code:
                violations.append(
                    f"  {rel_path}:{lineno}: PlanRenderer is retired; use CanonicalRelSqlRenderer / renderUnifiedRelSql"
                )
    rex_bridge_impl_files = {
        "src/sql/optimizer/rex_model_bridge.cpp",
        "src/sql/optimizer/rex_semantic.cpp",
    }
    rex_bridge_call_re = re.compile(r"\b(rexModelExpr|rexTryModelExpr|rexQueryId|rexExprId)\b")
    if (
        norm_rel.startswith("src/sql/optimizer/")
        and base_name.endswith(".cpp")
        and norm_rel not in rex_bridge_impl_files
    ):
        for lineno, raw_line, in_block_comment in strip_line_comments_state(text.splitlines()):
            if in_block_comment:
                continue
            code = raw_line.split("//", 1)[0]
            if rex_bridge_call_re.search(code):
                violations.append(
                    f"  {rel_path}:{lineno}: optimizer .cpp must not call rexModelExpr/rexTryModelExpr/rexQueryId/rexExprId directly; use rex_semantic.hpp"
                )
    optimizer_model_ref_boundary = {
        "include/quesail/sql/optimizer/rex.hpp",
        "include/quesail/sql/optimizer/rex_dialect_render.hpp",
        "include/quesail/sql/optimizer/rex_ir_helpers.hpp",
        "include/quesail/sql/optimizer/rex_lowering.hpp",
        "src/sql/optimizer/ir_model_helpers.cpp",
        "src/sql/optimizer/rex.cpp",
        "src/sql/optimizer/rex_dialect_render.cpp",
        "src/sql/optimizer/rex_lowering.cpp",
        "src/sql/optimizer/rex_model_bridge.cpp",
    }
    if (
        norm_rel.startswith(("include/quesail/sql/optimizer/", "src/sql/optimizer/"))
        and base_name.endswith((".cpp", ".hpp"))
        and norm_rel not in optimizer_model_ref_boundary
    ):
        for lineno, raw_line, in_block_comment in strip_line_comments_state(text.splitlines()):
            if in_block_comment:
                continue
            code = raw_line.split("//", 1)[0]
            if "ExpressionRef" in code or "modelExpression" in code:
                violations.append(
                    f"  {rel_path}:{lineno}: pure-Rex optimizer file must not reference ExpressionRef or modelExpression"
                )

    pure_ir_isolated_headers = {
        "include/quesail/sql/compiler/catalog.hpp",
        "include/quesail/sql/compiler/model_ir.hpp",
        "include/quesail/sql/compiler/ir_schema.hpp",
        "include/quesail/sql/compiler/ir_statement_types.hpp",
        "include/quesail/sql/compiler/ir_expr_dialects.hpp",
        "include/quesail/sql/compiler/ast_expr.hpp",
        "include/quesail/sql/optimizer/optimizer.hpp",
        "include/quesail/sql/optimizer/rex.hpp",
        "include/quesail/sql/optimizer/interpreter.hpp",
        "include/quesail/sql/optimizer/cst_to_rel.hpp",
    }
    forbidden_legacy_inc = {
        "legacy_ast_context.hpp",
        "legacy_ast_expr.hpp",
        "ast_stmt.hpp",
        "ast_stmt_root.hpp",
        "compiler.hpp",
    }

    for lineno, raw_line, in_block_comment in strip_line_comments_state(text.splitlines()):
        if in_block_comment:
            continue
        m = INCLUDE_RE.match(raw_line)
        if not m:
            continue
        allow = ALLOW_RE.search(raw_line)
        if allow and allow.group(1).strip():
            continue

        header = m.group(2).replace("\\", "/")
        base = header.rsplit("/", 1)[-1]

        if norm_rel in pure_ir_isolated_headers and base in forbidden_legacy_inc:
            violations.append(
                f"  {rel_path}:{lineno}: pure-IR header must not include legacy AST/compiler header ({header})"
            )

        if layer == "sql":
            if QT_ANY_RE.match(base) or header.startswith("Qt"):
                violations.append(
                    f"  {rel_path}:{lineno}: SQL layer must remain Qt-independent (#include <{header}>)"
                )
            elif header == "quesail/i18n.hpp" or base == "i18n.hpp":
                violations.append(
                    f"  {rel_path}:{lineno}: SQL layer must not include Qt i18n helper ({header})"
                )
            elif "apps/desktop/" in header:
                violations.append(
                    f"  {rel_path}:{lineno}: SQL layer must not include desktop UI header ({header})"
                )
            elif sublayer is not None and (header.startswith("quesail/sql/lsp/") or "/lsp/" in header):
                violations.append(
                    f"  {rel_path}:{lineno}: IR/Optimizer/Lint/IDE/Frontend layer must not depend on LSP ({header})"
                )
            elif sublayer in {"sql_syntax", "sql_sema"} and (
                header.startswith("quesail/sql/optimizer/")
                or "/optimizer/" in header
                or base in {
                    "completion.hpp", "completion_dialect_tables.hpp",
                    "scope_resolver.hpp", "scope_resolver_cst_recovery.hpp", "outline.hpp", "outline_internal.hpp",
                    "signature_help.hpp", "symbol_info.hpp", "symbol_info_internal.hpp", "symbol_graph.hpp",
                    "quick_fix.hpp", "workspace_index.hpp", "persistent_lineage_index.hpp", "refactoring_engine.hpp",
                    "refactoring_migration.hpp", "formatter.hpp", "format_style.hpp",
        "cst_formatter_internal.hpp", "cst_formatter_tokens.hpp", "cst_formatter_doc.hpp", "cst_formatter_tree.hpp", "cst_formatter_postprocess.hpp", "cst_formatter_recovery.hpp",
                }
                or header in {"quesail/sql/cst/formatter.hpp", "quesail/sql/cst/editor.hpp"}
            ):
                violations.append(
                    f"  {rel_path}:{lineno}: SQL syntax/sema layer must not depend on IDE or Optimizer ({header})"
                )
            elif sublayer == "sql_syntax" and base in {
                "conversion.hpp", "conversion_matrix.hpp", "schema_migration_pipeline.hpp",
                "script_context.hpp", "incremental_script_cache.hpp", "conversion_internal.hpp", "conversion_canonical.hpp",
                "conversion_helpers_internal.hpp", "conversion_dialect_rules.hpp", "model_internal.hpp", "printer_internal.hpp", "printer_ddl_internal.hpp",
                "dump_internal.hpp", "dump_ddl_internal.hpp", "routine_internal.hpp", "type_inference_internal.hpp",
                "script_context_internal.hpp", "script_context_observe_internal.hpp", "sqlserver_dynamic.hpp", "sqlserver_control_flow.hpp",
            "procedural_portable_converter.hpp",
            "procedural_rvsdg.hpp",
            }:
                violations.append(
                    f"  {rel_path}:{lineno}: SQL syntax layer must not depend on Sema header ({header})"
                )
            elif sublayer == "sql_ir" and (
                base in {
                    "lint.hpp",
                    "compilation_cache.hpp",
                    "query_graph.hpp",
                    "procedural_flow.hpp",
                    "completion.hpp", "scope_resolver.hpp", "outline.hpp",
                    "signature_help.hpp", "symbol_info.hpp", "symbol_info_internal.hpp", "symbol_graph.hpp",
                    "quick_fix.hpp", "workspace_index.hpp", "persistent_lineage_index.hpp", "refactoring_engine.hpp",
                    "refactoring_migration.hpp", "formatter.hpp", "format_style.hpp",
        "cst_formatter_internal.hpp", "cst_formatter_tokens.hpp", "cst_formatter_doc.hpp", "cst_formatter_tree.hpp", "cst_formatter_postprocess.hpp", "cst_formatter_recovery.hpp",
                }
                or header in {"quesail/sql/cst/formatter.hpp", "quesail/sql/cst/editor.hpp"}
            ):
                violations.append(
                    f"  {rel_path}:{lineno}: IR layer must not depend on upper IDE/Lint/Cache/CFG header ({header})"
                )
        elif layer == "public_header":
            if "apps/desktop/" in header or header.startswith("src/") or "/src/" in header:
                violations.append(
                    f"  {rel_path}:{lineno}: public header must not include internal or UI path ({header})"
                )
            elif is_qt_widget_include(header):
                violations.append(
                    f"  {rel_path}:{lineno}: core public header must not include Qt Widgets UI ({header})"
                )
        elif layer == "core_backend":
            if "apps/desktop/" in header:
                violations.append(
                    f"  {rel_path}:{lineno}: core/driver backend must not include desktop UI header ({header})"
                )
            elif is_qt_widget_include(header):
                violations.append(
                    f"  {rel_path}:{lineno}: core/driver backend must not depend on Qt Widgets UI ({header})"
                )

    return violations


def run_git(args: list[str], *, text: bool = True, check: bool = True) -> str | bytes:
    proc = subprocess.run(
        ["git", *args],
        cwd=ROOT,
        capture_output=True,
        text=text,
        check=False,
    )
    if check and proc.returncode != 0:
        err = proc.stderr if isinstance(proc.stderr, str) else proc.stderr.decode("utf-8", errors="replace")
        raise RuntimeError(f"git {' '.join(args)} failed ({proc.returncode}): {err.strip()}")
    return proc.stdout


def git_ref_exists(ref: str) -> bool:
    proc = subprocess.run(
        ["git", "rev-parse", "--verify", "--quiet", ref],
        cwd=ROOT,
        capture_output=True,
        check=False,
    )
    return proc.returncode == 0


def read_git_blob(spec: str) -> bytes | None:
    proc = subprocess.run(["git", "show", spec], cwd=ROOT, capture_output=True, check=False)
    return proc.stdout if proc.returncode == 0 else None


def collect_files(mode: str, base: str | None) -> list[str]:
    if mode == "staged":
        raw = run_git(["diff", "--cached", "--name-only", "--diff-filter=ACMR", "-z"], text=False)
        assert isinstance(raw, bytes)
        return sorted(
            normalize_path(p.decode("utf-8", errors="surrogateescape"))
            for p in raw.split(b"\x00")
            if p and is_cpp_file(p.decode("utf-8", errors="surrogateescape"))
        )
    if mode == "diff":
        changed: set[str] = set()
        if base or git_ref_exists("HEAD"):
            target = base if base else "HEAD"
            raw = run_git(["diff", "--name-only", "--diff-filter=ACMR", "-z", target], text=False)
            assert isinstance(raw, bytes)
            for p in raw.split(b"\x00"):
                if p:
                    s = normalize_path(p.decode("utf-8", errors="surrogateescape"))
                    if is_cpp_file(s):
                        changed.add(s)
        untracked = run_git(["ls-files", "--others", "--exclude-standard", "-z"], text=False)
        assert isinstance(untracked, bytes)
        for p in untracked.split(b"\x00"):
            if p:
                s = normalize_path(p.decode("utf-8", errors="surrogateescape"))
                if is_cpp_file(s):
                    changed.add(s)
        if changed:
            return sorted(changed)
    all_raw = run_git(["ls-files", "-z"], text=False)
    assert isinstance(all_raw, bytes)
    files = {
        normalize_path(p.decode("utf-8", errors="surrogateescape"))
        for p in all_raw.split(b"\x00")
        if p and is_cpp_file(p.decode("utf-8", errors="surrogateescape"))
    }
    if mode == "all":
        untracked = run_git(["ls-files", "--others", "--exclude-standard", "-z"], text=False)
        assert isinstance(untracked, bytes)
        for p in untracked.split(b"\x00"):
            if p:
                s = normalize_path(p.decode("utf-8", errors="surrogateescape"))
                if is_cpp_file(s):
                    files.add(s)
    return sorted(files)


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify Quesail C/C++ layer and dependency boundaries.")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--staged", action="store_true", help="Inspect staged files only.")
    group.add_argument("--diff", nargs="?", const="", default=None, metavar="BASE",
                       help="Inspect files changed vs BASE (default HEAD), or all tracked files when clean.")
    group.add_argument("--all", action="store_true", help="Inspect all tracked and untracked C/C++ files.")
    args = parser.parse_args()

    mode = "staged" if args.staged else ("all" if args.all else "diff")
    diff_base = args.diff if args.diff else None
    files = collect_files(mode, diff_base)

    violations: list[str] = []
    inspected = 0
    for path in files:
        if layer_for_file(path) is None:
            continue
        if mode == "staged":
            data = read_git_blob(f":{path}")
        else:
            abs_path = ROOT / path
            data = abs_path.read_bytes() if abs_path.is_file() else None
        if data is None:
            continue
        inspected += 1
        violations.extend(check_file_content(path, data))

    if violations:
        print("Architecture boundary check failed:", file=sys.stderr)
        for v in violations:
            print(v, file=sys.stderr)
        return 1

    print(f"Architecture boundary check passed ({inspected} layered file(s) inspected, 0 violations).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
