#!/usr/bin/env python3
"""Enforce global bounded table column auto-fit wiring and ratchet against regressions."""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DESKTOP_DIR = ROOT / "apps" / "desktop"
DESKTOP_PREFIX = "apps/desktop/"
BASELINE_PATH = ROOT / "scripts" / "table-autofit-baseline.json"
ALLOWED_EXTS = {".hpp", ".cpp"}

ALLOW_MARKER_RE = re.compile(r"autofit-allow\s*:")
BLANKET_MODE_RE = re.compile(
    r"horizontalHeader\s*\(\s*\)\s*->\s*setSectionResizeMode\s*\(\s*QHeaderView::(?:Stretch|Fixed)\s*\)"
)
DISABLE_PROP_RE = re.compile(
    r'setProperty\s*\(\s*(?:QStringLiteral\s*\(\s*)?"quesailDisableAutoFit"\s*\)?\s*,\s*true\s*\)'
)
DUP_AUTOFIT_RE = re.compile(r"\bvoid\s+autoFitBoundedColumns\s*\(")
UNBOUNDED_RC_RE = re.compile(r"->\s*resizeColumnsToContents\s*\(\s*\)")


def strip_line_comment(line: str) -> str:
    in_str = False
    escape = False
    i = 0
    n = len(line)
    while i < n:
        ch = line[i]
        nxt = line[i + 1] if i + 1 < n else ""
        if in_str:
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == '"':
                in_str = False
            i += 1
            continue
        if ch == "/" and nxt == "/":
            return line[:i]
        if ch == '"':
            in_str = True
        i += 1
    return line


def check_global_wiring(root: pathlib.Path = ROOT) -> list[str]:
    errors: list[str] = []
    hpp = root / "apps" / "desktop" / "table_auto_fit.hpp"
    cpp = root / "apps" / "desktop" / "table_auto_fit.cpp"
    main_cpp = root / "apps" / "desktop" / "main.cpp"

    if not hpp.is_file():
        errors.append("missing apps/desktop/table_auto_fit.hpp")
    else:
        hpp_text = hpp.read_text(encoding="utf-8", errors="replace")
        for sym in ("autoFitTableColumns", "attachTableAutoFit", "installGlobalTableAutoFit"):
            if sym not in hpp_text:
                errors.append(f"apps/desktop/table_auto_fit.hpp missing declaration: {sym}")

    if not cpp.is_file():
        errors.append("missing apps/desktop/table_auto_fit.cpp")
    else:
        cpp_text = cpp.read_text(encoding="utf-8", errors="replace")
        for sym in ("autoFitTableColumns", "attachTableAutoFit", "installGlobalTableAutoFit", "maxSampleRows"):
            if sym not in cpp_text:
                errors.append(f"apps/desktop/table_auto_fit.cpp missing required symbol: {sym}")
        if "headerData" not in cpp_text and "sectionSizeHint" not in cpp_text:
            errors.append("apps/desktop/table_auto_fit.cpp must measure header text/hints")

    if not main_cpp.is_file():
        errors.append("missing apps/desktop/main.cpp")
    else:
        main_text = main_cpp.read_text(encoding="utf-8", errors="replace")
        if "installGlobalTableAutoFit(&app)" not in main_text:
            errors.append("apps/desktop/main.cpp must call installGlobalTableAutoFit(&app)")

    return errors


def scan_files(paths: list[pathlib.Path], root: pathlib.Path = ROOT) -> tuple[list[str], dict[str, int]]:
    violations: list[str] = []
    rc_counts: dict[str, int] = {}

    for path in paths:
        rel = path.relative_to(root).as_posix()
        text = path.read_text(encoding="utf-8", errors="replace")
        count_rc = 0
        for idx, raw_line in enumerate(text.splitlines(), 1):
            stripped = raw_line.strip()
            if not stripped or stripped.startswith("//") or stripped.startswith("/*") or stripped.startswith("*"):
                continue
            code = strip_line_comment(raw_line)
            has_allow = bool(ALLOW_MARKER_RE.search(raw_line))
            if not has_allow and BLANKET_MODE_RE.search(code):
                violations.append(
                    f"{rel}:{idx}: blanket QHeaderView::Stretch/Fixed disables column auto-fit "
                    "(use Interactive + setStretchLastSection(true), or add '// autofit-allow: <reason>')"
                )
            if not has_allow and DISABLE_PROP_RE.search(code):
                violations.append(
                    f"{rel}:{idx}: unannotated quesailDisableAutoFit opt-out "
                    "(add '// autofit-allow: <reason>')"
                )
            if DUP_AUTOFIT_RE.search(code):
                violations.append(
                    f"{rel}:{idx}: duplicate local autoFitBoundedColumns() helper "
                    "(use quesail::ui::autoFitTableColumns from table_auto_fit.hpp)"
                )
            if UNBOUNDED_RC_RE.search(code):
                count_rc += 1
        if count_rc > 0:
            rc_counts[rel] = count_rc
    return violations, rc_counts


