#!/usr/bin/env python3
"""Verify QueryLimits bounds stay consistent between C++, Bridge.java, and call sites."""

import ast
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
TYPES_HPP = ROOT / "include" / "quesail" / "types.hpp"
BRIDGE_JAVA = ROOT / "src" / "drivers" / "jdbc" / "Bridge.java"
SRC_DIR = ROOT / "src"

LIMIT_VAR_RE = re.compile(
    r"\b(?:lim|limits|limit|bounded|out|switchLimits|current|queryLimits)\b"
)


def eval_int_expr(expr: str):
    """Safely evaluate integer literals and multiplication/addition/subtraction expressions."""
    expr = expr.strip()
    if not expr:
        return None
    try:
        node = ast.parse(expr, mode="eval").body
    except SyntaxError:
        return None

    def _eval(n):
        if isinstance(n, ast.Constant) and isinstance(n.value, int) and not isinstance(n.value, bool):
            return n.value
        if isinstance(n, ast.UnaryOp) and isinstance(n.op, ast.USub):
            val = _eval(n.operand)
            return None if val is None else -val
        if isinstance(n, ast.BinOp) and isinstance(n.op, (ast.Mult, ast.Add, ast.Sub)):
            left = _eval(n.left)
            right = _eval(n.right)
            if left is None or right is None:
                return None
            if isinstance(n.op, ast.Mult):
                return left * right
            if isinstance(n.op, ast.Add):
                return left + right
            return left - right
        return None

    return _eval(node)


def parse_types_limits(path: pathlib.Path):
    text = path.read_text(encoding="utf-8")
    m_struct = re.search(r"struct\s+QueryLimits\s*\{(.*?)\n\};", text, re.S)
    if not m_struct:
        raise RuntimeError(f"struct QueryLimits not found in {path}")
    body = m_struct.group(1)
    required = ("kMinRows", "kMaxRows", "kMinBytes", "kMaxJdbcBytes", "kMinCellBytes", "kMaxCellBytes")
    out = {}
    for name in required:
        m = re.search(rf"static\s+constexpr\s+(?:int|qint64)\s+{name}\s*=\s*([^;]+);", body)
        if not m:
            raise RuntimeError(f"QueryLimits::{name} not found in {path}")
        val = eval_int_expr(m.group(1))
        if val is None:
            raise RuntimeError(f"Could not evaluate QueryLimits::{name} = {m.group(1)!r}")
        out[name] = val
    return out


def check_bridge_java(limits: dict, path: pathlib.Path):
    text = path.read_text(encoding="utf-8")
    # Collapse whitespace around boolean checks so multiline guards match cleanly.
    pattern = re.compile(
        r"maxRows\s*<\s*([0-9\s*+-]+)\s*\|\|\s*"
        r"maxRows\s*>\s*([0-9\s*+-]+)\s*\|\|\s*"
        r"maxBytes\s*<\s*([0-9\s*+-]+)\s*\|\|\s*"
        r"maxBytes\s*>\s*([0-9\s*+-]+)\s*\|\|\s*"
        r"maxCell\s*<\s*([0-9\s*+-]+)\s*\|\|\s*"
        r"maxCell\s*>\s*([0-9\s*+-]+)",
        re.S,
    )
    matches = list(pattern.finditer(text))
    errors = []
    if not matches:
        errors.append(f"{path.relative_to(ROOT)}: no maxRows/maxBytes/maxCell guard found")
        return errors, 0

    expected = [
        ("maxRows min", limits["kMinRows"]),
        ("maxRows max", limits["kMaxRows"]),
        ("maxBytes min", limits["kMinBytes"]),
        ("maxBytes max", limits["kMaxJdbcBytes"]),
        ("maxCell min", limits["kMinCellBytes"]),
        ("maxCell max", limits["kMaxCellBytes"]),
    ]
    for m in matches:
        line = text.count("\n", 0, m.start()) + 1
        for idx, (label, exp) in enumerate(expected, start=1):
            raw = m.group(idx).strip()
            actual = eval_int_expr(raw)
            if actual != exp:
                errors.append(
                    f"{path.relative_to(ROOT)}:{line}: Bridge.java {label}={actual} ({raw}) != QueryLimits ({exp})"
                )
    return errors, len(matches)


