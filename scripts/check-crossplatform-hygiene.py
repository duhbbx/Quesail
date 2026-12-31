#!/usr/bin/env python3
"""Cross-platform build hygiene checks:
  A) Explicit standard C++ headers (<stdexcept>, <iterator>, <cmath>, <cstdint>)
     for symbols that Apple Clang pulls in transitively but GCC/MSVC/MinGW reject.
  B) Windows system DLL allowlist sync between CMake Win32 link lines and
     scripts/package-windows7.py + scripts/deploy-windows-native-deps.py.
"""

from __future__ import annotations

import argparse
import ast
import importlib.util
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
CHECK_ROOTS = ("apps", "src", "include", "tests")
ALLOWED_EXTS = {".cpp", ".hpp", ".h", ".cc", ".cxx", ".mm"}
ALLOW_MARKER_RE = re.compile(r"(?://|/\*)\s*iwyu-allow\s*:")
HUNK_RE = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,\d+)? @@")

# Header -> regex for symbols requiring explicit include.
STD_HEADER_RULES: list[tuple[str, re.Pattern[str], str]] = [
    (
        "stdexcept",
        re.compile(
            r"\bstd::(?:runtime_error|invalid_argument|logic_error|out_of_range|"
            r"overflow_error|underflow_error|domain_error|range_error|length_error)\b"
        ),
        "<stdexcept>",
    ),
    (
        "iterator",
        re.compile(r"\bstd::(?:prev|next|distance|advance|back_inserter|front_inserter|inserter|make_move_iterator)\b"),
        "<iterator>",
    ),
    (
        "cmath",
        re.compile(
            r"\bstd::(?:abs|fabs|ceil|floor|round|trunc|sqrt|pow|log|log2|log10|"
            r"exp|sin|cos|tan|isnan|isinf|isfinite|fmod|hypot|llround)\b"
        ),
        "<cmath>",
    ),
    (
        "cstdint",
        re.compile(r"\bstd::(?:u?int(?:8|16|32|64)_t|intptr_t|uintptr_t|size_t)\b"),
        "<cstdint>",
    ),
]

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]')
# CMake Win32 link libraries that map to Windows system DLLs (not vendored deps).
NON_SYSTEM_CMAKE_TOKENS = {
    "PRIVATE", "PUBLIC", "INTERFACE", "quesail_core", "quesail_desktop",
    "quesail_desktop_ui", "quesail_desktop_editor", "quesail_desktop_infra",
    "quesail_desktop_transfer", "quesail_desktop_design", "quesail_vterm",
    "libssh2", "libmariadb", "libpq", "OpenSSL", "ZLIB", "Threads", "SQLite",
}


def strip_comments_and_strings(text: str) -> list[str]:
    out: list[str] = []
    cur: list[str] = []
    i = 0
    n = len(text)
    in_line = False
    in_block = False
    in_str = False
    in_char = False
    esc = False

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == "\n":
            in_line = False
            in_str = False
            in_char = False
            esc = False
            out.append("".join(cur))
            cur.clear()
            i += 1
            continue
        if in_line:
            i += 1
            continue
        if in_block:
            if ch == "*" and nxt == "/":
                in_block = False
                i += 2
            else:
                i += 1
            continue
        if in_str:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
            i += 1
            continue
        if in_char:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == "'":
                in_char = False
            i += 1
            continue
        if ch == "/" and nxt == "/":
            in_line = True
            i += 2
            continue
        if ch == "/" and nxt == "*":
            in_block = True
            i += 2
            continue
        if ch == '"':
            in_str = True
            cur.append('"')
            i += 1
            continue
        if ch == "'":
            in_char = True
            cur.append("'")
            i += 1
            continue
        cur.append(ch)
        i += 1
    out.append("".join(cur))
    return out


