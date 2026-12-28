#!/usr/bin/env python3
"""Cross-platform packaged-app startup, driver, CLI, and Linux ABI smoke checker.

Verifies a deployed Quesail binary (portable bundle, .app, .deb/.rpm, or Windows dir)
can print its version, verify its app icon, expose requested drivers, render its
workspace to a PNG screenshot in an isolated profile dir, and run quesail-cli JSON
commands. On Linux, optionally checks `ldd` for missing shared libraries and verifies
maximum required GLIBC symbol versions.
"""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

PNG_MAGIC = b"\x89PNG\r\n\x1a\n"
GLIBC_VER_RE = re.compile(r"GLIBC_([0-9]+)\.([0-9]+)")


def parse_version_pair(text: str) -> tuple[int, int]:
    parts = text.strip().split(".")
    if len(parts) != 2 or not all(p.isdigit() for p in parts):
        raise SystemExit(f"Invalid --max-glibc value '{text}'; expected MAJOR.MINOR (e.g. 2.31)")
    return int(parts[0]), int(parts[1])


def is_elf_file(path: Path) -> bool:
    try:
        with path.open("rb") as fh:
            return fh.read(4) == b"\x7fELF"
    except OSError:
        return False


def resolve_elf_binary(binary: Path) -> Path | None:
    if is_elf_file(binary):
        return binary
    candidates = (
        binary.parent / "bin" / "quesail",
        binary.parent / "quesail.bin",
        binary.parent / "quesail",
        binary.parent / "Quesail",
    )
    for cand in candidates:
        if cand != binary and cand.is_file() and is_elf_file(cand):
            return cand
    return None


def build_smoke_env(platform: str, binary: Path) -> dict[str, str]:
    env = dict(os.environ)
    env["QT_QPA_PLATFORM"] = platform
    if platform == "windows":
        env["QT_DEBUG_PLUGINS"] = "1"
        system_root = os.environ.get("SystemRoot", r"C:\Windows")
        env["PATH"] = f"{system_root}\\System32;{system_root}"
        for var in ("QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH"):
            env.pop(var, None)
    else:
        env.setdefault("LC_ALL", "C.UTF-8")
        # Avoid inheriting host Qt plugin overrides so the bundle proves self-contained.
        if binary.suffix == ".exe" or ".app" in binary.parts:
            for var in ("QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH"):
                env.pop(var, None)
    return env


def run_step(name: str, cmd: list[str], cwd: Path, env: dict[str, str], timeout: int) -> subprocess.CompletedProcess[str]:
    t0 = time.monotonic()
    try:
        proc = subprocess.run(
            cmd,
            cwd=str(cwd),
            env=env,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
    except subprocess.TimeoutExpired:
        raise SystemExit(f"[FAIL] {name}: timed out after {timeout}s ({' '.join(cmd)})") from None
    elapsed = time.monotonic() - t0
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout or "").strip()
        raise SystemExit(
            f"[FAIL] {name} (exit {proc.returncode}, {elapsed:.2f}s): {' '.join(cmd)}"
            + (f"\n{detail}" if detail else "")
        )
    print(f"[PASS] {name} ({elapsed:.2f}s)")
    return proc


def check_linux_ldd(elf_path: Path, bundle_root: Path, timeout: int) -> None:
    if shutil.which("ldd") is None:
        print("[SKIP] ldd check (ldd not available)")
        return
    env = dict(os.environ)
    lib_dirs = [str(d) for d in (bundle_root / "lib", bundle_root / "lib64") if d.is_dir()]
    if lib_dirs:
        existing = env.get("LD_LIBRARY_PATH", "")
        env["LD_LIBRARY_PATH"] = ":".join(lib_dirs + ([existing] if existing else []))
    proc = subprocess.run(
        ["ldd", str(elf_path)],
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
        check=False,
    )
    missing = [line.strip() for line in (proc.stdout + "\n" + proc.stderr).splitlines() if "not found" in line]
    if missing:
        raise SystemExit(f"[FAIL] ldd check ({elf_path}): missing shared libraries:\n" + "\n".join(missing))
    print(f"[PASS] ldd check ({elf_path.name})")


def check_linux_max_glibc(elf_path: Path, max_glibc: tuple[int, int], timeout: int) -> None:
    if shutil.which("readelf"):
        cmd = ["readelf", "-V", str(elf_path)]
    elif shutil.which("objdump"):
        cmd = ["objdump", "-T", str(elf_path)]
    else:
        print("[SKIP] max-glibc check (neither readelf nor objdump available)")
        return
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, check=False)
    if proc.returncode != 0:
        raise SystemExit(f"[FAIL] max-glibc check: {' '.join(cmd)} failed (exit {proc.returncode})")
    found: set[tuple[int, int]] = set()
    for match in GLIBC_VER_RE.finditer(proc.stdout):
        found.add((int(match.group(1)), int(match.group(2))))
    if not found:
        print(f"[PASS] max-glibc check ({elf_path.name}: no GLIBC version tags found)")
        return
    highest = max(found)
    if highest > max_glibc:
        bad = sorted(v for v in found if v > max_glibc)
        bad_str = ", ".join(f"{maj}.{mino}" for maj, mino in bad)
        raise SystemExit(
            f"[FAIL] max-glibc check ({elf_path.name}): requires GLIBC {bad_str}, exceeds limit {max_glibc[0]}.{max_glibc[1]}"
        )
    print(f"[PASS] max-glibc check ({elf_path.name}: max required GLIBC {highest[0]}.{highest[1]} <= {max_glibc[0]}.{max_glibc[1]})")


