#!/usr/bin/env python3
"""Collect, summarize, diff-check, and ratchet C++ and Go code coverage."""

from __future__ import annotations

import argparse
import dataclasses
import glob
import json
import os
import pathlib
import platform
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_BASELINE_PATH = ROOT / "scripts" / "coverage-baseline.json"
DEFAULT_LABEL_REGEX = "^(sql|unit|desktop-offscreen)$"

DIFF_THRESHOLDS_PCT: dict[str, float] = {
    "sql_compiler": 80.0,
    "sql_optimizer": 80.0,
    "core": 70.0,
    "desktop": 50.0,
    "drivers": 40.0,
    "go_services": 60.0,
    "go_workers": 60.0,
    "go_terraform": 60.0,
    "web": 60.0,
    "java_bridge": 60.0,
}

LAYER_ORDER = [
    "sql_compiler",
    "sql_optimizer",
    "core",
    "drivers",
    "desktop",
    "tools",
    "go_services",
    "go_workers",
    "go_terraform",
    "web",
    "java_bridge",
]


@dataclasses.dataclass
class FileCoverage:
    instrumented: set[int] = dataclasses.field(default_factory=set)
    covered: set[int] = dataclasses.field(default_factory=set)
    branches_total: int = 0
    branches_covered: int = 0
    branch_map: dict[tuple[int, int, int], bool] = dataclasses.field(default_factory=dict)


@dataclasses.dataclass
class LayerStats:
    covered_lines: int = 0
    total_lines: int = 0
    covered_branches: int = 0
    total_branches: int = 0

    @property
    def pct(self) -> float:
        if self.total_lines <= 0:
            return 0.0
        return round(100.0 * self.covered_lines / self.total_lines, 2)

    @property
    def branch_pct(self) -> float:
        if self.total_branches <= 0:
            return 0.0
        return round(100.0 * self.covered_branches / self.total_branches, 2)


def normalize_rel_path(raw_path: str) -> str | None:
    p = pathlib.Path(raw_path)
    if p.is_absolute():
        try:
            rel = p.resolve().relative_to(ROOT.resolve()).as_posix()
        except ValueError:
            return None
    else:
        rel = p.as_posix().lstrip("./")
    if (
        not rel
        or rel.startswith("../")
        or "/_deps/" in rel
        or "_deps/" in rel
        or "_autogen/" in rel
        or rel.startswith("build")
        or rel.startswith("tests/")
    ):
        return None
    return rel


def classify_layer(rel_path: str) -> str | None:
    if rel_path.endswith(".go"):
        if rel_path.startswith("services/"):
            return "go_services"
        if rel_path.startswith("apps/tools/"):
            return "go_workers"
        if rel_path.startswith("deploy/terraform/"):
            return "go_terraform"
        return None
    if rel_path.endswith(".java") and rel_path.startswith("src/drivers/jdbc/"):
        return "java_bridge"
    if (rel_path.endswith(".ts") or rel_path.endswith(".tsx")) and rel_path.startswith("apps/web/src/"):
        if "/__tests__/" in rel_path or rel_path.endswith(".test.ts") or rel_path.endswith(".test.tsx"):
            return None
        return "web"
    if rel_path.startswith("src/sql/compiler/") or rel_path in {"src/sql/lexer.cpp", "src/sql/script.cpp"}:
        return "sql_compiler"
    if rel_path.startswith("src/sql/optimizer/") or rel_path.startswith("src/sql/lsp/"):
        return "sql_optimizer"
    if rel_path.startswith("src/drivers/"):
        return "drivers"
    if rel_path.startswith("src/core/"):
        return "core"
    if rel_path.startswith("apps/desktop/"):
        return "desktop"
    if rel_path.startswith("apps/tools/") or rel_path.startswith("apps/sql/"):
        return "tools"
    return None


def find_llvm_tool(tool: str) -> list[str] | None:
    found = shutil.which(tool)
    if found:
        return [found]
    if platform.system() == "Darwin":
        proc = subprocess.run(["xcrun", "--find", tool], capture_output=True, text=True, check=False)
        if proc.returncode == 0 and proc.stdout.strip():
            return ["xcrun", tool]
    return None