def collect_includes_with_same_stem(root: pathlib.Path, rel: str, text: str) -> set[str]:
    includes: set[str] = set()
    for line in text.splitlines():
        m = INCLUDE_RE.match(line)
        if m:
            includes.add(m.group(1))
    # Allow explicit header inclusion in the matching same-stem .hpp/.h file.
    p = pathlib.PurePosixPath(rel)
    if p.suffix in {".cpp", ".cc", ".cxx", ".mm"}:
        stem = p.stem
        candidates = [
            root / p.parent / f"{stem}.hpp",
            root / p.parent / f"{stem}.h",
        ]
        # Also handle src/<mod>/foo.cpp -> include/quesail/foo.hpp
        if len(p.parts) >= 2 and p.parts[0] == "src":
            sub = pathlib.PurePosixPath(*p.parts[1:-1])
            candidates.append(root / "include" / "quesail" / sub / f"{stem}.hpp")
            candidates.append(root / "include" / "quesail" / f"{stem}.hpp")
        for cand in candidates:
            if cand.is_file():
                for line in cand.read_text(encoding="utf-8", errors="replace").splitlines():
                    m = INCLUDE_RE.match(line)
                    if m:
                        includes.add(m.group(1))
    return includes


def has_header(includes: set[str], header: str) -> bool:
    for inc in includes:
        base = pathlib.PurePosixPath(inc).name
        if base == header or (header == "cstdint" and base in ("stdint.h", "cinttypes")):
            return True
        if header == "cmath" and base == "math.h":
            return True
    return False


def check_std_headers_text(
    root: pathlib.Path,
    rel: str,
    content: str,
    target_lines: set[int] | None = None,
) -> list[tuple[str, int, str]]:
    raw_lines = content.splitlines()
    code_lines = strip_comments_and_strings(content)
    includes = collect_includes_with_same_stem(root, rel, content)
    findings: list[tuple[str, int, str]] = []
    reported: set[str] = set()

    for lineno, raw_line in enumerate(raw_lines, start=1):
        if target_lines is not None and lineno not in target_lines:
            continue
        if ALLOW_MARKER_RE.search(raw_line):
            continue
        code_line = code_lines[lineno - 1] if lineno - 1 < len(code_lines) else ""
        if not code_line.strip() or code_line.lstrip().startswith("#"):
            continue
        for header, pattern, display in STD_HEADER_RULES:
            if header in reported or has_header(includes, header):
                continue
            if pattern.search(code_line):
                # Allow <cstddef> for std::size_t specifically.
                if header == "cstdint" and "std::size_t" in code_line and has_header(includes, "cstddef"):
                    continue
                if header == "cstdint" and not re.search(r"\bstd::(?:u?int(?:8|16|32|64)_t|intptr_t|uintptr_t)\b", code_line):
                    if has_header(includes, "cstddef"):
                        continue
                findings.append(
                    (
                        rel,
                        lineno,
                        f"Missing explicit #include {display} (GCC/MSVC/MinGW may not pull it in transitively)",
                    )
                )
                reported.add(header)

    if pathlib.PurePosixPath(rel).suffix in (".hpp", ".h") and "QStringList" not in reported:
        has_local_include = bool(re.search(r'^\s*#\s*include\s*"', content, re.MULTILINE))
        has_qt_umbrella = bool(
            re.search(r"^\s*#\s*include\s*<Qt(?:Core|Gui|Widgets|Network)>", content, re.MULTILINE)
        )
        if not has_local_include and not has_qt_umbrella and not has_header(includes, "QStringList"):
            for lineno, raw_line in enumerate(raw_lines, start=1):
                if target_lines is not None and lineno not in target_lines:
                    continue
                if ALLOW_MARKER_RE.search(raw_line):
                    continue
                code_line = code_lines[lineno - 1] if lineno - 1 < len(code_lines) else ""
                if not code_line.strip() or code_line.lstrip().startswith("#"):
                    continue
                if re.search(r"\bQStringList\b", code_line):
                    findings.append(
                        (
                            rel,
                            lineno,
                            "Missing explicit #include <QStringList> in leaf header (Qt 5.15 / MinGW without PCH may not pull it in transitively)",
                        )
                    )
                    reported.add("QStringList")
                    break
    return findings


