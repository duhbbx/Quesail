#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Quesail Contributors
"""Read-only burn-down progress report for the Pure-CST Academic Green-Tree rewrite."""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
COMPILER_DIR = ROOT / "src" / "sql" / "compiler"
INCLUDE_DIR = ROOT / "include" / "quesail" / "sql"
SYNTAX_TREE_HPP = INCLUDE_DIR / "cst" / "syntax_tree.hpp"

CPP_EXTS = {".cpp", ".cc", ".cxx", ".hpp", ".h"}

ARENA_FILE_RE = re.compile(r"\b(?:ParseArena|parse_arena\.hpp|parseArena_)\b")
CST_HOOK_RE = re.compile(r"\bCstSpanGuard\b|\brecordSpan\s*\(")
MODEL_LEGACY_RE = re.compile(
    r"\b(?:SelectStatement|TableSource|DdlSyntax|DmlSyntax|requireParseArena|syntaxIdent|syntaxExpr|syntaxQuery)\b"
    r"|\bconst\s+Expr\s*[&*]"
)
DUMP_OUTLINE_RE = re.compile(r"\b(?:requireParseArena|tryParseArena|parseArena_|outlineAst[A-Za-z0-9_]*)\b")
KIND_MACRO_RE = re.compile(r"^\s*X\(\s*([A-Za-z0-9_]+)\s*,", re.MULTILINE)


def read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def main() -> int:
    syntax_kinds = 0
    if SYNTAX_TREE_HPP.is_file():
        syntax_kinds = len(KIND_MACRO_RE.findall(read_text(SYNTAX_TREE_HPP)))

    cst_hook_sites = 0
    cst_hook_files = 0
    arena_files: list[str] = []
    model_legacy_refs = 0
    model_files = 0
    dump_outline_refs = 0

    for base in (COMPILER_DIR, INCLUDE_DIR):
        if not base.is_dir():
            continue
        for p in sorted(base.rglob("*")):
            if not p.is_file() or p.suffix.lower() not in CPP_EXTS:
                continue
            rel = p.relative_to(ROOT).as_posix()
            text = read_text(p)

            if base == COMPILER_DIR:
                hooks = len(CST_HOOK_RE.findall(text))
                if hooks:
                    cst_hook_sites += hooks
                    cst_hook_files += 1

            if ARENA_FILE_RE.search(text):
                arena_files.append(rel)

            name = p.name
            if base == COMPILER_DIR and name.startswith("model") and name.endswith((".cpp", ".hpp")):
                model_files += 1
                model_legacy_refs += len(MODEL_LEGACY_RE.findall(text))

            if base == COMPILER_DIR and (
                name.startswith("dump") or name in {"outline.cpp", "ide_outline_bridge.cpp"}
            ):
                dump_outline_refs += len(DUMP_OUTLINE_RE.findall(text))

    print("=== Pure-CST Rewrite Progress (Burn-Down) ===")
    print(f"  SyntaxKind entries (target >= 280):   {syntax_kinds}")
    print(f"  CST span/recordSpan sites:            {cst_hook_sites} across {cst_hook_files} file(s)")
    print(f"  Files referencing ParseArena (t -> 0): {len(arena_files)}")
    print(f"  model* legacy syntax refs (t -> 0):   {model_legacy_refs} across {model_files} file(s)")
    print(f"  dump/outline arena+bridge (t -> 0):   {dump_outline_refs}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
