#!/usr/bin/env python3
"""Check C++/ObjC++ sources for un-internationalized drawText/setHtml, HTML tags, item widgets, and CJK '+' concatenations."""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCAN_SUBDIRS = ("apps/desktop", "src/core", "include/quesail", "src/drivers")
ALLOWED_EXTS = {".hpp", ".cpp", ".h", ".mm"}
EXEMPT_REL_PATHS = {
    "src/core/i18n.cpp",
    "src/core/agent_access.cpp",
    "src/core/informix.cpp",
    "include/quesail/data_edit.hpp",
}
EXEMPT_REL_PREFIXES = (
    "src/sql/",
    "include/quesail/sql/",
)

ALLOW_MARKER_RE = re.compile(r"(?://|/\*)\s*i18n-allow\s*:")
LOG_OR_PREPROC_RE = re.compile(
    r"(?:^\s*#|\b(?:constexpr|consteval|static_assert|Q_ASSERT|qDebug|qWarning|qCritical|qInfo)\b)"
)
TR_WRAPPER_RE = re.compile(r"\b(?:quesail::)?(?:trText|trModuleText)\s*\(")

DRAW_OR_HTML_RE = re.compile(r'(?:drawText|setHtml)\s*\([^;]*\"[^\"]*[\u4e00-\u9fff][^\"]*\"')
HTML_TAG_CJK_RE = re.compile(
    r'"[^"]*<(?:p|b|i|br|qt|span|div|h[1-6]|li|td|th|tr|table|font|a|code|pre)\b[^>]*>[^"]*[\u4e00-\u9fff][^"]*"'
)
ITEM_WIDGET_CJK_RE = re.compile(
    r'\bnew\s+Q(?:TableWidgetItem|TreeWidgetItem|StandardItem)\s*\([^;]*\"[^\"]*[\u4e00-\u9fff][^\"]*\"'
)
WORKSPACE_TAB_RE = re.compile(
    r'\baddWorkspaceTab\s*\([^;]*\"[^\"]*[\u4e00-\u9fff][^\"]*\"'
)
HEADER_DATA_DECL_RE = re.compile(r'\bheaderData\s*\(')
CJK_STR_RE = re.compile(r'"[^"]*[\u4e00-\u9fff][^"]*"')
RAW_TYPE_NAME_ARG_RE = re.compile(
    r'\.arg\s*\(\s*(?!\s*(?:quesail::)?trText\s*\()(?:quesail::)?catalogObjectTypeName\s*\('
)
CONCAT_QSL_RE = re.compile(
    r'(?:QStringLiteral|QString::fromUtf8)\s*\(\s*"[^"]*[\u4e00-\u9fff][^"]*"\s*\)\s*\+'
    r'|\+\s*(?:QStringLiteral|QString::fromUtf8)\s*\(\s*"[^"]*[\u4e00-\u9fff][^"]*"\s*\)'
)
CONCAT_RAW_RE = re.compile(
    r'(?<!QStringLiteral\()(?<!trText\()"[^"]*[\u4e00-\u9fff][^"]*"\s*\+'
    r'|\+\s*"[^"]*[\u4e00-\u9fff][^"]*"'
)


def is_checked_relpath(rel: str) -> bool:
    p = pathlib.PurePosixPath(rel)
    if p.suffix not in ALLOWED_EXTS:
        return False
    if rel in EXEMPT_REL_PATHS or any(rel.startswith(prefix) for prefix in EXEMPT_REL_PREFIXES):
        return False
    return any(rel == sub or rel.startswith(sub + "/") for sub in SCAN_SUBDIRS)


def strip_line_comment(line: str) -> str:
    in_str = False
    esc = False
    for idx, ch in enumerate(line):
        if esc:
            esc = False
            continue
        if ch == "\\":
            esc = True
            continue
        if ch == '"':
            in_str = not in_str
        elif ch == "/" and not in_str and idx + 1 < len(line) and line[idx + 1] == "/":
            return line[:idx]
    return line


def is_ignorable_line(line: str) -> bool:
    stripped = line.strip()
    if not stripped:
        return True
    if stripped.startswith("//") or stripped.startswith("/*") or stripped.startswith("*"):
        return True
    if ALLOW_MARKER_RE.search(line):
        return True
    if LOG_OR_PREPROC_RE.search(line):
        return True
    return False


