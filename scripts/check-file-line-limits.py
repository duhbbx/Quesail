#!/usr/bin/env python3
"""Enforce per-category source file line limits with a strict ratchet baseline."""

from __future__ import annotations

import argparse
import json
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
BASELINE_REL = "scripts/file-line-limits-baseline.json"

DEFAULT_LIMITS: dict[str, int] = {
    "cpp_header": 800,
    "cpp_source": 1500,
    "cpp_test": 2000,
    "web_ts": 1000,
    "go": 1000,
}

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

HEADER_EXTS = {".hpp", ".h", ".hh", ".hxx"}
CPP_SOURCE_EXTS = {".cpp", ".cc", ".cxx", ".c", ".mm", ".m"}


def normalize_path(rel_path: str) -> str:
    return rel_path.replace("\\", "/").lstrip("./")


def classify_file(rel_path: str) -> str | None:
    rel_path = normalize_path(rel_path)
    parts = rel_path.split("/")
    if any(part in EXCLUDED_DIRS for part in parts[:-1]):
        return None
    top = parts[0] if len(parts) > 1 else ""
    lower = rel_path.lower()
    ext = pathlib.Path(lower).suffix

    if ext in HEADER_EXTS and top in {"include", "src", "apps", "tests", "plugins"}:
        return "cpp_header"
    if ext in CPP_SOURCE_EXTS:
        if top == "tests":
            return "cpp_test"
        if top in {"src", "apps", "plugins"}:
            return "cpp_source"
    if top == "apps" and len(parts) >= 2 and parts[1] == "web":
        if (lower.endswith(".ts") or lower.endswith(".tsx")) and not lower.endswith(".d.ts"):
            return "web_ts"
    if ext == ".go" and top in {"services", "apps", "deploy"}:
        return "go"
    return None


def count_lines_bytes(data: bytes) -> int:
    return len(data.splitlines())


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
    proc = subprocess.run(
        ["git", "show", spec],
        cwd=ROOT,
        capture_output=True,
        check=False,
    )
    if proc.returncode != 0:
        return None
    return proc.stdout


def parse_config(raw: bytes, source_label: str) -> tuple[dict[str, int], dict[str, tuple[int, str]], dict[str, int]]:
    try:
        doc = json.loads(raw.decode("utf-8"))
    except Exception as exc:
        raise ValueError(f"{source_label}: invalid JSON ({exc})") from exc

    if not isinstance(doc, dict) or doc.get("version") != 1:
        raise ValueError(f"{source_label}: expected JSON object with version=1")

    limits = dict(DEFAULT_LIMITS)
    raw_limits = doc.get("limits")
    if isinstance(raw_limits, dict):
        for k, v in raw_limits.items():
            if not isinstance(v, int) or v <= 0:
                raise ValueError(f"{source_label}: invalid limit for '{k}': {v!r}")
            limits[k] = v

    allowlist: dict[str, tuple[int, str]] = {}
    raw_allow = doc.get("allowlist", {})
    if not isinstance(raw_allow, dict):
        raise ValueError(f"{source_label}: 'allowlist' must be an object")
    for raw_path, entry in raw_allow.items():
        path = normalize_path(raw_path)
        if not isinstance(entry, dict):
            raise ValueError(f"{source_label}: allowlist['{path}'] must be an object with 'max_lines' and 'reason'")
        max_lines = entry.get("max_lines")
        reason = entry.get("reason")
        if not isinstance(max_lines, int) or max_lines <= 0:
            raise ValueError(f"{source_label}: allowlist['{path}'].max_lines must be a positive integer")
        if not isinstance(reason, str) or not reason.strip():
            raise ValueError(f"{source_label}: allowlist['{path}'].reason must be a non-empty string")
        allowlist[path] = (max_lines, reason.strip())

    baseline: dict[str, int] = {}
    raw_base = doc.get("baseline", {})
    if not isinstance(raw_base, dict):
        raise ValueError(f"{source_label}: 'baseline' must be an object")
    for raw_path, val in raw_base.items():
        path = normalize_path(raw_path)
        if not isinstance(val, int) or val <= 0:
            raise ValueError(f"{source_label}: baseline['{path}'] must be a positive integer")
        baseline[path] = val

    return limits, allowlist, baseline