def extract_set_literal_from_python(path: pathlib.Path, var_name: str) -> set[str]:
    tree = ast.parse(path.read_text(encoding="utf-8", errors="replace"), filename=str(path))
    for node in ast.walk(tree):
        if isinstance(node, ast.Assign):
            for target in node.targets:
                if isinstance(target, ast.Name) and target.id == var_name:
                    val = node.value
                    if isinstance(val, ast.Set):
                        out: set[str] = set()
                        for elt in val.elts:
                            if isinstance(elt, ast.Constant) and isinstance(elt.value, str):
                                out.add(elt.value.lower())
                        return out
    return set()


def extract_win32_system_libs_from_cmake(root: pathlib.Path) -> list[tuple[str, int, str]]:
    """Find bare Windows system library names linked inside WIN32 / Windows CMake blocks."""
    files: list[pathlib.Path] = []
    cmakelists = root / "CMakeLists.txt"
    if cmakelists.is_file():
        files.append(cmakelists)
    cmake_dir = root / "cmake"
    if cmake_dir.is_dir():
        files.extend(sorted(cmake_dir.glob("*.cmake")))

    win_block_re = re.compile(r"^\s*(?:if|elseif)\s*\(.*\bWIN32\b", re.IGNORECASE)
    if_re = re.compile(r"^\s*if\s*\(", re.IGNORECASE)
    else_re = re.compile(r"^\s*else\s*\(", re.IGNORECASE)
    elseif_re = re.compile(r"^\s*elseif\s*\(", re.IGNORECASE)
    endif_re = re.compile(r"^\s*endif\s*\(", re.IGNORECASE)
    link_re = re.compile(r"\btarget_link_libraries\s*\(([^)]+)\)", re.DOTALL)

    libs: list[tuple[str, int, str]] = []
    for path in files:
        rel = path.relative_to(root).as_posix()
        text = path.read_text(encoding="utf-8", errors="replace")
        is_windows_only_file = "windows" in path.name.lower()
        lines = text.splitlines()
        stack: list[bool] = []
        in_link = False
        buf: list[str] = []
        buf_start = 0

        for lineno, line in enumerate(lines, start=1):
            stripped = re.sub(r"#.*$", "", line).strip()
            if not stripped:
                continue
            if win_block_re.match(stripped):
                stack.append(True)
                continue
            if elseif_re.match(stripped):
                if stack:
                    stack[-1] = bool(win_block_re.match(stripped))
                continue
            if else_re.match(stripped):
                if stack:
                    stack[-1] = False
                continue
            if if_re.match(stripped):
                stack.append(False)
                continue
            if endif_re.match(stripped):
                if stack:
                    stack.pop()
                continue

            in_win32 = is_windows_only_file or any(stack)
            if not in_win32:
                continue
            if not in_link and "target_link_libraries(" in stripped:
                in_link = True
                buf = [stripped]
                buf_start = lineno
            elif in_link:
                buf.append(stripped)

            if in_link and ")" in stripped:
                joined = " ".join(buf)
                m = link_re.search(joined)
                if m:
                    tokens = m.group(1).split()
                    # First token is target name.
                    for tok in tokens[1:]:
                        if tok in NON_SYSTEM_CMAKE_TOKENS:
                            continue
                        if "::" in tok or "$" in tok or tok.startswith("-"):
                            continue
                        if not re.match(r"^[A-Za-z0-9_]+(?:\.lib)?$", tok):
                            continue
                        low = tok.lower()
                        if low.endswith(".lib"):
                            low = low[:-4]
                        libs.append((rel, buf_start, f"{low}.dll"))
                in_link = False
                buf = []
    return libs