def classify_line_issues(line: str) -> list[tuple[str, str]]:
    """Return all i18n anti-pattern issues found on a single C++ source line."""
    if is_ignorable_line(line):
        return []
    code = strip_line_comment(line)
    found: list[tuple[str, str]] = []
    if RAW_TYPE_NAME_ARG_RE.search(code):
        found.append(
            ("arg_type_name", "unwrapped catalogObjectTypeName(...) inside .arg(...) (wrap with quesail::trText(...))")
        )
    if TR_WRAPPER_RE.search(code):
        return found

    if DRAW_OR_HTML_RE.search(code):
        found.append(("draw", "unwrapped drawText/setHtml CJK literal"))
    if HTML_TAG_CJK_RE.search(code):
        found.append(("html", "unwrapped HTML tag CJK literal"))
    if ITEM_WIDGET_CJK_RE.search(code):
        found.append(("item", "unwrapped QTableWidgetItem/QTreeWidgetItem/QStandardItem CJK literal"))
    if WORKSPACE_TAB_RE.search(code):
        found.append(("workspace_tab", "unwrapped addWorkspaceTab(...) CJK title (use addTranslatedWorkspaceTab or quesail::trText(...))"))
    if CONCAT_QSL_RE.search(code) or CONCAT_RAW_RE.search(code):
        found.append(("concat", "unwrapped CJK '+' string concatenation (use quesail::trText(...).arg(...))"))
    return found


def scan_all_files() -> dict[str, list[tuple[str, int, str]]]:
    buckets: dict[str, list[tuple[str, int, str]]] = {
        "draw": [],
        "html": [],
        "item": [],
        "concat": [],
        "arg_type_name": [],
        "workspace_tab": [],
        "header_data": [],
    }
    for sub in SCAN_SUBDIRS:
        base_dir = ROOT / sub
        if not base_dir.is_dir():
            continue
        for path in sorted(base_dir.rglob("*")):
            if not path.is_file():
                continue
            rel = path.relative_to(ROOT).as_posix()
            if not is_checked_relpath(rel):
                continue
            lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
            in_header_data = False
            header_depth = 0
            header_saw_open = False
            for idx, line in enumerate(lines, 1):
                snippet = line.strip()
                for kind, _ in classify_line_issues(line):
                    buckets[kind].append((rel, idx, snippet))
                if not rel.startswith("apps/desktop/") or is_ignorable_line(line):
                    continue
                code = strip_line_comment(line)
                if not in_header_data and HEADER_DATA_DECL_RE.search(code) and (
                    "override" in code or "{" in code
                ):
                    in_header_data = True
                    header_depth = code.count("{") - code.count("}")
                    header_saw_open = "{" in code
                elif in_header_data:
                    if "{" in code:
                        header_saw_open = True
                    header_depth += code.count("{") - code.count("}")
                if in_header_data:
                    if (
                        "return" in code
                        and CJK_STR_RE.search(code)
                        and not TR_WRAPPER_RE.search(code)
                    ):
                        buckets["header_data"].append((rel, idx, snippet))
                    if header_saw_open and header_depth <= 0:
                        in_header_data = False
                        header_saw_open = False
    return buckets


