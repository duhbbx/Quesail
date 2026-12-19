#!/usr/bin/env python3
"""Parse Clang/GCC/MSVC compiler warnings and enforce a baseline ratchet."""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from collections import Counter
from pathlib import Path
from typing import Iterable

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BASELINE = ROOT / "scripts" / "compiler-warnings-baseline.json"

EXCLUDED_MARKERS = (
    "/_deps/",
    "/third_party/",
    "/vendor/",
    "/opt/homebrew/",
    "/Applications/Xcode.app/",
    "/usr/include/",
    "/usr/lib/",
)

GCC_CLANG_RE = re.compile(
    r"^(?P<file>[^:\r\n]+?):(?P<line>\d+):(?P<col>\d+):\s*warning:\s*(?P<msg>.*?)(?:\s+\[(?P<flag>-W[^\]]+)\])?$"
)
MSVC_RE = re.compile(
    r"^(?P<file>[A-Za-z]:\\[^(\r\n]+?|[^(\r\n]+?)\((?P<line>\d+)(?:,\d+)?\):\s*warning\s+(?P<code>C\d+):\s*(?P<msg>.*)$"
)


def normalize_warning_path(raw: str, root: Path = ROOT, build_dir: Path | None = None) -> str | None:
    candidate = raw.strip().replace("\\", "/")
    if not candidate:
        return None
    if any(marker in candidate for marker in EXCLUDED_MARKERS):
        return None
    if candidate.startswith("/usr/") and not candidate.startswith(str(root)):
        return None

    path = Path(candidate)
    if not path.is_absolute():
        if build_dir is not None and (build_dir / path).exists():
            path = (build_dir / path).resolve()
        else:
            path = (root / path).resolve()
    else:
        path = path.resolve()

    resolved = path.as_posix()
    if any(marker in resolved for marker in EXCLUDED_MARKERS):
        return None
    try:
        rel = path.relative_to(root.resolve()).as_posix()
    except ValueError:
        return None
    if rel.startswith(("build/", "build-asan/", "build-tsan/", "build-cov/", "dist/")):
        return None
    return rel


def parse_warnings(
    lines: Iterable[str],
    root: Path = ROOT,
    build_dir: Path | None = None,
) -> dict[str, dict[str, int]]:
    """Return nested mapping {relative_file: {warning_flag_or_code: count}}."""
    counts: dict[str, Counter[str]] = {}
    for line in lines:
        text = line.strip()
        if "warning" not in text:
            continue
        flag = "other"
        raw_file = ""
        m = GCC_CLANG_RE.match(text)
        if m:
            raw_file = m.group("file")
            flag = m.group("flag") or "other"
        else:
            mm = MSVC_RE.match(text)
            if not mm:
                continue
            raw_file = mm.group("file")
            flag = mm.group("code")
        rel = normalize_warning_path(raw_file, root=root, build_dir=build_dir)
        if rel is None:
            continue
        counts.setdefault(rel, Counter())[flag] += 1
    return {file_path: dict(sorted(counter.items())) for file_path, counter in sorted(counts.items())}


def total_warnings(counts: dict[str, dict[str, int]]) -> int:
    return sum(sum(flags.values()) for flags in counts.values())


def file_totals(counts: dict[str, dict[str, int]]) -> dict[str, int]:
    return {f: sum(flags.values()) for f, flags in sorted(counts.items())}


def load_baseline(path: Path) -> dict:
    if not path.is_file():
        return {"version": 1, "total_max": 0, "files": {}}
    return json.loads(path.read_text(encoding="utf-8"))


def evaluate_ratchet(
    counts: dict[str, dict[str, int]],
    baseline: dict,
) -> tuple[bool, list[str]]:
    errors: list[str] = []
    base_files: dict[str, int] = {k: int(v) for k, v in baseline.get("files", {}).items()}
    base_total = int(baseline.get("total_max", 0))
    actual_files = file_totals(counts)
    actual_total = sum(actual_files.values())

    for rel, actual in actual_files.items():
        allowed = base_files.get(rel, 0)
        if actual > allowed:
            flags_summary = ", ".join(f"{k}={v}" for k, v in counts[rel].items())
            errors.append(
                f"{rel}: {actual} warning(s) exceeds baseline {allowed} ({flags_summary})"
            )
    if actual_total > base_total:
        errors.append(
            f"Total warning count {actual_total} exceeds baseline total_max {base_total}"
        )
    return (len(errors) == 0, errors)


