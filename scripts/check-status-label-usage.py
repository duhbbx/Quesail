#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Quesail Contributors
"""Guard against bare statusLabel_->setText() calls for failure/error messages."""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SET_TEXT_RE = re.compile(r"\bstatusLabel_->setText\s*\(")
ERROR_WORD_RE = re.compile(r"(失败|错误|Error|Failed)", re.IGNORECASE)
SAFE_HELPER_RE = re.compile(r"\b(setError|setStatus|setStatusLabelText|setStatusLabelTone)\b")


def get_added_lines(staged: bool, diff_base: str | None) -> list[tuple[str, int, str]]:
    cmd = ["git", "diff", "-U0"]
    if staged:
        cmd.append("--cached")
    else:
        cmd.append(diff_base or "HEAD")
    cmd.extend(["--", "apps/desktop"])
    proc = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        return []
    hits: list[tuple[str, int, str]] = []
    cur_file = ""
    cur_line = 0
    for raw in proc.stdout.splitlines():
        if raw.startswith("+++ b/"):
            cur_file = raw[6:].strip()
        elif raw.startswith("@@ "):
            m = re.search(r"\+(\d+)", raw)
            cur_line = int(m.group(1)) if m else 0
        elif raw.startswith("+") and not raw.startswith("+++"):
            if cur_file.endswith(".cpp"):
                hits.append((cur_file, cur_line, raw[1:]))
            cur_line += 1
    return hits


def scan_all_files() -> list[tuple[str, int, str]]:
    hits: list[tuple[str, int, str]] = []
    for path in sorted((ROOT / "apps" / "desktop").glob("*.cpp")):
        rel = str(path.relative_to(ROOT))
        for idx, line in enumerate(path.read_text(encoding="utf-8", errors="ignore").splitlines(), 1):
            hits.append((rel, idx, line))
    return hits


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--staged", action="store_true")
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--diff", nargs="?", const="HEAD", default=None)
    args = parser.parse_args()

    rows = scan_all_files() if args.all else get_added_lines(args.staged, args.diff)
    violations: list[str] = []
    for path, lineno, line in rows:
        if SET_TEXT_RE.search(line) and ERROR_WORD_RE.search(line) and not SAFE_HELPER_RE.search(line):
            violations.append(f"  - {path}:{lineno}: {line.strip()[:140]}")

    if violations:
        print(
            f"Found {len(violations)} bare statusLabel_->setText() error call(s); "
            "use setError(...) or setStatusLabelText(..., StatusTone::Error):"
        )
        for v in violations[:40]:
            print(v)
        return 1
    print(f"Status label usage check passed ({len(rows)} line(s) inspected, 0 violations).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