def load_active_config(*, staged: bool) -> tuple[dict[str, int], dict[str, tuple[int, str]], dict[str, int]]:
    if staged:
        blob = read_git_blob(f":{BASELINE_REL}")
        if blob is not None:
            return parse_config(blob, f"staged:{BASELINE_REL}")
    baseline_file = ROOT / BASELINE_REL
    if not baseline_file.is_file():
        return dict(DEFAULT_LIMITS), {}, {}
    return parse_config(baseline_file.read_bytes(), BASELINE_REL)


def renamed_paths_map(*, staged: bool, diff_base: str | None) -> dict[str, str]:
    base = diff_base or "HEAD"
    if not staged and not git_ref_exists(base):
        return {}
    args = ["diff"]
    if staged:
        args.append("--cached")
    else:
        args.append(base)
    args.extend(["--name-status", "-M30%", "-z"])
    out = run_git(args, text=False, check=False)
    if not isinstance(out, bytes) or not out:
        return {}
    tokens = [t.decode("utf-8", errors="surrogateescape") for t in out.split(b"\x00") if t]
    renames: dict[str, str] = {}
    i = 0
    while i < len(tokens):
        status = tokens[i]
        i += 1
        if status.startswith(("R", "C")):
            if i + 1 < len(tokens):
                old_path = normalize_path(tokens[i])
                new_path = normalize_path(tokens[i + 1])
                if status.startswith("R"):
                    renames[new_path] = old_path
            i += 2
        else:
            i += 1
    return renames


def check_baseline_integrity(
    current_baseline: dict[str, int],
    *,
    staged: bool = False,
    diff_base: str | None = None,
) -> list[str]:
    base = diff_base or "HEAD"
    head_blob = read_git_blob(f"{base}:{BASELINE_REL}")
    if head_blob is None:
        return []
    _, _, head_baseline = parse_config(head_blob, f"{base}:{BASELINE_REL}")
    renames = renamed_paths_map(staged=staged, diff_base=diff_base)
    claimed_old: set[str] = set()
    errors: list[str] = []
    for path, lines in sorted(current_baseline.items()):
        if path not in head_baseline:
            old_path = renames.get(path)
            if (
                old_path is not None
                and old_path in head_baseline
                and old_path not in current_baseline
                and old_path not in claimed_old
            ):
                claimed_old.add(old_path)
                if lines > head_baseline[old_path]:
                    errors.append(
                        f"{BASELINE_REL}: baseline['{path}'] increased on rename from '{old_path}' "
                        f"({head_baseline[old_path]} -> {lines}); ratchet baselines may only decrease or be removed"
                    )
                continue
            errors.append(
                f"{BASELINE_REL}: baseline['{path}']={lines} cannot be added directly; "
                "split the file or use an allowlist entry with an explicit reason"
            )
        elif lines > head_baseline[path]:
            errors.append(
                f"{BASELINE_REL}: baseline['{path}'] increased ({head_baseline[path]} -> {lines}); "
                "ratchet baselines may only decrease or be removed"
            )
    return errors


def write_config(
    limits: dict[str, int],
    allowlist: dict[str, tuple[int, str]],
    baseline: dict[str, int],
) -> None:
    doc = {
        "version": 1,
        "limits": {k: limits[k] for k in sorted(limits) if k in DEFAULT_LIMITS}
        | {k: limits[k] for k in sorted(limits) if k not in DEFAULT_LIMITS},
        "allowlist": {
            p: {"max_lines": allowlist[p][0], "reason": allowlist[p][1]}
            for p in sorted(allowlist)
        },
        "baseline": {p: baseline[p] for p in sorted(baseline)},
    }
    ordered_limits = {k: limits[k] for k in DEFAULT_LIMITS if k in limits}
    for k in sorted(limits):
        if k not in ordered_limits:
            ordered_limits[k] = limits[k]
    doc["limits"] = ordered_limits
    out = json.dumps(doc, ensure_ascii=False, indent=2) + "\n"
    (ROOT / BASELINE_REL).write_text(out, encoding="utf-8")


def tracked_source_files() -> list[str]:
    out = run_git(["ls-files", "-z"], text=False)
    assert isinstance(out, bytes)
    files: list[str] = []
    for entry in out.split(b"\x00"):
        if not entry:
            continue
        p = entry.decode("utf-8", errors="surrogateescape")
        if classify_file(p) is not None:
            files.append(normalize_path(p))
    return sorted(set(files))


def untracked_source_files() -> list[str]:
    out = run_git(["ls-files", "--others", "--exclude-standard", "-z"], text=False)
    assert isinstance(out, bytes)
    files: list[str] = []
    for entry in out.split(b"\x00"):
        if not entry:
            continue
        p = entry.decode("utf-8", errors="surrogateescape")
        if classify_file(p) is not None:
            files.append(normalize_path(p))
    return sorted(set(files))