def strip_line_comment(line: str) -> str:
    idx = line.find("//")
    return line if idx < 0 else line[:idx]


def check_cpp_assignments(limits: dict):
    errors = []
    files_checked = 0
    assign_re = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\.(maxCellBytes|maxRows|maxBytes)\s*=\s*([^;]+);")
    for path in sorted(SRC_DIR.rglob("*")):
        if path.suffix not in (".cpp", ".hpp", ".h"):
            continue
        rel = path.relative_to(ROOT).as_posix()
        # Skip unrelated optimizer/compiler/LSP code that defines its own local limits structs.
        if rel.startswith("src/sql/"):
            continue
        files_checked += 1
        in_block_comment = False
        for lineno, raw_line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), start=1):
            if "limits-allow:" in raw_line:
                continue
            line = raw_line
            if in_block_comment:
                end_idx = line.find("*/")
                if end_idx < 0:
                    continue
                line = line[end_idx + 2 :]
                in_block_comment = False
            while "/*" in line:
                start_idx = line.find("/*")
                end_idx = line.find("*/", start_idx + 2)
                if end_idx < 0:
                    line = line[:start_idx]
                    in_block_comment = True
                    break
                line = line[:start_idx] + line[end_idx + 2 :]
            code = strip_line_comment(line)
            for m in assign_re.finditer(code):
                var_name, field, rhs = m.group(1), m.group(2), m.group(3)
                # Handle chained assignment like `limits.maxBytes = limits.maxCellBytes = 1024 * 1024`
                if "=" in rhs:
                    rhs = rhs.split("=")[-1]
                val = eval_int_expr(rhs)
                if val is None:
                    continue
                if field == "maxCellBytes":
                    if val < limits["kMinCellBytes"] or val > limits["kMaxCellBytes"]:
                        errors.append(
                            f"{rel}:{lineno}: {var_name}.maxCellBytes = {val} out of bounds "
                            f"[{limits['kMinCellBytes']}, {limits['kMaxCellBytes']}]"
                        )
                elif field == "maxRows":
                    if val < limits["kMinRows"] or val > limits["kMaxRows"]:
                        errors.append(
                            f"{rel}:{lineno}: {var_name}.maxRows = {val} out of bounds "
                            f"[{limits['kMinRows']}, {limits['kMaxRows']}]"
                        )
                elif field == "maxBytes":
                    if not LIMIT_VAR_RE.fullmatch(var_name) and "QueryLimits" not in raw_line:
                        continue
                    if val < limits["kMinBytes"]:
                        errors.append(
                            f"{rel}:{lineno}: {var_name}.maxBytes = {val} < QueryLimits::kMinBytes "
                            f"({limits['kMinBytes']})"
                        )
    return errors, files_checked


def main():
    limits = parse_types_limits(TYPES_HPP)
    errors = []
    bridge_errors, bridge_count = check_bridge_java(limits, BRIDGE_JAVA)
    errors.extend(bridge_errors)
    cpp_errors, cpp_count = check_cpp_assignments(limits)
    errors.extend(cpp_errors)

    if errors:
        for err in errors:
            print(f"ERROR: {err}")
        print(f"QueryLimits check failed ({len(errors)} violation(s)).")
        return 1

    print(
        f"QueryLimits check passed ({cpp_count} C++ file(s), {bridge_count} Bridge.java guard(s); "
        f"rows<={limits['kMaxRows']}, jdbcBytes<={limits['kMaxJdbcBytes']}, cellBytes<={limits['kMaxCellBytes']})."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
