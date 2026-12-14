#!/usr/bin/env python3
"""Wrap QStringLiteral/QString::fromUtf8/QString CJK .arg(...) templates with quesail::trText(...)."""

from __future__ import annotations

import argparse
import pathlib
import re
import sys
from dataclasses import dataclass

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCAN_DIRS = [ROOT / "apps" / "desktop", ROOT / "src" / "core", ROOT / "include" / "quesail", ROOT / "src" / "drivers"]
SKIP_REL_PATHS = {
    "src/core/i18n.cpp",
    "src/core/agent_access.cpp",
    "src/core/informix.cpp",
    "include/quesail/data_edit.hpp",
}
SKIP_REL_PREFIXES = (
    "src/sql/",
    "include/quesail/sql/",
)


def is_skipped_relpath(rel: str) -> bool:
    return rel in SKIP_REL_PATHS or any(rel.startswith(prefix) for prefix in SKIP_REL_PREFIXES)
CJK_RE = re.compile(r"[\u4e00-\u9fff]")
WRAPPER_RE = re.compile(r"(QStringLiteral|QString::fromUtf8|QString)$")
ALREADY_TR_RE = re.compile(r"(?:quesail::)?(?:trText|trModuleText\s*\([^()]*,)\s*\(?\s*$")
MACRO_OR_LOG_RE = re.compile(
    r"(?:^\s*#|\b(?:constexpr|consteval|static_assert|Q_ASSERT|qDebug|qWarning|qCritical|qInfo)\b)"
)
RAW_PREFIX_RE = re.compile(r"(?:u8|u|U|L)?$")


@dataclass
class Span:
    start: int
    end: int


def tokenize_non_code_and_strings(src: str) -> tuple[list[Span], list[tuple[int, int, str]]]:
    """Return comment/raw-string spans (start, end) and normal string literals (start, end, inner)."""
    ignored: list[Span] = []
    strings: list[tuple[int, int, str]] = []
    i = 0
    n = len(src)
    while i < n:
        c = src[i]
        # Line comment
        if c == "/" and i + 1 < n and src[i + 1] == "/":
            start = i
            i += 2
            while i < n and src[i] != "\n":
                i += 1
            ignored.append(Span(start, i))
            continue
        # Block comment
        if c == "/" and i + 1 < n and src[i + 1] == "*":
            start = i
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                i += 1
            i = min(n, i + 2)
            ignored.append(Span(start, i))
            continue
        # Char literal
        if c == "'":
            start = i
            i += 1
            while i < n:
                ch = src[i]
                i += 1
                if ch == "\\":
                    if i < n:
                        i += 1
                elif ch == "'":
                    break
            ignored.append(Span(start, i))
            continue
        # Raw string literal R"delim(...)delim"
        if c == "R" and i + 1 < n and src[i + 1] == '"':
            # Check valid C++ prefix boundary before R
            prev = src[i - 1] if i > 0 else " "
            # Check possible u8R"..." etc.
            ok_prefix = not (prev.isalnum() or prev == "_") or src[max(0, i - 2):i] in ("u8",) or prev in ("u", "U", "L")
            if ok_prefix:
                start = i
                j = i + 2
                while j < n and src[j] not in ("(", "\n", '"'):
                    j += 1
                if j < n and src[j] == "(":
                    delim = src[i + 2 : j]
                    close_seq = ")" + delim + '"'
                    end_pos = src.find(close_seq, j + 1)
                    if end_pos != -1:
                        i = end_pos + len(close_seq)
                        ignored.append(Span(start, i))
                        continue
        # Normal string literal "..."
        if c == '"':
            start = i
            i += 1
            chars: list[str] = []
            while i < n:
                ch = src[i]
                if ch == "\\":
                    if i + 1 < n:
                        chars.append(src[i : i + 2])
                        i += 2
                    else:
                        i += 1
                elif ch == '"':
                    i += 1
                    break
                else:
                    chars.append(ch)
                    i += 1
            strings.append((start, i, "".join(chars)))
            continue
        i += 1
    return ignored, strings


def in_ignored_macro_line(src: str, pos: int) -> bool:
    line_start = src.rfind("\n", 0, pos) + 1
    line = src[line_start:pos]
    if MACRO_OR_LOG_RE.search(line):
        return True
    # Walk backwards across backslash-continued macro lines
    cur = line_start
    while cur > 1:
        prev_start = src.rfind("\n", 0, cur - 1) + 1
        prev_line = src[prev_start : cur - 1]
        if not prev_line.rstrip().endswith("\\"):
            break
        if prev_line.lstrip().startswith("#") or MACRO_OR_LOG_RE.search(prev_line):
            return True
        cur = prev_start
    return False