def staged_source_files() -> list[str]:
    out = run_git(["diff", "--cached", "--name-only", "--diff-filter=ACMR", "-z"], text=False)
    assert isinstance(out, bytes)
    files: list[str] = []
    for entry in out.split(b"\x00"):
        if not entry:
            continue
        p = entry.decode("utf-8", errors="surrogateescape")
        if classify_file(p) is not None:
            files.append(normalize_path(p))
    return sorted(set(files))


def diff_source_files(base: str | None) -> list[str]:
    args = ["diff", "--name-only", "--diff-filter=ACMR", "-z"]
    if base:
        args.append(base)
    elif git_ref_exists("HEAD"):
        args.append("HEAD")
    out = run_git(args, text=False) if (base or git_ref_exists("HEAD")) else b""
    assert isinstance(out, bytes)
    changed: set[str] = set()
    for entry in out.split(b"\x00"):
        if not entry:
            continue
        p = entry.decode("utf-8", errors="surrogateescape")
        if classify_file(p) is not None:
            changed.add(normalize_path(p))
    for p in untracked_source_files():
        changed.add(p)
    if not changed:
        return tracked_source_files()
    return sorted(changed)


def cmd_init_from_head() -> int:
    baseline_file = ROOT / BASELINE_REL
    if baseline_file.is_file():
        limits, allowlist, _ = parse_config(baseline_file.read_bytes(), BASELINE_REL)
    else:
        limits, allowlist = dict(DEFAULT_LIMITS), {}

    head_paths_raw = run_git(["ls-tree", "-r", "--name-only", "-z", "HEAD"], text=False)
    assert isinstance(head_paths_raw, bytes)
    baseline: dict[str, int] = {}
    counts: dict[str, int] = {}
    for entry in head_paths_raw.split(b"\x00"):
        if not entry:
            continue
        path = normalize_path(entry.decode("utf-8", errors="surrogateescape"))
        cat = classify_file(path)
        if cat is None or path in allowlist:
            continue
        blob = read_git_blob(f"HEAD:{path}")
        if blob is None:
            continue
        nlines = count_lines_bytes(blob)
        if nlines > limits[cat]:
            baseline[path] = nlines
            counts[cat] = counts.get(cat, 0) + 1

    write_config(limits, allowlist, baseline)
    print(f"Initialized {BASELINE_REL} from HEAD with {len(baseline)} legacy over-limit file(s):")
    for cat in DEFAULT_LIMITS:
        if counts.get(cat, 0):
            print(f"  {cat:12s} (> {limits[cat]:4d}): {counts[cat]} file(s)")
    return 0


def cmd_ratchet() -> int:
    baseline_file = ROOT / BASELINE_REL
    if not baseline_file.is_file():
        print(f"{BASELINE_REL} not found; run --init-from-head first.", file=sys.stderr)
        return 1
    limits, allowlist, baseline = parse_config(baseline_file.read_bytes(), BASELINE_REL)
    updated: dict[str, int] = {}
    tightened = 0
    removed = 0
    for path, prev in sorted(baseline.items()):
        cat = classify_file(path)
        abs_path = ROOT / path
        if cat is None or path in allowlist or not abs_path.is_file():
            removed += 1
            continue
        cur = count_lines_bytes(abs_path.read_bytes())
        if cur <= limits[cat]:
            removed += 1
        elif cur < prev:
            updated[path] = cur
            tightened += 1
        else:
            updated[path] = prev
    write_config(limits, allowlist, updated)
    print(
        f"Ratcheted {BASELINE_REL}: {tightened} tightened, {removed} removed, "
        f"{len(updated)} remaining."
    )
    return 0