def parse_cmake_cache(build_dir: pathlib.Path) -> dict[str, str]:
    cache_path = build_dir / "CMakeCache.txt"
    values: dict[str, str] = {}
    if not cache_path.is_file():
        return values
    for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith("#") or line.startswith("//") or "=" not in line:
            continue
        key_type, val = line.split("=", 1)
        key = key_type.split(":", 1)[0]
        values[key] = val
    return values


def discover_ctest_binaries(build_dir: pathlib.Path, label_regex: str) -> list[pathlib.Path]:
    cmd = ["ctest", "--test-dir", str(build_dir), "--show-only=json-v1"]
    if label_regex:
        cmd.extend(["-L", label_regex])
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"ctest --show-only=json-v1 failed: {proc.stderr.strip()}")
    data = json.loads(proc.stdout)
    binaries: list[pathlib.Path] = []
    seen: set[pathlib.Path] = set()
    for test in data.get("tests", []):
        command = test.get("command", [])
        if not command:
            continue
        exe = pathlib.Path(command[0])
        if exe.suffix in {".py", ".sh", ".bat", ".cmd"} or "python" in exe.name.lower():
            continue
        if exe.is_file() and os.access(exe, os.X_OK) and exe not in seen:
            seen.add(exe)
            binaries.append(exe)
    return binaries


