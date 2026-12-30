#!/usr/bin/env python3
"""Enforce flat UI radius tokens and forbid card panels inside QSplitters in apps/desktop/."""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DESKTOP_DIR = ROOT / "apps" / "desktop"
DESKTOP_PREFIX = "apps/desktop/"
ALLOWED_EXTS = {".hpp", ".cpp"}

ALLOW_MARKER_RE = re.compile(r"radius-allow\s*:")
RADIUS_DECL_RE = re.compile(
    r"border(?:-(?:top|bottom)-(?:left|right))?-radius\s*:\s*([^;}\"\\]+)",
    re.IGNORECASE,
)
PX_VALUE_RE = re.compile(r"(\d+(?:\.\d+)?)px", re.IGNORECASE)
SPLITTER_DECL_RE = re.compile(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*=\s*new\s+QSplitter\b")
CARD_PANEL_RE = re.compile(r"\bstyleCardPanel\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\b")
MAX_ALLOWED_RADIUS_PX = 4.0


def scan_file_radii(path: pathlib.Path, rel: str) -> list[tuple[str, int, str, str]]:
    findings: list[tuple[str, int, str, str]] = []
    text = path.read_text(encoding="utf-8", errors="replace")
    for idx, line in enumerate(text.splitlines(), 1):
        stripped = line.strip()
        if not stripped or stripped.startswith("//") or stripped.startswith("/*") or stripped.startswith("*"):
            continue
        if ALLOW_MARKER_RE.search(line):
            continue
        for m in RADIUS_DECL_RE.finditer(line):
            raw_val = m.group(1).strip()
            nums = [float(x) for x in PX_VALUE_RE.findall(raw_val)]
            if any(n > MAX_ALLOWED_RADIUS_PX for n in nums):
                findings.append((
                    rel,
                    idx,
                    f"border-radius exceeds flat UI limit ({MAX_ALLOWED_RADIUS_PX:g}px): {m.group(0).strip()} "
                    "(use 0/2/3/4px per UiRadius or mark with radius-allow: <reason>)",
                    stripped[:140],
                ))
    return findings


def scan_file_splitter_cards(path: pathlib.Path, rel: str) -> list[tuple[str, int, str, str]]:
    if path.suffix != ".cpp":
        return []
    text = path.read_text(encoding="utf-8", errors="replace")
    splitters = set(SPLITTER_DECL_RE.findall(text))
    cards = set(CARD_PANEL_RE.findall(text))
    if not splitters or not cards:
        return []

    findings: list[tuple[str, int, str, str]] = []
    lines = text.splitlines()
    for sp in sorted(splitters):
        for card in sorted(cards):
            pat = re.compile(rf"\b{re.escape(sp)}->addWidget\s*\(\s*{re.escape(card)}\b")
            for idx, line in enumerate(lines, 1):
                if ALLOW_MARKER_RE.search(line):
                    continue
                stripped = line.strip()
                if stripped.startswith("//") or stripped.startswith("/*"):
                    continue
                if pat.search(line):
                    findings.append((
                        rel,
                        idx,
                        f"styleCardPanel({card}) added directly to QSplitter {sp} "
                        "(use styleFlatPanel for splitter children)",
                        stripped[:140],
                    ))
    return findings


def collect_target_files(mode: str, diff_base: str | None) -> list[pathlib.Path]:
    if mode == "all":
        return sorted(
            p for p in DESKTOP_DIR.iterdir()
            if p.is_file() and p.suffix in ALLOWED_EXTS
        )
    diff_args = ["--staged"] if mode == "staged" else ([diff_base] if diff_base else ["HEAD"])
    raw = subprocess.check_output(
        ["git", "-C", str(ROOT), "diff", "--name-only", "--diff-filter=ACMR", *diff_args, "--", DESKTOP_PREFIX]
    ).decode("utf-8", errors="replace")
    rels = set(raw.splitlines())
    if mode == "diff":
        untracked = subprocess.check_output(
            ["git", "-C", str(ROOT), "ls-files", "--others", "--exclude-standard", "--", DESKTOP_PREFIX]
        ).decode("utf-8", errors="replace").splitlines()
        rels.update(untracked)
    paths: list[pathlib.Path] = []
    for rel in sorted(rels):
        p = ROOT / rel
        if p.is_file() and p.suffix in ALLOWED_EXTS:
            paths.append(p)
    return paths


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--all", action="store_true", help="Scan all apps/desktop/*.{hpp,cpp} files")
    group.add_argument("--staged", action="store_true", help="Scan staged apps/desktop files")
    group.add_argument("--diff", nargs="?", const="", default=None, help="Scan changed apps/desktop files")
    args = parser.parse_args()

    if args.staged:
        mode, diff_base = "staged", None
    elif args.diff is not None:
        mode, diff_base = "diff", (args.diff or None)
    else:
        mode, diff_base = "all", None

    paths = collect_target_files(mode, diff_base)
    findings: list[tuple[str, int, str, str]] = []
    for p in paths:
        rel = p.relative_to(ROOT).as_posix()
        findings.extend(scan_file_radii(p, rel))
        findings.extend(scan_file_splitter_cards(p, rel))

    if findings:
        print(f"Flat UI style check failed ({len(findings)} violation(s) across {len(paths)} file(s)):")
        for rel, line_no, reason, snippet in findings:
            print(f"  {rel}:{line_no}: {reason}")
            print(f"    {snippet}")
        return 1

    print(f"Flat UI style check passed ({len(paths)} file(s) inspected, 0 violations).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