def run_check(mode: str, diff_base: str | None) -> int:
    limits, allowlist, baseline = load_active_config(staged=(mode == "staged"))
    integrity_errors = check_baseline_integrity(
        baseline,
        staged=(mode == "staged"),
        diff_base=diff_base,
    )

    if mode == "staged":
        files = staged_source_files()
    elif mode == "all":
        files = sorted(set(tracked_source_files()) | set(untracked_source_files()))
    else:
        files = diff_source_files(diff_base)

    violations: list[str] = list(integrity_errors)
    tighten_hints: list[str] = []

    for path in files:
        cat = classify_file(path)
        if cat is None:
            continue
        if mode == "staged":
            data = read_git_blob(f":{path}")
            if data is None:
                continue
        else:
            abs_path = ROOT / path
            if not abs_path.is_file():
                continue
            data = abs_path.read_bytes()

        nlines = count_lines_bytes(data)
        if path in allowlist:
            max_lines, reason = allowlist[path]
            if nlines > max_lines:
                violations.append(
                    f"  FAIL {path} ({cat}): {nlines} lines > allowlist max {max_lines} ({reason})"
                )
        elif path in baseline:
            cap = baseline[path]
            if nlines > cap:
                violations.append(
                    f"  FAIL {path} ({cat}): {nlines} lines > ratchet baseline {cap} "
                    f"(category limit {limits[cat]}; +{nlines - cap} net lines over baseline)"
                )
            elif nlines < cap:
                if nlines <= limits[cat]:
                    tighten_hints.append(f"  HINT {path}: shrank to {nlines} <= limit {limits[cat]} (run --ratchet)")
                else:
                    tighten_hints.append(f"  HINT {path}: shrank {cap} -> {nlines} (run --ratchet)")
        else:
            limit = limits[cat]
            if nlines > limit:
                violations.append(
                    f"  FAIL {path} ({cat}): {nlines} lines > limit {limit}"
                )

    for hint in tighten_hints[:10]:
        print(hint)
    if len(tighten_hints) > 10:
        print(f"  ... ({len(tighten_hints) - 10} more file(s) shrank; run --ratchet)")

    if violations:
        print("File line-count limit check failed:", file=sys.stderr)
        for v in violations:
            print(v, file=sys.stderr)
        print(
            "\nHow to resolve:\n"
            "  - Prefer splitting new methods/handlers into sibling files (e.g. *_helpers.cpp) or moving inline bodies out of .hpp.\n"
            "  - For genuinely un-splittable tables or generated files, add an explicit entry to "
            f"{BASELINE_REL} under 'allowlist' with 'max_lines' and a non-empty 'reason'.",
            file=sys.stderr,
        )
        return 1

    print(f"File line-count limits check passed ({len(files)} file(s) inspected, 0 violations).")
    return 0


def cmd_top(limit_count: int, include_tests: bool) -> int:
    limits, _, baseline = load_active_config(staged=False)
    rows: list[tuple[int, str, int, int | None]] = []
    for path in tracked_source_files():
        cat = classify_file(path)
        if cat is None or (cat == "cpp_test" and not include_tests):
            continue
        abs_path = ROOT / path
        if not abs_path.is_file():
            continue
        nlines = count_lines_bytes(abs_path.read_bytes())
        rows.append((nlines, path, limits[cat], baseline.get(path)))

    rows.sort(key=lambda item: (-item[0], item[1]))
    top_rows = rows[: max(1, limit_count)]
    print(f"{'Lines':>6}  {'Limit':>5}  {'Baseline':>8}  {'Over':>6}  Path")
    print(f"{'-' * 6}  {'-' * 5}  {'-' * 8}  {'-' * 6}  {'-' * 40}")
    for nlines, path, limit, cap in top_rows:
        cap_str = str(cap) if cap is not None else "-"
        over = nlines - limit
        over_str = f"+{over}" if over > 0 else "0"
        print(f"{nlines:>6}  {limit:>5}  {cap_str:>8}  {over_str:>6}  {path}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Check source file line limits with a ratchet baseline.")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--staged", action="store_true", help="Check staged source files and staged baseline JSON.")
    group.add_argument("--diff", nargs="?", const="", default=None, metavar="BASE",
                       help="Check files changed vs BASE (default HEAD), or all tracked files when clean.")
    group.add_argument("--all", action="store_true", help="Check all tracked and untracked source files.")
    group.add_argument("--init-from-head", action="store_true", help="Generate initial baseline JSON from HEAD.")
    group.add_argument("--ratchet", action="store_true", help="Tighten baseline entries from current working tree.")
    group.add_argument("--top", type=int, default=0, metavar="N", help="Show the top N largest source files.")
    parser.add_argument("--include-tests", action="store_true", help="Include cpp_test files in --top output.")
    args = parser.parse_args()

    try:
        if args.init_from_head:
            return cmd_init_from_head()
        if args.ratchet:
            return cmd_ratchet()
        if args.top > 0:
            return cmd_top(args.top, args.include_tests)
        if args.staged:
            return run_check("staged", None)
        if args.all:
            return run_check("all", None)
        return run_check("diff", args.diff if args.diff else None)
    except Exception as exc:
        print(f"check-file-line-limits error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