def collect_cpp_coverage(
    build_dir: pathlib.Path,
    *,
    run_tests: bool,
    label_regex: str,
    jobs: int,
    compiler: str,
) -> pathlib.Path:
    cache = parse_cmake_cache(build_dir)
    if compiler == "auto":
        compiler_id = cache.get("CMAKE_CXX_COMPILER_ID", "")
        if "GNU" in compiler_id:
            compiler = "gcc"
        else:
            compiler = "clang"

    raw_dir = build_dir / "coverage-raw"
    if run_tests:
        if raw_dir.exists():
            shutil.rmtree(raw_dir)
        raw_dir.mkdir(parents=True, exist_ok=True)
        env = os.environ.copy()
        env["QT_QPA_PLATFORM"] = "offscreen"
        env["LLVM_PROFILE_FILE"] = str(raw_dir / "%p-%m.profraw")
        cmd = [
            "ctest",
            "--test-dir",
            str(build_dir),
            "--output-on-failure",
            "-j",
            str(jobs),
        ]
        if label_regex:
            cmd.extend(["-L", label_regex])
        print(f"Running CTest ({label_regex or 'all'}) with {jobs} worker(s)...", flush=True)
        proc = subprocess.run(cmd, env=env, check=False)
        if proc.returncode != 0:
            raise RuntimeError(f"CTest failed with exit code {proc.returncode}")

    lcov_out = build_dir / "coverage.lcov"
    if compiler == "gcc":
        gcovr = shutil.which("gcovr")
        if not gcovr:
            raise RuntimeError("gcovr is required for GCC coverage export")
        cmd = [
            gcovr,
            "--root",
            str(ROOT),
            "--object-directory",
            str(build_dir),
            "--filter",
            str(ROOT / "src"),
            "--filter",
            str(ROOT / "apps" / "desktop"),
            "--filter",
            str(ROOT / "apps" / "tools"),
            "--exclude",
            ".*_autogen/.*",
            "--exclude",
            ".*/_deps/.*",
            "--merge-mode-functions=separate",
            "-j",
            str(jobs),
            "--lcov",
            str(lcov_out),
        ]
        proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
        if proc.returncode != 0:
            raise RuntimeError(f"gcovr failed: {proc.stderr.strip() or proc.stdout.strip()}")
        return lcov_out

    profdata_cmd = find_llvm_tool("llvm-profdata")
    llvm_cov_cmd = find_llvm_tool("llvm-cov")
    if not profdata_cmd or not llvm_cov_cmd:
        raise RuntimeError("llvm-profdata / llvm-cov not found for Clang coverage export")

    profraws = sorted(glob.glob(str(raw_dir / "*.profraw")))
    if not profraws:
        raise RuntimeError(f"No .profraw files found in {raw_dir}; pass --run-tests or build with QUESAIL_ENABLE_COVERAGE=ON")

    profdata_path = build_dir / "coverage.profdata"
    merge_cmd = [*profdata_cmd, "merge", "-sparse", *profraws, "-o", str(profdata_path)]
    proc = subprocess.run(merge_cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"llvm-profdata merge failed: {proc.stderr.strip()}")

    candidates: list[pathlib.Path] = []
    for lib_glob in ("libquesail_core.*", "libquesail_sql_syntax.*", "libquesail_sql_sema.*", "libquesail_sql_ir.*", "libquesail_sql_ide.*", "libquesail_sql_optimizer.*", "libquesail_sql_lint.*", "libquesail_sql_lsp.*"):
        for match in sorted(build_dir.glob(lib_glob)):
            if match.is_file() and (match.suffix in {".dylib", ".so"} or ".so." in match.name):
                candidates.append(match)
    candidates.extend(discover_ctest_binaries(build_dir, label_regex))

    valid_objects: list[pathlib.Path] = []
    for obj in candidates:
        probe = subprocess.run(
            [*llvm_cov_cmd, "report", f"-instr-profile={profdata_path}", str(obj)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
        if probe.returncode == 0:
            valid_objects.append(obj)

    if not valid_objects:
        raise RuntimeError("No instrumented Quesail libraries or test binaries matched coverage.profdata")

    export_cmd = [*llvm_cov_cmd, "export", "--format=lcov", f"-instr-profile={profdata_path}", str(valid_objects[0])]
    for obj in valid_objects[1:]:
        export_cmd.extend(["-object", str(obj)])
    export_cmd.extend(
        [
            "-ignore-filename-regex=(^|.*/)(build[^/]*|_deps|tests|.*_autogen)/.*",
            str(ROOT / "src"),
            str(ROOT / "apps" / "desktop"),
            str(ROOT / "apps" / "tools"),
            str(ROOT / "apps" / "sql"),
        ]
    )
    proc = subprocess.run(export_cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"llvm-cov export failed: {proc.stderr.strip()}")
    lcov_out.write_text(proc.stdout, encoding="utf-8")
    return lcov_out


def parse_lcov(
    lcov_path: pathlib.Path,
    files_cov: dict[str, FileCoverage],
    *,
    path_prefix: str = "",
) -> None:
    current_rel: str | None = None
    for raw_line in lcov_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if raw_line.startswith("SF:"):
            raw_sf = raw_line[3:].strip()
            if path_prefix and not pathlib.Path(raw_sf).is_absolute() and not raw_sf.startswith(path_prefix):
                raw_sf = f"{path_prefix.rstrip('/')}/{raw_sf.lstrip('./')}"
            current_rel = normalize_rel_path(raw_sf)
            if current_rel and classify_layer(current_rel) is None:
                current_rel = None
            elif current_rel:
                files_cov.setdefault(current_rel, FileCoverage())
        elif raw_line.startswith("DA:") and current_rel:
            payload = raw_line[3:].split(",")
            if len(payload) >= 2:
                try:
                    line_no = int(payload[0])
                    hits = int(payload[1])
                except ValueError:
                    continue
                fc = files_cov[current_rel]
                fc.instrumented.add(line_no)
                if hits > 0:
                    fc.covered.add(line_no)
        elif raw_line.startswith("BRDA:") and current_rel:
            # BRDA:<line>,<block>,<branch>,<taken|->
            payload = raw_line[5:].split(",")
            if len(payload) >= 4:
                try:
                    line_no = int(payload[0])
                    block_no = int(payload[1])
                    branch_no = int(payload[2])
                except ValueError:
                    continue
                taken_raw = payload[3].strip()
                taken = False
                if taken_raw != "-":
                    try:
                        taken = int(taken_raw) > 0
                    except ValueError:
                        taken = False
                fc = files_cov[current_rel]
                key = (line_no, block_no, branch_no)
                fc.branch_map[key] = fc.branch_map.get(key, False) or taken
                fc.branches_total = len(fc.branch_map)
                fc.branches_covered = sum(1 for hit in fc.branch_map.values() if hit)
        elif raw_line == "end_of_record":
            current_rel = None


def collect_web_coverage(files_cov: dict[str, FileCoverage]) -> None:
    node_exe = shutil.which("node")
    if not node_exe:
        raise RuntimeError("node binary not found while --web coverage requested")
    web_dir = ROOT / "apps" / "web"
    test_files = sorted(p.relative_to(web_dir).as_posix() for p in (web_dir / "src").rglob("*.test.ts"))
    if not test_files:
        raise RuntimeError("No Web unit test files found under apps/web/src")
    with tempfile.TemporaryDirectory(prefix="quesail-webcov-") as tmp_dir:
        lcov_path = pathlib.Path(tmp_dir) / "web.lcov"
        print(f"Running Web unit coverage tests ({len(test_files)} file(s))...", flush=True)
        proc = subprocess.run(
            [
                node_exe,
                "--test",
                "--experimental-test-coverage",
                "--test-reporter=lcov",
                f"--test-reporter-destination={lcov_path}",
                "--test-reporter=spec",
                "--test-reporter-destination=stdout",
                *test_files,
            ],
            cwd=web_dir,
            capture_output=True,
            text=True,
            check=False,
        )
        if proc.returncode != 0:
            raise RuntimeError(f"Web unit tests failed:\n{proc.stdout}\n{proc.stderr}")
        if lcov_path.is_file():
            parse_lcov(lcov_path, files_cov, path_prefix="apps/web/")


def discover_go_modules() -> list[pathlib.Path]:
    modules: list[pathlib.Path] = []
    fixed = [
        ROOT / "services" / "web-api",
        ROOT / "deploy" / "terraform" / "terraform-provider-quesail",
    ]
    for mod in fixed:
        if (mod / "go.mod").is_file() and list(mod.rglob("*_test.go")):
            modules.append(mod)
    for mod_file in sorted((ROOT / "apps" / "tools").glob("*_worker/go.mod")):
        mod_dir = mod_file.parent
        if list(mod_dir.rglob("*_test.go")):
            modules.append(mod_dir)
    return modules


def collect_go_coverage(files_cov: dict[str, FileCoverage]) -> None:
    go_exe = shutil.which("go")
    if not go_exe:
        raise RuntimeError("go binary not found while --go coverage requested")
    modules = discover_go_modules()
    with tempfile.TemporaryDirectory(prefix="quesail-gocov-") as tmp_dir:
        tmp_path = pathlib.Path(tmp_dir)
        for idx, mod_dir in enumerate(modules):
            mod_text = (mod_dir / "go.mod").read_text(encoding="utf-8", errors="replace")
            mod_match = re.search(r"^\s*module\s+(\S+)", mod_text, re.M)
            if not mod_match:
                continue
            mod_import = mod_match.group(1)
            profile_path = tmp_path / f"go_{idx}.cover"
            print(f"Running Go coverage tests in {mod_dir.relative_to(ROOT)}...", flush=True)
            proc = subprocess.run(
                [go_exe, "test", "-race", "-covermode=atomic", f"-coverprofile={profile_path}", "./..."],
                cwd=mod_dir,
                capture_output=True,
                text=True,
                check=False,
            )
            if proc.returncode != 0:
                raise RuntimeError(
                    f"go test failed in {mod_dir.relative_to(ROOT)}:\n{proc.stdout}\n{proc.stderr}"
                )
            if not profile_path.is_file():
                continue
            mod_rel = mod_dir.relative_to(ROOT).as_posix()
            for line in profile_path.read_text(encoding="utf-8", errors="replace").splitlines():
                if not line or line.startswith("mode:"):
                    continue
                # Format: import/path/file.go:startLine.col,endLine.col numStmts count
                parts = line.rsplit(" ", 2)
                if len(parts) != 3 or ":" not in parts[0]:
                    continue
                file_ref, span = parts[0].split(":", 1)
                if not file_ref.startswith(mod_import + "/"):
                    continue
                rel_in_mod = file_ref[len(mod_import) + 1 :]
                repo_rel = f"{mod_rel}/{rel_in_mod}"
                if classify_layer(repo_rel) is None:
                    continue
                try:
                    start_part, end_part = span.split(",", 1)
                    start_line = int(start_part.split(".", 1)[0])
                    end_line = int(end_part.split(".", 1)[0])
                    count = int(parts[2])
                except ValueError:
                    continue
                fc = files_cov.setdefault(repo_rel, FileCoverage())
                for ln in range(start_line, end_line + 1):
                    fc.instrumented.add(ln)
                    if count > 0:
                        fc.covered.add(ln)


def summarize_layers(files_cov: dict[str, FileCoverage]) -> dict[str, LayerStats]:
    stats: dict[str, LayerStats] = {}
    for rel_path, fc in files_cov.items():
        layer = classify_layer(rel_path)
        if not layer:
            continue
        ls = stats.setdefault(layer, LayerStats())
        ls.total_lines += len(fc.instrumented)
        ls.covered_lines += len(fc.covered)
        ls.total_branches += fc.branches_total
        ls.covered_branches += fc.branches_covered
    return stats


def parse_git_diff_lines(diff_base: str) -> dict[str, set[int]]:
    proc = subprocess.run(
        ["git", "diff", "-U0", "--diff-filter=AM", f"{diff_base}..HEAD"],
        cwd=ROOT,
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"git diff failed for {diff_base}: {proc.stderr.strip()}")
    changed: dict[str, set[int]] = {}
    current_file: str | None = None
    hunk_re = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@")
    for line in proc.stdout.splitlines():
        if line.startswith("+++ b/"):
            rel = line[6:].strip()
            current_file = rel if classify_layer(rel) is not None else None
        elif line.startswith("+++ "):
            current_file = None
        elif line.startswith("@@") and current_file:
            m = hunk_re.match(line)
            if not m:
                continue
            start = int(m.group(1))
            count = int(m.group(2)) if m.group(2) is not None else 1
            if count > 0:
                changed.setdefault(current_file, set()).update(range(start, start + count))
    return changed


def compute_diff_stats(
    files_cov: dict[str, FileCoverage],
    changed_lines: dict[str, set[int]],
) -> tuple[dict[str, LayerStats], list[tuple[str, int, int]]]:
    diff_layers: dict[str, LayerStats] = {}
    file_gaps: list[tuple[str, int, int]] = []
    for rel_path, lines in changed_lines.items():
        layer = classify_layer(rel_path)
        fc = files_cov.get(rel_path)
        if not layer or not fc:
            continue
        exec_changed = lines & fc.instrumented
        if not exec_changed:
            continue
        cov_changed = exec_changed & fc.covered
        ls = diff_layers.setdefault(layer, LayerStats())
        ls.total_lines += len(exec_changed)
        ls.covered_lines += len(cov_changed)
        uncovered = len(exec_changed) - len(cov_changed)
        if uncovered > 0:
            file_gaps.append((rel_path, len(cov_changed), len(exec_changed)))
    file_gaps.sort(key=lambda item: (item[1] - item[2], item[0]))
    return diff_layers, file_gaps


def render_markdown(
    layer_stats: dict[str, LayerStats],
    diff_stats: dict[str, LayerStats] | None,
    file_gaps: list[tuple[str, int, int]],
    baseline_data: dict | None,
    *,
    files_cov: dict[str, FileCoverage] | None = None,
    top_uncovered: int = 0,
    branch_summary: bool = False,
) -> str:
    lines: list[str] = ["## Test Coverage Summary", ""]
    show_branches = branch_summary or any(st.total_branches > 0 for st in layer_stats.values())
    if show_branches:
        lines.append("| Layer | Covered | Total | Line Coverage | Branch Coverage | Baseline |")
        lines.append("|---|---:|---:|---:|---:|---:|")
    else:
        lines.append("| Layer | Covered | Total | Line Coverage | Baseline |")
        lines.append("|---|---:|---:|---:|---:|")
    base_layers = (baseline_data or {}).get("layers", {})
    total_cov = 0
    total_exec = 0
    for layer in LAYER_ORDER:
        if layer not in layer_stats:
            continue
        st = layer_stats[layer]
        total_cov += st.covered_lines
        total_exec += st.total_lines
        base_pct = base_layers.get(layer, {}).get("line_pct")
        base_str = f"{base_pct:.2f}%" if isinstance(base_pct, (int, float)) else "-"
        if show_branches:
            br_str = f"{st.covered_branches}/{st.total_branches} ({st.branch_pct:.2f}%)" if st.total_branches > 0 else "-"
            lines.append(f"| `{layer}` | {st.covered_lines} | {st.total_lines} | {st.pct:.2f}% | {br_str} | {base_str} |")
        else:
            lines.append(f"| `{layer}` | {st.covered_lines} | {st.total_lines} | {st.pct:.2f}% | {base_str} |")
    overall = round(100.0 * total_cov / total_exec, 2) if total_exec > 0 else 0.0
    if show_branches:
        total_br_cov = sum(st.covered_branches for st in layer_stats.values())
        total_br_tot = sum(st.total_branches for st in layer_stats.values())
        overall_br = f"{total_br_cov}/{total_br_tot} ({100.0 * total_br_cov / total_br_tot:.2f}%)" if total_br_tot > 0 else "-"
        lines.append(f"| **Overall** | **{total_cov}** | **{total_exec}** | **{overall:.2f}%** | {overall_br} | - |")
    else:
        lines.append(f"| **Overall** | **{total_cov}** | **{total_exec}** | **{overall:.2f}%** | - |")

    if diff_stats:
        lines.extend(["", "### Changed Lines Coverage", ""])
        lines.append("| Layer | Covered Diff | Total Diff | Diff Coverage | Target |")
        lines.append("|---|---:|---:|---:|---:|")
        for layer in LAYER_ORDER:
            if layer not in diff_stats:
                continue
            st = diff_stats[layer]
            target = DIFF_THRESHOLDS_PCT.get(layer)
            target_str = f"{target:.0f}%" if target is not None else "-"
            lines.append(f"| `{layer}` | {st.covered_lines} | {st.total_lines} | {st.pct:.2f}% | {target_str} |")
    if file_gaps:
        lines.extend(["", "Top changed files with uncovered lines:", ""])
        for rel, cov, tot in file_gaps[:10]:
            lines.append(f"- `{rel}`: {cov}/{tot} ({100.0 * cov / tot:.1f}%)")
    if top_uncovered > 0 and files_cov:
        ranked: list[tuple[int, str, str, int, int]] = []
        for rel, fc in files_cov.items():
            tot = len(fc.instrumented)
            cov = len(fc.covered)
            uncov = tot - cov
            layer = classify_layer(rel) or "other"
            if uncov > 0:
                ranked.append((uncov, rel, layer, cov, tot))
        ranked.sort(key=lambda item: (-item[0], item[1]))
        if ranked:
            lines.extend(["", f"### Top {min(top_uncovered, len(ranked))} Uncovered Files", ""])
            lines.append("| File | Layer | Covered | Total | Uncovered | Line Coverage |")
            lines.append("|---|---|---:|---:|---:|---:|")
            for uncov, rel, layer, cov, tot in ranked[:top_uncovered]:
                lines.append(f"| `{rel}` | `{layer}` | {cov} | {tot} | {uncov} | {100.0 * cov / tot:.2f}% |")
    lines.append("")
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description="Quesail multi-language code coverage collector and ratchet gate.")
    parser.add_argument("--cpp-build-dir", type=pathlib.Path, help="CMake build dir configured with QUESAIL_ENABLE_COVERAGE=ON")
    parser.add_argument("--run-tests", action="store_true", help="Run CTest suites before exporting C++ coverage")
    parser.add_argument("--label-regex", default=DEFAULT_LABEL_REGEX, help="CTest label regex when --run-tests is set")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="Parallel test workers")
    parser.add_argument("--compiler", choices=["auto", "clang", "gcc"], default="auto", help="C++ coverage backend")
    parser.add_argument("--lcov", type=pathlib.Path, action="append", default=[], help="Existing LCOV file(s) to load")
    parser.add_argument("--go", action="store_true", help="Run Go race + coverage tests across modules and workers")
    parser.add_argument("--web", action="store_true", help="Run Node unit + LCOV coverage tests across apps/web/src")
    parser.add_argument("--branch-summary", action="store_true", help="Show branch coverage column in Markdown summary")
    parser.add_argument("--diff-base", help="Git revision for PR diff line coverage calculation")
    parser.add_argument("--enforce-diff", action="store_true", help="Fail if changed-line coverage drops below layer targets")
    parser.add_argument("--baseline", type=pathlib.Path, default=DEFAULT_BASELINE_PATH, help="Baseline JSON path")
    parser.add_argument("--write-baseline", action="store_true", help="Write measured layer percentages to baseline JSON")
    parser.add_argument("--ratchet", action="store_true", help="Raise baseline entries when measured coverage improved")
    parser.add_argument("--enforce-baseline", action="store_true", help="Fail if any layer regresses below baseline - tolerance")
    parser.add_argument("--top-uncovered", type=int, default=0, help="Include top N uncovered files in Markdown output")
    parser.add_argument("--json-out", type=pathlib.Path, help="Write JSON coverage report")
    parser.add_argument("--markdown-out", type=pathlib.Path, help="Write Markdown summary (e.g. for GitHub Step Summary)")
    args = parser.parse_args()

    files_cov: dict[str, FileCoverage] = {}
    lcov_paths = list(args.lcov)

    if args.cpp_build_dir:
        build_dir = args.cpp_build_dir.resolve()
        lcov_path = collect_cpp_coverage(
            build_dir,
            run_tests=args.run_tests,
            label_regex=args.label_regex,
            jobs=max(1, args.jobs),
            compiler=args.compiler,
        )
        lcov_paths.append(lcov_path)

    for lp in lcov_paths:
        if not lp.is_file():
            raise SystemExit(f"LCOV file not found: {lp}")
        parse_lcov(lp, files_cov)

    if args.go:
        collect_go_coverage(files_cov)

    if args.web:
        collect_web_coverage(files_cov)

    layer_stats = summarize_layers(files_cov)
    if not layer_stats:
        print("No coverage records collected.", file=sys.stderr)
        return 1

    baseline_data: dict | None = None
    if args.baseline.is_file():
        baseline_data = json.loads(args.baseline.read_text(encoding="utf-8"))

    diff_stats: dict[str, LayerStats] | None = None
    file_gaps: list[tuple[str, int, int]] = []
    if args.diff_base:
        changed = parse_git_diff_lines(args.diff_base)
        diff_stats, file_gaps = compute_diff_stats(files_cov, changed)

    markdown = render_markdown(
        layer_stats,
        diff_stats,
        file_gaps,
        baseline_data,
        files_cov=files_cov,
        top_uncovered=max(0, args.top_uncovered),
        branch_summary=args.branch_summary,
    )
    print("\n" + markdown)

    if args.markdown_out:
        args.markdown_out.parent.mkdir(parents=True, exist_ok=True)
        args.markdown_out.write_text(markdown, encoding="utf-8")

    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        layers_json = {}
        for k, v in layer_stats.items():
            entry: dict[str, int | float] = {
                "covered_lines": v.covered_lines,
                "total_lines": v.total_lines,
                "line_pct": v.pct,
            }
            if v.total_branches > 0:
                entry["covered_branches"] = v.covered_branches
                entry["total_branches"] = v.total_branches
                entry["branch_pct"] = v.branch_pct
            layers_json[k] = entry
        report = {
            "layers": layers_json,
            "diff_layers": (
                {
                    k: {"covered_lines": v.covered_lines, "total_lines": v.total_lines, "line_pct": v.pct}
                    for k, v in diff_stats.items()
                }
                if diff_stats
                else {}
            ),
        }
        args.json_out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    failures: list[str] = []

    if args.enforce_baseline:
        if not baseline_data:
            failures.append(f"Baseline file missing: {args.baseline}")
        else:
            tol = float(baseline_data.get("tolerance_pct", 0.5))
            base_layers = baseline_data.get("layers", {})
            for layer, base_entry in base_layers.items():
                if layer not in layer_stats:
                    continue
                cur = layer_stats[layer].pct
                req = float(base_entry["line_pct"]) - tol
                if cur < req:
                    failures.append(
                        f"Baseline regression in {layer}: {cur:.2f}% < {float(base_entry['line_pct']):.2f}% (tol {tol:.2f}%)"
                    )

    if args.enforce_diff and diff_stats:
        for layer, st in diff_stats.items():
            target = DIFF_THRESHOLDS_PCT.get(layer)
            if target is not None and st.total_lines > 0 and st.pct < target:
                failures.append(f"Diff coverage below target in {layer}: {st.pct:.2f}% < {target:.0f}%")

    if args.write_baseline or args.ratchet:
        new_base = baseline_data or {
            "schema_version": 1,
            "tolerance_pct": 0.5,
            "diff_thresholds_pct": DIFF_THRESHOLDS_PCT,
            "layers": {},
        }
        layers_obj = new_base.setdefault("layers", {})
        for layer in LAYER_ORDER:
            if layer not in layer_stats:
                continue
            st = layer_stats[layer]
            prev = layers_obj.get(layer, {}).get("line_pct", -1.0)
            if args.write_baseline or st.pct > prev:
                layers_obj[layer] = {
                    "covered_lines": st.covered_lines,
                    "total_lines": st.total_lines,
                    "line_pct": st.pct,
                }
        args.baseline.parent.mkdir(parents=True, exist_ok=True)
        args.baseline.write_text(json.dumps(new_base, indent=2) + "\n", encoding="utf-8")
        print(f"Updated coverage baseline: {args.baseline}")

    if failures:
        for msg in failures:
            print(f"ERROR: {msg}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
