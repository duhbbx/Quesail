#!/usr/bin/env python3
"""Verify Quesail cold-startup latency, memory/IOSurface footprint, and package size budgets."""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BUDGET = ROOT / "scripts" / "runtime-budget.json"


def _to_mb(value: str, unit: str) -> float:
    num = float(value)
    u = unit.upper()
    if u in {"B", ""}:
        return num / (1024.0 * 1024.0)
    if u in {"K", "KB", "KIB"}:
        return num / 1024.0
    if u in {"M", "MB", "MIB"}:
        return num
    if u in {"G", "GB", "GIB"}:
        return num * 1024.0
    return num


def parse_startup_log(text: str) -> dict[str, float]:
    """Parse stage -> total_ms from StartupTiming's startup.log."""
    stages: dict[str, float] = {}
    for line in text.splitlines():
        parts = line.strip().split("\t")
        if len(parts) == 3 and parts[0] != "stage":
            try:
                stages[parts[0]] = float(parts[2])
            except ValueError:
                continue
    return stages


def parse_macos_footprint(text: str) -> dict[str, float | int]:
    """Parse phys_footprint MB, IOSurface MB, and IOSurface region count from `footprint` output."""
    out: dict[str, float | int] = {}
    m_phys = re.search(r"phys_footprint:\s*([0-9.]+)\s*([KMGBi]+)", text)
    if m_phys:
        out["phys_footprint_mb"] = round(_to_mb(m_phys.group(1), m_phys.group(2)), 2)
    else:
        m_head = re.search(r"Footprint:\s*([0-9.]+)\s*([KMGBi]+)", text)
        if m_head:
            out["phys_footprint_mb"] = round(_to_mb(m_head.group(1), m_head.group(2)), 2)

    m_ios = re.search(
        r"^\s*([0-9.]+)\s*([KMGBi]+)\s+[0-9.]+\s*[KMGBi]+\s+[0-9.]+\s*[KMGBi]+\s+(\d+)\s+IOSurface\b",
        text,
        re.MULTILINE,
    )
    if m_ios:
        out["iosurface_mb"] = round(_to_mb(m_ios.group(1), m_ios.group(2)), 2)
        out["iosurface_regions"] = int(m_ios.group(3))
    else:
        out["iosurface_mb"] = 0.0
        out["iosurface_regions"] = 0
    return out


def parse_macos_heap_windows(text: str) -> dict[str, int]:
    """Parse QCocoaWindow and NSKVONotifying_QNSWindow counts from `heap -s` output."""
    counts = {"qcocoa_windows": 0, "qns_windows": 0}
    for line in text.splitlines():
        m = re.match(r"^\s*(\d+)\s+\d+\s+[0-9.]+\s+(\S+)\s+", line)
        if not m:
            continue
        cnt = int(m.group(1))
        cls = m.group(2)
        if cls == "QCocoaWindow":
            counts["qcocoa_windows"] = cnt
        elif cls == "NSKVONotifying_QNSWindow":
            counts["qns_windows"] = cnt
    return counts


def parse_linux_proc_status(text: str) -> dict[str, float]:
    """Parse VmRSS and VmHWM in MB from /proc/<pid>/status."""
    out: dict[str, float] = {}
    for key, dest in (("VmRSS", "rss_mb"), ("VmHWM", "hwm_mb")):
        m = re.search(rf"^{key}:\s*(\d+)\s*kB", text, re.MULTILINE)
        if m:
            out[dest] = round(int(m.group(1)) / 1024.0, 2)
    return out


def evaluate_runtime_budget(metrics: dict, budget: dict, platform_key: str) -> list[str]:
    limits = budget.get(platform_key, {})
    errors: list[str] = []
    checks = [
        ("startup_ms", "max_startup_ms", "ms"),
        ("phys_footprint_mb", "max_phys_footprint_mb", "MB"),
        ("iosurface_mb", "max_iosurface_mb", "MB"),
        ("iosurface_regions", "max_iosurface_regions", "regions"),
        ("native_windows", "max_native_windows", "windows"),
        ("rss_mb", "max_rss_mb", "MB"),
    ]
    for metric_key, limit_key, unit in checks:
        if metric_key in metrics and limit_key in limits:
            val = float(metrics[metric_key])
            lim = float(limits[limit_key])
            if val > lim:
                errors.append(f"{metric_key}={val:g} {unit} exceeds budget {lim:g} {unit}")
    return errors


def evaluate_package_budget(audit_json: dict, budget: dict, package_kind: str) -> tuple[float, list[str]]:
    total_bytes = float(audit_json.get("total_bytes", 0))
    total_mb = round(total_bytes / (1024.0 * 1024.0), 2)
    limit = budget.get("package_max_mb", {}).get(package_kind)
    errors: list[str] = []
    if limit is not None and total_mb > float(limit):
        errors.append(f"package {package_kind} size {total_mb:.2f} MB exceeds budget {float(limit):.2f} MB")
    return total_mb, errors


