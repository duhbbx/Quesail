#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Validates and generates 4-in-1 C++17 descriptor tables from dialect_ast_schema.json."""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from typing import Any, Dict, List, Set

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_SCHEMA = ROOT / "src/sql/compiler/dialects/dialect_ast_schema.json"

IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
ALLOWED_SLOT_TYPES = {
    "qualified_name",
    "identifier",
    "string_literal",
    "expr_or_literal",
    "option_list",
    "name_list",
    "keyword_sequence",
    "bool",
}
ALLOWED_PATTERN_OPS = {"kw", "sym", "opt_kw", "slot", "opt_kv", "opt_tail"}
OP_KIND_ENUM = {
    "kw": "Keyword",
    "sym": "Symbol",
    "opt_kw": "OptionalKeyword",
    "slot": "Slot",
    "opt_kv": "OptionalKeywordValue",
    "opt_tail": "OptionalTail",
}


def validate_schema(data: Dict[str, Any]) -> List[str]:
    errors: List[str] = []
    if data.get("schemaVersion") != 1:
        errors.append("schemaVersion must equal 1")
    stmts = data.get("statements")
    if not isinstance(stmts, list) or not stmts:
        return ["'statements' must be a non-empty array"]

    seen_names: Set[str] = set()
    seen_tags: Set[str] = set()
    for idx, st in enumerate(stmts):
        if not isinstance(st, dict):
            errors.append(f"statements[{idx}] must be an object")
            continue
        name = st.get("name", "")
        tag = st.get("dumpTag", "")
        kws = st.get("keywords")
        slots = st.get("slots")
        if not isinstance(name, str) or not IDENT_RE.match(name):
            errors.append(f"statements[{idx}]: invalid identifier name '{name}'")
        elif name in seen_names:
            errors.append(f"statements[{idx}]: duplicate statement name '{name}'")
        seen_names.add(name)

        if not isinstance(tag, str) or not IDENT_RE.match(tag):
            errors.append(f"statements[{idx}]: invalid dumpTag '{tag}'")
        elif tag in seen_tags:
            errors.append(f"statements[{idx}]: duplicate dumpTag '{tag}'")
        seen_tags.add(tag)

        if not isinstance(kws, list) or not kws or not all(isinstance(k, str) and k for k in kws):
            errors.append(f"statements[{idx}] ({name}): keywords must be a non-empty string array")

        if not isinstance(slots, list) or not slots:
            errors.append(f"statements[{idx}] ({name}): slots must be a non-empty array")
            continue
        seen_slots: Set[str] = set()
        for sidx, sl in enumerate(slots):
            sname = sl.get("name", "")
            stype = sl.get("type", "")
            if not isinstance(sname, str) or not IDENT_RE.match(sname):
                errors.append(f"{name}.slots[{sidx}]: invalid slot name '{sname}'")
            elif sname in seen_slots:
                errors.append(f"{name}.slots[{sidx}]: duplicate slot name '{sname}'")
            seen_slots.add(sname)
            if stype not in ALLOWED_SLOT_TYPES:
                errors.append(f"{name}.slots[{sidx}] ({sname}): unsupported slot type '{stype}'")
            if not isinstance(sl.get("optional"), bool):
                errors.append(f"{name}.slots[{sidx}] ({sname}): optional must be boolean")

        pattern = st.get("pattern")
        if pattern is not None:
            if not isinstance(pattern, list) or not pattern:
                errors.append(f"{name}.pattern must be a non-empty array when present")
            else:
                for pidx, op in enumerate(pattern):
                    if not isinstance(op, dict):
                        errors.append(f"{name}.pattern[{pidx}] must be an object")
                        continue
                    kind = op.get("op", "")
                    if kind not in ALLOWED_PATTERN_OPS:
                        errors.append(f"{name}.pattern[{pidx}]: unsupported op '{kind}'")
                        continue
                    if kind in ("kw", "sym", "opt_kw"):
                        if not isinstance(op.get("value"), str) or not op["value"]:
                            errors.append(f"{name}.pattern[{pidx}] ({kind}): missing 'value'")
                    if kind in ("opt_kv", "opt_tail"):
                        if not isinstance(op.get("kw"), str) or not op["kw"]:
                            errors.append(f"{name}.pattern[{pidx}] ({kind}): missing 'kw'")
                    if kind in ("opt_kw", "slot", "opt_kv", "opt_tail"):
                        ref_slot = op.get("slot", "")
                        if ref_slot not in seen_slots:
                            errors.append(f"{name}.pattern[{pidx}] ({kind}): unknown slot '{ref_slot}'")
    return errors


def _cpp_str(val: str) -> str:
    return '"' + val.replace("\\", "\\\\").replace('"', '\\"') + '"'


