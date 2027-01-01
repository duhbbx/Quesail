#!/usr/bin/env python3
"""Run cppcheck and optional incremental clang-tidy across critical core and diff C/C++ files."""

from __future__ import annotations

import argparse
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

EXCLUDED_DIRS = {
    ".git",
    "build",
    "build-asan",
    "build-tsan",
    "_deps",
    "node_modules",
    "dist",
    "third_party",
    "vendor",
    "generated",
}

CPP_SOURCE_EXTS = {".cpp", ".cc", ".cxx", ".c"}

CRITICAL_STRICT_FILES = [
    "src/core/app_logger.cpp",
    "src/core/driver_isolation.cpp",
    "src/core/profile_store.cpp",
    "src/core/query_parameters.cpp",
    "src/core/auto_updater.cpp",
]

REPORT_EXTRA_FILES = [
    "apps/desktop/main.cpp",
]


def normalize_path(rel_path: str) -> str:
    return rel_path.replace("\\", "/").lstrip("./")


def is_analyzable_cpp_source(rel_path: str) -> bool:
    rel_path = normalize_path(rel_path)
    parts = rel_path.split("/")
    if any(part in EXCLUDED_DIRS for part in parts[:-1]):
        return False
    top = parts[0] if len(parts) > 1 else ""
    if top not in {"src", "apps", "plugins"}:
        return False
    return pathlib.Path(rel_path).suffix.lower() in CPP_SOURCE_EXTS


def git_ref_exists(ref: str) -> bool:
    proc = subprocess.run(
        ["git", "rev-parse", "--verify", "--quiet", ref],
        cwd=ROOT,
        capture_output=True,
        check=False,
    )
    return proc.returncode == 0


def changed_cpp_sources(diff_base: str | None) -> list[str]:
    changed: set[str] = set()
    ref = diff_base if diff_base and git_ref_exists(diff_base) else ("HEAD" if git_ref_exists("HEAD") else None)
    if ref:
        proc = subprocess.run(
            ["git", "diff", "--name-only", "--diff-filter=ACMR", "-z", ref],
            cwd=ROOT,
            capture_output=True,
            check=False,
        )
        if proc.returncode == 0:
            for entry in proc.stdout.split(b"\x00"):
                if not entry:
                    continue
                p = normalize_path(entry.decode("utf-8", errors="surrogateescape"))
                if is_analyzable_cpp_source(p) and (ROOT / p).is_file():
                    changed.add(p)
    return sorted(changed)