def check_windows_dll_allowlists(root: pathlib.Path) -> list[str]:
    win7_script = root / "scripts" / "package-windows7.py"
    modern_script = root / "scripts" / "deploy-windows-native-deps.py"
    if not win7_script.is_file() or not modern_script.is_file():
        return []

    win7_allow = extract_set_literal_from_python(win7_script, "system")
    modern_allow = extract_set_literal_from_python(modern_script, "SYSTEM_DLLS")
    cmake_libs = extract_win32_system_libs_from_cmake(root)

    issues: list[str] = []
    seen_win7: set[str] = set()
    seen_modern: set[str] = set()
    for rel, lineno, dll in cmake_libs:
        if dll not in win7_allow and dll not in seen_win7:
            issues.append(
                f"{rel}:{lineno}: Win32 system DLL '{dll}' is missing from scripts/package-windows7.py system allowlist"
            )
            seen_win7.add(dll)
        if dll not in modern_allow and dll not in seen_modern:
            issues.append(
                f"{rel}:{lineno}: Win32 system DLL '{dll}' is missing from scripts/deploy-windows-native-deps.py SYSTEM_DLLS allowlist"
            )
            seen_modern.add(dll)
    return issues


def is_checked_relpath(rel: str) -> bool:
    p = pathlib.PurePosixPath(rel)
    return bool(p.parts) and p.parts[0] in CHECK_ROOTS and p.suffix in ALLOWED_EXTS


def added_lines_from_diff(root: pathlib.Path, diff_args: list[str], staged: bool) -> dict[str, set[int]]:
    cmd = ["git", "-C", str(root), "diff", "--no-color", "-U0", *diff_args, "--", *CHECK_ROOTS]
    raw = subprocess.check_output(cmd).decode("utf-8", errors="replace")
    added: dict[str, set[int]] = {}
    current_file: str | None = None
    cur_line = 0

    for line in raw.splitlines():
        if line.startswith("+++ b/"):
            rel = line[6:].strip()
            current_file = rel if is_checked_relpath(rel) else None
            continue
        if line.startswith("+++ "):
            current_file = None
            continue
        m = HUNK_RE.match(line)
        if m:
            cur_line = int(m.group(1))
            continue
        if current_file is None:
            continue
        if line.startswith("+") and not line.startswith("+++"):
            added.setdefault(current_file, set()).add(cur_line)
            cur_line += 1
        elif line.startswith("-") and not line.startswith("---"):
            continue
        elif line.startswith(" "):
            cur_line += 1

    if not staged:
        untracked = subprocess.check_output(
            ["git", "-C", str(root), "ls-files", "--others", "--exclude-standard", "--", *CHECK_ROOTS]
        ).decode("utf-8", errors="replace").splitlines()
        for rel in untracked:
            rel = rel.strip()
            if is_checked_relpath(rel):
                added[rel] = set()
    return added


def check_jdbc_bridge_guards(root: pathlib.Path) -> list[str]:
    """Ensure #include '...jdbc_bridge.hpp' in src/core/ and apps/ is guarded by #ifdef QUESAIL_HAS_JDBC."""
    issues: list[str] = []
    jdbc_inc_re = re.compile(r'^\s*#\s*include\s*[<"](?:[^>"]*/)?jdbc_bridge\.hpp[>"]')
    pp_if_re = re.compile(r"^\s*#\s*(?:if|ifdef|ifndef)\b")
    pp_jdbc_re = re.compile(r"^\s*#\s*(?:ifdef\s+QUESAIL_HAS_JDBC\b|if\b.*\bdefined\s*\(\s*QUESAIL_HAS_JDBC\s*\))")
    pp_else_re = re.compile(r"^\s*#\s*else\b")
    pp_elif_re = re.compile(r"^\s*#\s*elif\b")
    pp_endif_re = re.compile(r"^\s*#\s*endif\b")
    for base in ("src/core", "apps"):
        base_dir = root / base
        if not base_dir.is_dir():
            continue
        for path in sorted(base_dir.rglob("*")):
            if path.suffix not in ALLOWED_EXTS or not path.is_file():
                continue
            rel = path.relative_to(root).as_posix()
            stack: list[bool] = []
            for lineno, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), start=1):
                if pp_if_re.match(line):
                    stack.append(bool(pp_jdbc_re.match(line)))
                    continue
                if pp_elif_re.match(line):
                    if stack:
                        stack[-1] = bool(pp_jdbc_re.match(line))
                    continue
                if pp_else_re.match(line):
                    if stack:
                        stack[-1] = False
                    continue
                if pp_endif_re.match(line):
                    if stack:
                        stack.pop()
                    continue
                if jdbc_inc_re.match(line) and not any(stack):
                    issues.append(
                        f"{rel}:{lineno}: Including jdbc_bridge.hpp requires #ifdef QUESAIL_HAS_JDBC guard (fails to link on non-JDK builds)"
                    )
    return issues