def scan_diff(diff_args: list[str], include_untracked: bool) -> list[tuple[str, int, str, str]]:
    cmd = ["git", "-C", str(ROOT), "diff", "--no-color", "-U0", *diff_args, "--", *SCAN_SUBDIRS]
    raw = subprocess.check_output(cmd).decode("utf-8", errors="replace")

    findings: list[tuple[str, int, str, str]] = []
    current_file: str | None = None
    cur_line = 0
    hunk_re = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,\d+)? @@")

    for line in raw.splitlines():
        if line.startswith("+++ b/"):
            current_file = line[6:].strip()
            continue
        if line.startswith("+++ "):
            current_file = None
            continue
        m_hunk = hunk_re.match(line)
        if m_hunk:
            cur_line = int(m_hunk.group(1))
            continue
        if line.startswith("+") and not line.startswith("+++"):
            if current_file and is_checked_relpath(current_file):
                content = line[1:]
                for _, reason in classify_line_issues(content):
                    findings.append((current_file, cur_line, reason, content.strip()))
            cur_line += 1

    if include_untracked:
        untracked = subprocess.check_output(
            ["git", "-C", str(ROOT), "ls-files", "--others", "--exclude-standard", "--", *SCAN_SUBDIRS]
        ).decode("utf-8", errors="replace").splitlines()
        for rel in untracked:
            if not is_checked_relpath(rel):
                continue
            path = ROOT / rel
            if not path.is_file():
                continue
            for idx, content in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                for _, reason in classify_line_issues(content):
                    findings.append((rel, idx, reason, content.strip()))

    return findings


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
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--diff", nargs="?", const="HEAD", metavar="BASE_REF", help="Scan added lines in git diff (default BASE_REF=HEAD).")
    mode.add_argument("--staged", action="store_true", help="Scan staged additions (git diff --cached).")
    parser.add_argument("--no-all-draw", action="store_true", help="Skip full-repo drawText/setHtml CJK literal scan.")
    parser.add_argument("--all-strict", action="store_true", help="Enforce zero unwrapped drawText/setHtml, HTML tags, item widgets, and '+' concatenations across the entire repo.")
    parser.add_argument("--audit-legacy-concat", action="store_true", help="Scan entire repo and list all CJK '+' concatenations.")
    parser.add_argument("--fail-on-legacy-concat", action="store_true", help="Fail if any CJK '+' concatenations exist across the entire repo.")
    parser.add_argument("--report", metavar="PATH", help="Append complete audit output to PATH.")
    args = parser.parse_args()

    errors: list[str] = []
    report_lines: list[str] = []

    buckets = scan_all_files()
    check_draw = not args.no_all_draw or args.all_strict
    if check_draw:
        all_draw = buckets["draw"]
        if all_draw:
            errors.append(f"Unwrapped drawText/setHtml CJK literal(s) across repo ({len(all_draw)}):")
            for rel, line_no, snippet in all_draw:
                errors.append(f"  {rel}:{line_no}: {snippet}")
        else:
            ok_draw = "All drawText/setHtml CJK literals across repo are wrapped (0 violations)."
            print(ok_draw)
            report_lines.append(ok_draw)

    if args.all_strict:
        for key, label in (
            ("html", "Unwrapped HTML-tagged CJK literal(s) across repo"),
            ("item", "Unwrapped item-widget CJK literal(s) across repo"),
            ("arg_type_name", "Unwrapped catalogObjectTypeName(...) inside .arg(...) across repo"),
            ("workspace_tab", "Unwrapped addWorkspaceTab(...) CJK title(s) across repo"),
            ("header_data", "Unwrapped headerData(...) return CJK literal(s) across repo"),
        ):
            hits = buckets[key]
            if hits:
                errors.append(f"{label} ({len(hits)}):")
                for rel, line_no, snippet in hits:
                    errors.append(f"  {rel}:{line_no}: {snippet}")
            else:
                ok_msg = f"{label}: 0 violations."
                print(ok_msg)
                report_lines.append(ok_msg)

    if args.staged:
        diff_findings = scan_diff(["--cached"], include_untracked=False)
    else:
        base = args.diff or "HEAD"
        diff_args = [f"{base}..HEAD"] if base != "HEAD" else ["HEAD"]
        diff_findings = scan_diff(diff_args, include_untracked=(base == "HEAD"))

    if diff_findings:
        errors.append(f"Incremental diff CJK i18n violation(s) ({len(diff_findings)}):")
        for rel, line_no, reason, snippet in diff_findings:
            errors.append(f"  {rel}:{line_no}: {reason} -> {snippet}")
    else:
        ok_diff = "Incremental diff CJK i18n check passed (0 violations)."
        print(ok_diff)
        report_lines.append(ok_diff)

    all_concat = buckets["concat"]
    if args.all_strict or args.fail_on_legacy_concat or args.audit_legacy_concat:
        header = f"CJK '+' concatenation check across repo ({len(all_concat)} site(s)):"
        if all_concat:
            if args.all_strict or args.fail_on_legacy_concat:
                errors.append(header)
                for rel, line_no, snippet in all_concat:
                    errors.append(f"  {rel}:{line_no}: {snippet}")
            else:
                print(header)
                report_lines.append(header)
                for rel, line_no, snippet in all_concat:
                    entry = f"  [AUDIT] {rel}:{line_no}: {snippet}"
                    print(entry)
                    report_lines.append(entry)
        else:
            ok_concat = "All CJK '+' concatenations across repo are resolved (0 violations)."
            print(ok_concat)
            report_lines.append(ok_concat)

    if errors:
        print("\nCode i18n check FAILED:", file=sys.stderr)
        for err in errors:
            print(err, file=sys.stderr)
        append_report(args.report, "check-i18n-code (FAIL)", report_lines + [""] + errors)
        return 1

    append_report(args.report, "check-i18n-code (PASS)", report_lines)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