def collect_target_files(mode: str, diff_base: str | None, root: pathlib.Path = ROOT) -> list[pathlib.Path]:
    desktop_dir = root / "apps" / "desktop"
    if mode == "all":
        return sorted(p for p in desktop_dir.iterdir() if p.is_file() and p.suffix in ALLOWED_EXTS)
    diff_args = ["--staged"] if mode == "staged" else ([diff_base] if diff_base else ["HEAD"])
    raw = subprocess.check_output(
        ["git", "-C", str(root), "diff", "--name-only", "--diff-filter=ACMR", *diff_args, "--", DESKTOP_PREFIX]
    ).decode("utf-8", errors="replace")
    rels = set(raw.splitlines())
    if mode == "diff":
        untracked = subprocess.check_output(
            ["git", "-C", str(root), "ls-files", "--others", "--exclude-standard", "--", DESKTOP_PREFIX]
        ).decode("utf-8", errors="replace").splitlines()
        rels.update(untracked)
    paths: list[pathlib.Path] = []
    for rel in sorted(rels):
        p = root / rel
        if p.is_file() and p.suffix in ALLOWED_EXTS:
            paths.append(p)
    return paths


def load_baseline(path: pathlib.Path = BASELINE_PATH) -> dict[str, int]:
    if not path.is_file():
        return {}
    data = json.loads(path.read_text(encoding="utf-8"))
    raw = data.get("max_legacy_unbounded_resize", {})
    return {str(k): int(v) for k, v in raw.items()}


def save_baseline(counts: dict[str, int], path: pathlib.Path = BASELINE_PATH) -> None:
    payload = {
        "description": (
            "Legacy unbounded resizeColumnsToContents() ratchet baseline. "
            "Counts may only decrease (run python3 scripts/check-table-autofit.py --ratchet after shrinking)."
        ),
        "max_legacy_unbounded_resize": dict(sorted(counts.items())),
    }
    path.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--all", action="store_true", help="Scan all apps/desktop/*.{hpp,cpp} files")
    group.add_argument("--staged", action="store_true", help="Scan staged apps/desktop files")
    group.add_argument("--diff", nargs="?", const="", default=None, help="Scan changed apps/desktop files")
    parser.add_argument("--ratchet", action="store_true", help="Tighten baseline to current counts")
    args = parser.parse_args()

    if args.staged:
        mode, diff_base = "staged", None
    elif args.diff is not None:
        mode, diff_base = "diff", (args.diff or None)
    else:
        mode, diff_base = "all", None

    wiring_errors = check_global_wiring(ROOT)
    paths = collect_target_files(mode, diff_base, ROOT)
    violations, rc_counts = scan_files(paths, ROOT)

    baseline = load_baseline(BASELINE_PATH)
    ratchet_errors: list[str] = []
    hints: list[str] = []
    if mode == "all":
        for rel, count in sorted(rc_counts.items()):
            allowed = baseline.get(rel, 0)
            if count > allowed:
                ratchet_errors.append(
                    f"{rel}: resizeColumnsToContents() count {count} exceeds ratchet baseline {allowed} "
                    "(use quesail::ui::autoFitTableColumns instead)"
                )
        if args.ratchet:
            if not ratchet_errors:
                save_baseline(rc_counts, BASELINE_PATH)
                print(f"Tightened table auto-fit baseline ({len(rc_counts)} file(s), {sum(rc_counts.values())} legacy site(s)).")
            else:
                for err in ratchet_errors:
                    print(err, file=sys.stderr)
                return 1
        else:
            for rel, allowed in sorted(baseline.items()):
                cur = rc_counts.get(rel, 0)
                if cur < allowed:
                    hints.append(f"  HINT {rel}: resizeColumnsToContents() shrank {allowed} -> {cur} (run --ratchet)")
    else:
        for rel, count in sorted(rc_counts.items()):
            allowed = baseline.get(rel, 0)
            if count > allowed:
                ratchet_errors.append(
                    f"{rel}: resizeColumnsToContents() count {count} exceeds ratchet baseline {allowed} "
                    "(use quesail::ui::autoFitTableColumns instead)"
                )

    all_errors = wiring_errors + violations + ratchet_errors
    for h in hints:
        print(h)
    if all_errors:
        for err in all_errors:
            print(err, file=sys.stderr)
        print(f"Table auto-fit check FAILED ({len(all_errors)} violation(s)).", file=sys.stderr)
        return 1

    print(
        f"Table auto-fit check passed ({len(paths)} file(s) inspected, "
        f"{sum(rc_counts.values())} ratcheted legacy resize site(s), 0 violations)."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