def find_wrap_edits(src: str) -> list[tuple[int, int, str]]:
    """Return sorted list of (insert_pos_start, insert_pos_end, replacement_text) to wrap .arg() templates."""
    _, strings = tokenize_non_code_and_strings(src)
    if not strings:
        return []

    edits: list[tuple[int, int, str]] = []
    n = len(src)
    idx = 0
    num_strings = len(strings)

    while idx < num_strings:
        # Group adjacent string literals separated only by whitespace (e.g. multi-line literals)
        g_start, g_end, inner = strings[idx]
        combined_inner = inner
        last_idx = idx
        while last_idx + 1 < num_strings:
            between = src[g_end : strings[last_idx + 1][0]]
            if between.strip() == "":
                last_idx += 1
                g_end = strings[last_idx][1]
                combined_inner += strings[last_idx][2]
            else:
                break
        idx = last_idx + 1

        if not CJK_RE.search(combined_inner):
            continue

        # Expect wrapper(...) immediately around [g_start, g_end]
        before_str = src[:g_start].rstrip()
        if not before_str.endswith("("):
            continue
        open_paren = len(before_str) - 1
        before_paren = src[:open_paren].rstrip()
        m_wrap = WRAPPER_RE.search(before_paren)
        if not m_wrap:
            continue
        wrap_start = m_wrap.start()
        wrap_end = m_wrap.end()

        # Identifier boundary check before wrapper
        if wrap_start > 0:
            ch_before = src[wrap_start - 1]
            if ch_before.isalnum() or ch_before in ("_", ":", ".", ">"):
                continue

        # Expect ')' then '.arg(' after g_end
        after_str_ws = g_end
        while after_str_ws < n and src[after_str_ws].isspace():
            after_str_ws += 1
        if after_str_ws >= n or src[after_str_ws] != ")":
            continue
        close_paren = after_str_ws

        dot_pos = close_paren + 1
        while dot_pos < n and src[dot_pos].isspace():
            dot_pos += 1
        if dot_pos >= n or src[dot_pos] != ".":
            continue
        arg_pos = dot_pos + 1
        while arg_pos < n and src[arg_pos].isspace():
            arg_pos += 1
        if not src.startswith("arg", arg_pos):
            continue
        after_arg = arg_pos + 3
        while after_arg < n and src[after_arg].isspace():
            after_arg += 1
        if after_arg >= n or src[after_arg] != "(":
            continue

        # Skip if already wrapped with trText(...) / trModuleText(...)
        pre_context = src[max(0, wrap_start - 80) : wrap_start]
        if ALREADY_TR_RE.search(pre_context):
            continue
        if in_ignored_macro_line(src, wrap_start):
            continue

        expr_orig = src[wrap_start : close_paren + 1]
        edits.append((wrap_start, close_paren + 1, f"quesail::trText({expr_orig})"))

    return edits


def ensure_i18n_include(src: str) -> str:
    if re.search(r'#include\s+[<"]quesail/i18n\.hpp[>"]', src):
        return src
    m = re.search(r"^(#include\s+[^\n]+\n)", src, flags=re.MULTILINE)
    if m:
        pos = m.end()
        return src[:pos] + '#include "quesail/i18n.hpp"\n' + src[pos:]
    m_pragma = re.search(r"^(#pragma\s+once[^\n]*\n)", src, flags=re.MULTILINE)
    if m_pragma:
        pos = m_pragma.end()
        return src[:pos] + '#include "quesail/i18n.hpp"\n' + src[pos:]
    return '#include "quesail/i18n.hpp"\n' + src


def apply_edits(src: str, edits: list[tuple[int, int, str]]) -> str:
    out: list[str] = []
    cur = 0
    for start, end, repl in edits:
        out.append(src[cur:start])
        out.append(repl)
        cur = end
    out.append(src[cur:])
    return "".join(out)


def append_report(report_path: str | None, title: str, lines: list[str]) -> None:
    if not report_path:
        return
    p = pathlib.Path(report_path)
    p.parent.mkdir(parents=True, exist_ok=True)
    with p.open("a", encoding="utf-8") as fh:
        fh.write(f"\n=== {title} ===\n")
        for line in lines:
            fh.write(line + "\n")


def main() -> int:
    parser = argparse.ArgumentParser()
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true", help="Report unwrapped .arg() sites and exit non-zero if any exist.")
    mode.add_argument("--apply", action="store_true", help="Wrap unwrapped .arg() sites in-place.")
    parser.add_argument("--report", metavar="PATH", help="Append full check findings to PATH.")
    args = parser.parse_args()

    total_files = 0
    total_sites = 0
    report_lines: list[str] = []
    for scan_dir in SCAN_DIRS:
        for path in sorted(scan_dir.rglob("*.[ch]pp")):
            rel = path.relative_to(ROOT).as_posix()
            if is_skipped_relpath(rel):
                continue
            src = path.read_text(encoding="utf-8")
            edits = find_wrap_edits(src)
            if not edits:
                continue
            total_files += 1
            total_sites += len(edits)
            if args.apply:
                updated = apply_edits(src, edits)
                updated = ensure_i18n_include(updated)
                path.write_text(updated, encoding="utf-8")
            else:
                msg = f"  {rel}: {len(edits)} unwrapped .arg() site(s)"
                print(msg)
                report_lines.append(msg)
                for start, _, _ in edits:
                    line_no = src.count("\n", 0, start) + 1
                    line_end = src.find("\n", start)
                    line_start = src.rfind("\n", 0, start) + 1
                    snippet = src[line_start : (len(src) if line_end == -1 else line_end)].strip()
                    detail = f"    {rel}:{line_no}: {snippet}"
                    print(detail)
                    report_lines.append(detail)

    if args.apply:
        print(f"Wrapped {total_sites} dynamic .arg() translation site(s) across {total_files} file(s).")
        return 0
    if total_sites > 0:
        summary = f"Found {total_sites} unwrapped .arg() translation site(s) across {total_files} file(s)."
        print(summary)
        append_report(args.report, "wrap-i18n-arg --check (FAIL)", report_lines + [summary])
        return 1
    ok_msg = "All dynamic .arg() translation sites are already wrapped (0 remaining)."
    print(ok_msg)
    append_report(args.report, "wrap-i18n-arg --check (PASS)", [ok_msg])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