def collect_live_metrics(binary: Path, settle_seconds: float, platform_key: str) -> dict:
    tmp_dir = Path(tempfile.mkdtemp(prefix="quesail-budget-"))
    env = dict(os.environ)
    if platform_key == "linux" and not env.get("DISPLAY") and not env.get("WAYLAND_DISPLAY"):
        env.setdefault("QT_QPA_PLATFORM", "offscreen")
    proc = subprocess.Popen(
        [str(binary), "--data-dir", str(tmp_dir), "--no-auto-connect"],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        env=env,
    )
    metrics: dict[str, float | int] = {"pid": proc.pid}
    try:
        time.sleep(max(1.0, settle_seconds))
        if proc.poll() is not None:
            raise RuntimeError(f"Quesail exited early with code {proc.returncode}")

        startup_file = tmp_dir / "startup.log"
        if startup_file.is_file():
            stages = parse_startup_log(startup_file.read_text(encoding="utf-8", errors="replace"))
            if "window_show_returned" in stages:
                metrics["startup_ms"] = stages["window_show_returned"]

        if platform_key == "macos":
            fp_out = subprocess.check_output(["footprint", str(proc.pid)], text=True, stderr=subprocess.DEVNULL)
            metrics.update(parse_macos_footprint(fp_out))
            heap_out = subprocess.check_output(["heap", "-s", str(proc.pid)], text=True, stderr=subprocess.DEVNULL)
            win_counts = parse_macos_heap_windows(heap_out)
            metrics.update(win_counts)
            metrics["native_windows"] = max(win_counts["qcocoa_windows"], win_counts["qns_windows"])
        elif platform_key == "linux":
            status_path = Path(f"/proc/{proc.pid}/status")
            if status_path.is_file():
                metrics.update(parse_linux_proc_status(status_path.read_text(encoding="utf-8", errors="replace")))
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
        shutil.rmtree(tmp_dir, ignore_errors=True)
    return metrics


def render_markdown(title: str, metrics: dict, errors: list[str]) -> str:
    status = "PASS" if not errors else "FAIL"
    lines = [f"### {title}: {status}", "", "| Metric | Value |", "|---|---:|"]
    for k, v in sorted(metrics.items()):
        lines.append(f"| `{k}` | {v} |")
    if errors:
        lines.extend(["", "**Budget Violations:**"])
        for err in errors:
            lines.append(f"- {err}")
    return "\n".join(lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description="Check Quesail runtime and package size budgets.")
    parser.add_argument("--binary", type=Path, help="Path to quesail executable for cold-start probe")
    parser.add_argument("--settle-seconds", type=float, default=3.5, help="Wait time before sampling")
    parser.add_argument("--package-dir", type=Path, help="Package/bundle directory for disk-footprint check")
    parser.add_argument(
        "--package-kind",
        choices=("macos_app", "linux_portable", "windows_app"),
        default="macos_app",
        help="Budget category for --package-dir",
    )
    parser.add_argument("--budget", type=Path, default=DEFAULT_BUDGET, help="Budget JSON file path")
    parser.add_argument("--markdown-out", type=Path, help="Write Markdown report")
    parser.add_argument("--json-out", type=Path, help="Write JSON report")
    args = parser.parse_args()

    if not args.binary and not args.package_dir:
        parser.error("Provide --binary and/or --package-dir")

    budget = json.loads(args.budget.read_text(encoding="utf-8"))
    platform_key = "macos" if sys.platform == "darwin" else "linux"
    metrics: dict = {}
    errors: list[str] = []

    if args.binary:
        runtime_metrics = collect_live_metrics(args.binary, args.settle_seconds, platform_key)
        metrics.update(runtime_metrics)
        errors.extend(evaluate_runtime_budget(runtime_metrics, budget, platform_key))

    if args.package_dir:
        raw = subprocess.check_output(
            ["bash", str(ROOT / "scripts" / "audit-package-footprint.sh"), "--json", str(args.package_dir)],
            text=True,
        )
        audit_json = json.loads(raw)
        total_mb, pkg_errors = evaluate_package_budget(audit_json, budget, args.package_kind)
        metrics["package_total_mb"] = total_mb
        errors.extend(pkg_errors)

    md = render_markdown("Runtime & Package Budget Gate", metrics, errors)
    if args.markdown_out:
        args.markdown_out.parent.mkdir(parents=True, exist_ok=True)
        args.markdown_out.write_text(md, encoding="utf-8")
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(
            json.dumps({"ok": not errors, "platform": platform_key, "metrics": metrics, "errors": errors}, indent=2) + "\n",
            encoding="utf-8",
        )

    print(md.strip())
    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