def check_offline_driver_catalog(root: pathlib.Path) -> list[str]:
    script = root / "scripts" / "bundle-offline-drivers.py"
    catalog = root / "src" / "core" / "driver_packages.cpp"
    if not script.is_file() or not catalog.is_file():
        return []
    spec = importlib.util.spec_from_file_location("quesail_bundle_offline_drivers", script)
    if spec is None or spec.loader is None:
        return [f"scripts/bundle-offline-drivers.py: failed to load module spec"]
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    try:
        spec.loader.exec_module(mod)
        mod.parse_driver_catalog(root)
    except Exception as exc:
        return [f"scripts/bundle-offline-drivers.py vs src/core/driver_packages.cpp: {exc}"]
    finally:
        sys.modules.pop(spec.name, None)
    return []


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--staged", action="store_true", help="Check staged additions for missing explicit std headers")
    group.add_argument("--diff", nargs="?", const="HEAD", default=None, help="Check diff additions against ref (default: HEAD)")
    group.add_argument("--all", action="store_true", help="Check all source files under apps/, src/, include/, tests/")
    parser.add_argument("--root", default=str(ROOT), help="Repository root to scan")
    args = parser.parse_args()

    root = pathlib.Path(args.root).resolve()
    header_findings: list[tuple[str, int, str]] = []
    checked_count = 0

    if args.all:
        for base in CHECK_ROOTS:
            base_dir = root / base
            if not base_dir.is_dir():
                continue
            for path in sorted(base_dir.rglob("*")):
                if path.suffix in ALLOWED_EXTS and path.is_file():
                    rel = path.relative_to(root).as_posix()
                    content = path.read_text(encoding="utf-8", errors="replace")
                    checked_count += 1
                    header_findings.extend(check_std_headers_text(root, rel, content, None))
    else:
        staged = bool(args.staged)
        diff_args = ["--cached"] if staged else [args.diff or "HEAD"]
        changed = added_lines_from_diff(root, diff_args, staged=staged)
        for rel, line_set in sorted(changed.items()):
            checked_count += 1
            if staged:
                raw_bytes = subprocess.check_output(["git", "-C", str(root), "show", f":{rel}"])
                content = raw_bytes.decode("utf-8", errors="replace")
            else:
                path = root / rel
                if not path.is_file():
                    continue
                content = path.read_text(encoding="utf-8", errors="replace")
            header_findings.extend(check_std_headers_text(root, rel, content, line_set or None))

    dll_issues = check_windows_dll_allowlists(root)
    jdbc_issues = check_jdbc_bridge_guards(root)
    driver_catalog_issues = check_offline_driver_catalog(root)

    if header_findings or dll_issues or jdbc_issues or driver_catalog_issues:
        print(
            f"Found {len(header_findings)} std-header issue(s), "
            f"{len(dll_issues)} Windows DLL allowlist issue(s), "
            f"{len(jdbc_issues)} unguarded jdbc_bridge.hpp issue(s), "
            f"and {len(driver_catalog_issues)} offline driver catalog issue(s):"
        )
        for rel, lineno, msg in header_findings:
            print(f"  - {rel}:{lineno}: {msg}")
        for msg in dll_issues:
            print(f"  - {msg}")
        for msg in jdbc_issues:
            print(f"  - {msg}")
        for msg in driver_catalog_issues:
            print(f"  - {msg}")
        return 1

    print(
        f"Cross-platform hygiene check passed ({checked_count} file(s) inspected, "
        f"Windows DLL allowlists in sync, jdbc_bridge.hpp guarded, offline driver catalog synced)."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
