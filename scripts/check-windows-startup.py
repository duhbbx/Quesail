#!/usr/bin/env python3
"""Verify a deployed Windows build can render its workspace and expose required drivers."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("binary", help="Path to quesail.exe")
parser.add_argument("--verify-drivers", default="", help="Comma-separated driver tokens to verify")
args = parser.parse_args()

binary = Path(args.binary).resolve(strict=True)
env = dict(os.environ, QT_QPA_PLATFORM="windows", QT_DEBUG_PLUGINS="1")
system_root = os.environ.get("SystemRoot", r"C:\Windows")
env["PATH"] = f"{system_root}\\System32;{system_root}"
for variable in ("QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH"):
    env.pop(variable, None)

subprocess.run([binary, "--verify-app-icon"], cwd=binary.parent, env=env, check=True, timeout=30)
if args.verify_drivers:
    res = subprocess.run(
        [binary, "--verify-drivers", args.verify_drivers],
        cwd=binary.parent,
        env=env,
        capture_output=True,
        text=True,
        timeout=30,
    )
    if res.stdout.strip():
        print(res.stdout.strip())
    if res.stderr.strip():
        print(res.stderr.strip())
    if res.returncode != 0:
        raise SystemExit(f"Quesail driver verification failed ({args.verify_drivers}): {binary}")

with tempfile.TemporaryDirectory(prefix="quesail-smoke-") as temporary:
    workspace = Path(temporary)
    screenshot = workspace / "startup.png"
    try:
        subprocess.run(
            [binary, "--data-dir", workspace / "profile", "--no-auto-connect", "--screenshot", screenshot],
            cwd=binary.parent,
            env=env,
            check=True,
            timeout=60,
        )
    except subprocess.TimeoutExpired:
        raise SystemExit(f"Quesail startup timed out: {binary}") from None
    if not screenshot.is_file() or not screenshot.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"):
        raise SystemExit(f"Quesail did not render its workspace: {binary}")
print(f"Quesail opened and rendered its workspace: {binary}")