def main() -> int:
    parser = argparse.ArgumentParser(description="Smoke-test a packaged Quesail executable.")
    parser.add_argument("binary", help="Path to packaged quesail binary or launcher script")
    parser.add_argument("--cli", default="", help="Optional path to packaged quesail-cli executable")
    parser.add_argument(
        "--platform",
        default="auto",
        choices=("auto", "offscreen", "windows", "cocoa"),
        help="QT_QPA_PLATFORM override (default: windows on win32, else offscreen)",
    )
    parser.add_argument("--verify-drivers", default="", help="Comma-separated driver tokens to verify")
    parser.add_argument("--check-ldd", action="store_true", help="Linux: assert ldd reports no missing shared libraries")
    parser.add_argument("--max-glibc", default="", help="Linux: maximum allowed required GLIBC version (e.g. 2.31)")
    parser.add_argument("--timeout", type=int, default=60, help="Per-step timeout in seconds")
    parser.add_argument("--skip-screenshot", action="store_true", help="Skip workspace screenshot rendering step")
    args = parser.parse_args()

    binary = Path(args.binary).resolve(strict=True)
    platform = ("windows" if sys.platform == "win32" else "offscreen") if args.platform == "auto" else args.platform
    env = build_smoke_env(platform, binary)

    if sys.platform.startswith("linux") and (args.check_ldd or args.max_glibc):
        elf = resolve_elf_binary(binary)
        if elf is None:
            raise SystemExit(f"[FAIL] Could not locate ELF binary for {binary}")
        if args.check_ldd:
            check_linux_ldd(elf, binary.parent, args.timeout)
        if args.max_glibc:
            check_linux_max_glibc(elf, parse_version_pair(args.max_glibc), args.timeout)

    ver_proc = run_step("app --version", [str(binary), "--version"], binary.parent, env, args.timeout)
    if "Quesail" not in ver_proc.stdout and "Quesail" not in ver_proc.stderr:
        raise SystemExit(f"[FAIL] app --version output did not contain 'Quesail': {ver_proc.stdout!r}")

    run_step("app --verify-app-icon", [str(binary), "--verify-app-icon"], binary.parent, env, args.timeout)

    if args.verify_drivers.strip():
        drv_proc = run_step(
            f"app --verify-drivers ({args.verify_drivers})",
            [str(binary), "--verify-drivers", args.verify_drivers.strip()],
            binary.parent,
            env,
            args.timeout,
        )
        if drv_proc.stdout.strip():
            print(drv_proc.stdout.strip())

    with tempfile.TemporaryDirectory(prefix="quesail-pkg-smoke-") as tmp:
        workspace = Path(tmp)
        profile_dir = workspace / "profile"
        if not args.skip_screenshot:
            screenshot = workspace / "startup.png"
            run_step(
                "app workspace screenshot",
                [
                    str(binary),
                    "--data-dir",
                    str(profile_dir),
                    "--no-auto-connect",
                    "--screenshot",
                    str(screenshot),
                ],
                binary.parent,
                env,
                args.timeout,
            )
            if not screenshot.is_file():
                raise SystemExit(f"[FAIL] Workspace screenshot not created: {screenshot}")
            data = screenshot.read_bytes()
            if not data.startswith(PNG_MAGIC) or len(data) <= 1024:
                raise SystemExit(
                    f"[FAIL] Workspace screenshot invalid (size={len(data)} bytes, valid_png={data.startswith(PNG_MAGIC)})"
                )
            print(f"[PASS] screenshot PNG valid ({len(data)} bytes)")

        if args.cli.strip():
            cli = Path(args.cli).resolve(strict=True)
            run_step("cli --version", [str(cli), "--version"], cli.parent, env, args.timeout)
            conn_proc = run_step(
                "cli connections (JSON)",
                [str(cli), "--data-dir", str(profile_dir), "connections"],
                cli.parent,
                env,
                args.timeout,
            )
            try:
                json.loads(conn_proc.stdout)
            except json.JSONDecodeError as exc:
                raise SystemExit(f"[FAIL] cli connections returned invalid JSON: {exc}\n{conn_proc.stdout[:400]}") from None
            print("[PASS] cli connections JSON valid")

    print(f"All package startup smoke checks passed: {binary}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