def run_cppcheck(diff_files: list[str], xml_report: str | None, max_files: int) -> int:
    cppcheck_bin = shutil.which("cppcheck")
    if not cppcheck_bin:
        print("cppcheck not found on PATH; skipping cppcheck.", file=sys.stderr)
        return 1

    base_args = [
        cppcheck_bin,
        "--std=c++20",
        "--inline-suppr",
        "--suppress=missingIncludeSystem",
        "-I", "include",
        "-I", "src/core",
        "-I", "apps/desktop",
    ]

    strict_targets = [p for p in CRITICAL_STRICT_FILES if (ROOT / p).is_file()]
    if strict_targets:
        print(f"Running strict cppcheck on {len(strict_targets)} critical file(s)...")
        proc = subprocess.run(
            [*base_args, "--error-exitcode=1", *strict_targets],
            cwd=ROOT,
            check=False,
        )
        if proc.returncode != 0:
            return proc.returncode

    report_targets: list[str] = []
    for p in [*CRITICAL_STRICT_FILES, *REPORT_EXTRA_FILES, *diff_files]:
        if p not in report_targets and (ROOT / p).is_file():
            report_targets.append(p)
        if len(report_targets) >= max_files:
            break

    if report_targets and xml_report:
        print(f"Generating cppcheck report across {len(report_targets)} file(s) -> {xml_report}")
        report_proc = subprocess.run(
            [
                *base_args,
                "--enable=warning,performance,portability",
                "--error-exitcode=0",
                "--xml",
                *report_targets,
            ],
            cwd=ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        out_path = pathlib.Path(xml_report)
        if not out_path.is_absolute():
            out_path = ROOT / out_path
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(report_proc.stderr or "", encoding="utf-8")

    return 0


def run_clang_tidy(
    diff_files: list[str],
    build_dir: str,
    max_files: int,
    strict_optional: bool = False,
    report_lines: list[str] | None = None,
) -> int:
    tidy_bin = shutil.which("clang-tidy")
    if not tidy_bin:
        print("clang-tidy not found on PATH.", file=sys.stderr)
        return 1
    compdb = pathlib.Path(build_dir)
    if not compdb.is_absolute():
        compdb = ROOT / compdb
    if not (compdb / "compile_commands.json").is_file():
        print(f"compile_commands.json not found in {compdb}; configure CMake with CMAKE_EXPORT_COMPILE_COMMANDS=ON.", file=sys.stderr)
        return 1

    targets = diff_files[:max_files]
    if not targets:
        print("No changed C/C++ implementation files to inspect with clang-tidy.")
        return 0

    extra_args: list[str] = []
    if strict_optional:
        extra_args.append(
            "--checks=-*,bugprone-unchecked-optional-access,bugprone-use-after-move,clang-analyzer-core.NullDereference"
        )

    print(f"Running clang-tidy on {len(targets)} file(s)...")
    rc = 0
    for path in targets:
        proc = subprocess.run(
            [tidy_bin, "-p", str(compdb), *extra_args, path],
            cwd=ROOT,
            capture_output=report_lines is not None,
            text=report_lines is not None,
            check=False,
        )
        if report_lines is not None:
            combined = (proc.stdout or "") + (proc.stderr or "")
            if combined.strip():
                print(combined, end="" if combined.endswith("\n") else "\n")
                report_lines.append(f"=== clang-tidy: {path} ===\n{combined}")
        if proc.returncode != 0:
            rc = proc.returncode
    return rc


def run_clazy(
    diff_files: list[str],
    build_dir: str,
    max_files: int,
    report_lines: list[str] | None = None,
) -> int:
    clazy_bin = shutil.which("clazy-standalone")
    if not clazy_bin:
        print("clazy-standalone not found on PATH.", file=sys.stderr)
        return 1
    compdb = pathlib.Path(build_dir)
    if not compdb.is_absolute():
        compdb = ROOT / compdb
    if not (compdb / "compile_commands.json").is_file():
        print(f"compile_commands.json not found in {compdb}; configure CMake with CMAKE_EXPORT_COMPILE_COMMANDS=ON.", file=sys.stderr)
        return 1

    qt_targets = [p for p in diff_files if p.startswith("apps/desktop/") and p.endswith(".cpp")][:max_files]
    if not qt_targets:
        print("No changed apps/desktop/*.cpp files to inspect with clazy-standalone.")
        return 0

    print(f"Running clazy-standalone on {len(qt_targets)} desktop file(s)...")
    checks = "level0,lambda-in-connect,connect-by-name,incorrect-emit,qstring-arg"
    rc = 0
    for path in qt_targets:
        proc = subprocess.run(
            [clazy_bin, f"-checks={checks}", "-p", str(compdb), path],
            cwd=ROOT,
            capture_output=report_lines is not None,
            text=report_lines is not None,
            check=False,
        )
        if report_lines is not None:
            combined = (proc.stdout or "") + (proc.stderr or "")
            if combined.strip():
                print(combined, end="" if combined.endswith("\n") else "\n")
                report_lines.append(f"=== clazy: {path} ===\n{combined}")
        if proc.returncode != 0:
            rc = proc.returncode
    return rc


def main() -> int:
    parser = argparse.ArgumentParser(description="Run C++ static analysis (cppcheck / clang-tidy / clazy).")
    parser.add_argument("--diff", default="HEAD~1", help="Diff base ref for changed C/C++ files (default HEAD~1).")
    parser.add_argument("--cppcheck", action="store_true", help="Run cppcheck checks.")
    parser.add_argument("--clang-tidy", action="store_true", help="Run clang-tidy on changed files.")
    parser.add_argument("--strict-optional", action="store_true", help="Enable strict std::optional / use-after-move / null-deref checks for clang-tidy.")
    parser.add_argument("--clazy", action="store_true", help="Run clazy-standalone Qt checks on changed apps/desktop/*.cpp files.")
    parser.add_argument("--files", nargs="*", default=[], help="Explicit fallback files when --diff has no changes.")
    parser.add_argument("--build-dir", default="build", help="CMake build directory with compile_commands.json.")
    parser.add_argument("--xml-report", default="", help="Optional XML output path for advisory cppcheck report.")
    parser.add_argument("--report", default="", help="Optional combined text report output for clang-tidy / clazy.")
    parser.add_argument("--max-files", type=int, default=30, help="Maximum changed files per run (default 30).")
    args = parser.parse_args()

    if not args.cppcheck and not args.clang_tidy and not args.clazy:
        parser.error("Specify at least one of --cppcheck, --clang-tidy, or --clazy")

    diff_files = changed_cpp_sources(args.diff)
    if not diff_files and args.files:
        diff_files = [normalize_path(p) for p in args.files if (ROOT / normalize_path(p)).is_file()]
    elif not diff_files and (args.clang_tidy or args.clazy):
        fallback = [
            "apps/desktop/connection_controller.cpp",
            "apps/desktop/scope_catalog_service.cpp",
            "apps/desktop/dictionary_wizard.cpp",
        ]
        diff_files = [p for p in fallback if (ROOT / p).is_file()]

    report_lines: list[str] | None = [] if args.report else None
    overall_rc = 0
    if args.cppcheck:
        rc = run_cppcheck(diff_files, args.xml_report or None, max(1, args.max_files))
        if rc != 0:
            overall_rc = rc
    if args.clang_tidy:
        rc = run_clang_tidy(diff_files, args.build_dir, max(1, args.max_files), args.strict_optional, report_lines)
        if rc != 0:
            overall_rc = rc
    if args.clazy:
        rc = run_clazy(diff_files, args.build_dir, max(1, args.max_files), report_lines)
        if rc != 0:
            overall_rc = rc

    if args.report:
        out_path = pathlib.Path(args.report)
        if not out_path.is_absolute():
            out_path = ROOT / out_path
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text("\n".join(report_lines or []) + "\n", encoding="utf-8")

    return overall_rc


if __name__ == "__main__":
    raise SystemExit(main())