def ratchet_baseline(
    counts: dict[str, dict[str, int]],
    baseline: dict,
    reset: bool = False,
) -> dict:
    actual_files = file_totals(counts)
    actual_total = sum(actual_files.values())
    if reset or not baseline.get("files") and int(baseline.get("total_max", 0)) == 0:
        return {
            "version": 1,
            "total_max": actual_total,
            "files": actual_files,
        }
    base_files: dict[str, int] = {k: int(v) for k, v in baseline.get("files", {}).items()}
    new_files: dict[str, int] = {}
    for rel, allowed in base_files.items():
        actual = actual_files.get(rel, 0)
        if actual > 0:
            new_files[rel] = min(allowed, actual)
    new_total = min(int(baseline.get("total_max", actual_total)), sum(new_files.values()))
    return {
        "version": 1,
        "total_max": new_total,
        "files": dict(sorted(new_files.items())),
    }


def render_markdown(counts: dict[str, dict[str, int]], baseline: dict, errors: list[str]) -> str:
    actual_total = total_warnings(counts)
    base_total = int(baseline.get("total_max", 0))
    status = "PASS" if not errors else "FAIL"
    lines = [
        f"### Compiler Warning Ratchet: {status}",
        "",
        f"- Warnings observed: **{actual_total}** (baseline max: **{base_total}**)",
        f"- Files with warnings: **{len(counts)}**",
    ]
    if counts:
        by_flag: Counter[str] = Counter()
        for flags in counts.values():
            by_flag.update(flags)
        lines.extend(["", "| Warning Flag | Count |", "|---|---:|"])
        for flag, cnt in by_flag.most_common(15):
            lines.append(f"| `{flag}` | {cnt} |")
    if errors:
        lines.extend(["", "**Regressions:**"])
        for err in errors:
            lines.append(f"- {err}")
    return "\n".join(lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description="Check compiler warnings against a baseline ratchet.")
    src = parser.add_mutually_exclusive_group(required=True)
    src.add_argument("--log", type=Path, help="Read compiler output from log file")
    src.add_argument("--stdin", action="store_true", help="Read compiler output from stdin")
    src.add_argument("--build-dir", type=Path, help="Run cmake --build on this directory and parse output")
    parser.add_argument("--target", action="append", default=[], help="Optional CMake target(s) for --build-dir")
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE, help="Baseline JSON file path")
    parser.add_argument("--check", action="store_true", help="Fail if warnings exceed baseline")
    parser.add_argument("--ratchet", action="store_true", help="Tighten baseline JSON using observed warnings")
    parser.add_argument("--reset", action="store_true", help="Allow --ratchet to overwrite baseline from scratch")
    parser.add_argument("--markdown-out", type=Path, help="Write Markdown summary")
    parser.add_argument("--json-out", type=Path, help="Write JSON report")
    args = parser.parse_args()

    build_dir: Path | None = None
    if args.log is not None:
        raw_text = args.log.read_text(encoding="utf-8", errors="replace")
        lines = raw_text.splitlines()
    elif args.stdin:
        lines = sys.stdin.read().splitlines()
    else:
        build_dir = args.build_dir.resolve()
        cmd = ["cmake", "--build", str(build_dir)]
        if args.target:
            cmd.extend(["--target", *args.target])
        proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
        lines = (proc.stdout + "\n" + proc.stderr).splitlines()
        if proc.returncode != 0:
            sys.stderr.write(proc.stderr)
            print(f"ERROR: build failed with exit code {proc.returncode}", file=sys.stderr)
            return proc.returncode

    counts = parse_warnings(lines, root=ROOT, build_dir=build_dir)
    baseline = load_baseline(args.baseline)

    if args.ratchet:
        updated = ratchet_baseline(counts, baseline, reset=args.reset)
        args.baseline.write_text(json.dumps(updated, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        baseline = updated
        print(f"Updated warning baseline {args.baseline} (total_max={updated['total_max']}, files={len(updated['files'])}).")

    ok, errors = evaluate_ratchet(counts, baseline)
    md = render_markdown(counts, baseline, errors)
    if args.markdown_out:
        args.markdown_out.parent.mkdir(parents=True, exist_ok=True)
        args.markdown_out.write_text(md, encoding="utf-8")
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(
            json.dumps(
                {
                    "ok": ok,
                    "total": total_warnings(counts),
                    "baseline_total_max": int(baseline.get("total_max", 0)),
                    "warnings": counts,
                    "errors": errors,
                },
                indent=2,
                sort_keys=True,
            )
            + "\n",
            encoding="utf-8",
        )

    if args.check and not ok:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1
    print(f"Compiler warning check passed ({total_warnings(counts)} warning(s), baseline max {baseline.get('total_max', 0)}).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