def emit_cpp_header(data: Dict[str, Any]) -> str:
    slots_flat: List[Dict[str, Any]] = []
    keywords_flat: List[str] = []
    pattern_flat: List[Dict[str, str]] = []
    stmt_rows: List[str] = []
    for st in data["statements"]:
        slot_offset = len(slots_flat)
        slots = st["slots"]
        slots_flat.extend(slots)
        kw_offset = len(keywords_flat)
        kws = st["keywords"]
        keywords_flat.extend(kws)
        pat_offset = len(pattern_flat)
        pats = st.get("pattern", [])
        for op in pats:
            kind = op["op"]
            kw_or_val = op.get("value", op.get("kw", ""))
            slot_name = op.get("slot", "")
            pattern_flat.append({
                "kind": OP_KIND_ENUM[kind],
                "keyword": kw_or_val,
                "slot": slot_name,
            })
        stmt_rows.append(
            f'    {{"{st["name"]}", "{st.get("kind", "generic")}", "{st["dumpTag"]}", '
            f'{slot_offset}, {len(slots)}, {kw_offset}, {len(kws)}, {pat_offset}, {len(pats)}}},'
        )

    lines = [
        "// SPDX-License-Identifier: Apache-2.0",
        "// AUTO-GENERATED by scripts/gen-dialect-ast-schema.py. DO NOT EDIT.",
        "#pragma once",
        "#include <array>",
        "#include <cstddef>",
        "#include <cstdint>",
        "#include <string_view>",
        "",
        "namespace quesail::sql::compiler::schema_gen {",
        "",
        "enum class SchemaPatternOpKind : std::uint8_t {",
        "  Keyword = 0,",
        "  Symbol = 1,",
        "  OptionalKeyword = 2,",
        "  Slot = 3,",
        "  OptionalKeywordValue = 4,",
        "  OptionalTail = 5,",
        "};",
        "",
        "struct DialectAstPatternOp {",
        "  SchemaPatternOpKind kind;",
        "  std::string_view keyword;",
        "  std::string_view slot;",
        "};",
        "",
        "struct DialectAstSlotDescriptor {",
        "  std::string_view name;",
        "  std::string_view type;",
        "  bool optional;",
        "};",
        "",
        "struct DialectAstStatementDescriptor {",
        "  std::string_view name;",
        "  std::string_view kind;",
        "  std::string_view dumpTag;",
        "  std::size_t slotOffset;",
        "  std::size_t slotCount;",
        "  std::size_t keywordOffset;",
        "  std::size_t keywordCount;",
        "  std::size_t patternOffset;",
        "  std::size_t patternCount;",
        "};",
        "",
        f"inline constexpr std::array<DialectAstSlotDescriptor, {len(slots_flat)}> kDialectAstSlots = {{{{",
    ]
    for sl in slots_flat:
        opt_lit = "true" if sl["optional"] else "false"
        lines.append(f'    {{"{sl["name"]}", "{sl["type"]}", {opt_lit}}},')
    lines.extend([
        "}};",
        "",
        f"inline constexpr std::array<std::string_view, {len(keywords_flat)}> kDialectAstKeywords = {{{{",
    ])
    for kw in keywords_flat:
        lines.append(f'    "{kw}",')
    lines.extend([
        "}};",
        "",
        f"inline constexpr std::array<DialectAstPatternOp, {len(pattern_flat)}> kDialectAstPatternOps = {{{{",
    ])
    for op in pattern_flat:
        lines.append(
            f'    {{SchemaPatternOpKind::{op["kind"]}, {_cpp_str(op["keyword"])}, {_cpp_str(op["slot"])}}},'
        )
    lines.extend([
        "}};",
        "",
        f"inline constexpr std::array<DialectAstStatementDescriptor, {len(stmt_rows)}> kDialectAstStatements = {{{{",
        *stmt_rows,
        "}};",
        "",
        "inline constexpr const DialectAstStatementDescriptor *findDialectAstStatement(std::string_view nameOrTag) noexcept {",
        "  for (std::size_t i = 0; i < kDialectAstStatements.size(); ++i) {",
        "    if (kDialectAstStatements[i].name == nameOrTag || kDialectAstStatements[i].dumpTag == nameOrTag) {",
        "      return &kDialectAstStatements[i];",
        "    }",
        "  }",
        "  return nullptr;",
        "}",
        "",
        "} // namespace quesail::sql::compiler::schema_gen",
        "",
    ])
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--schema", type=Path, default=DEFAULT_SCHEMA)
    parser.add_argument("--check", action="store_true", help="Validate schema without writing files.")
    parser.add_argument("--emit-header", type=Path, help="Write generated C++17 descriptor header.")
    args = parser.parse_args()

    data = json.loads(args.schema.read_text(encoding="utf-8"))
    errors = validate_schema(data)
    if errors:
        for e in errors:
            print(f"ERROR: {e}", file=sys.stderr)
        return 1

    header = emit_cpp_header(data)
    if args.emit_header:
        args.emit_header.parent.mkdir(parents=True, exist_ok=True)
        args.emit_header.write_text(header, encoding="utf-8")
        print(f"Generated {args.emit_header} ({len(data['statements'])} descriptors).")
    else:
        print(f"DialectAst schema OK: {len(data['statements'])} statement descriptors validated.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
