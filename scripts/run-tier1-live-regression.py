#!/usr/bin/env python3
"""Run Quesail's Tier-1 five-engine live golden-path regression suite.

Engines:
  sqlite  - always-available local fixture smoke
  mysql   - MySQL 8 (QUESAIL_LIVE_MYSQL_*)
  pg      - PostgreSQL (QUESAIL_LIVE_PG_*)
  dameng  - Dameng DM8 (QUESAIL_LIVE_DAMENG_*)
  oracle  - Oracle (QUESAIL_LIVE_ORACLE_*)
  mssql   - SQL Server (QUESAIL_LIVE_MSSQL_*)

Secrets are never written to disk, logged, or embedded in templates.
"""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys
import time

ENGINE_SLOTS: dict[str, tuple[str, str | None]] = {
    "sqlite": ("sqliteLocalGoldenPath", None),
    "mysql": ("mysqlLiveGoldenPath", "QUESAIL_LIVE_MYSQL_PORT"),
    "pg": ("postgresLiveGoldenPath", "QUESAIL_LIVE_PG_PORT"),
    "dameng": ("damengLiveGoldenPath", "QUESAIL_LIVE_DAMENG_PORT"),
    "oracle": ("oracleLiveGoldenPath", "QUESAIL_LIVE_ORACLE_PORT"),
    "mssql": ("sqlServerLiveGoldenPath", "QUESAIL_LIVE_MSSQL_PORT"),
}

COMPOSE_TEMPLATE = """\
# Ephemeral Tier-1 test database template (copy outside git and export passwords via env).
services:
  mysql:
    image: mysql:8.4
    environment:
      MYSQL_ROOT_PASSWORD: ${QUESAIL_LIVE_MYSQL_PASSWORD:?set QUESAIL_LIVE_MYSQL_PASSWORD}
      MYSQL_DATABASE: test
    ports:
      - "127.0.0.1:${QUESAIL_LIVE_MYSQL_PORT:-3306}:3306"

  postgres:
    image: postgres:16
    environment:
      POSTGRES_PASSWORD: ${QUESAIL_LIVE_PG_PASSWORD:?set QUESAIL_LIVE_PG_PASSWORD}
      POSTGRES_DB: postgres
    ports:
      - "127.0.0.1:${QUESAIL_LIVE_PG_PORT:-5432}:5432"

  mssql:
    image: mcr.microsoft.com/mssql/server:2022-latest
    environment:
      ACCEPT_EULA: "Y"
      MSSQL_SA_PASSWORD: ${QUESAIL_LIVE_MSSQL_PASSWORD:?set QUESAIL_LIVE_MSSQL_PASSWORD}
    ports:
      - "127.0.0.1:${QUESAIL_LIVE_MSSQL_PORT:-1433}:1433"

  oracle:
    image: gvenzl/oracle-free:23-slim
    environment:
      ORACLE_PASSWORD: ${QUESAIL_LIVE_ORACLE_PASSWORD:?set QUESAIL_LIVE_ORACLE_PASSWORD}
    ports:
      - "127.0.0.1:${QUESAIL_LIVE_ORACLE_PORT:-1521}:1521"

  # Dameng DM8 requires a locally licensed/mirrored image; replace image tag as needed.
  dameng:
    image: ${QUESAIL_DM8_IMAGE:-dameng/dm8:local}
    profiles: ["dameng"]
    environment:
      SYSDBA_PWD: ${QUESAIL_LIVE_DAMENG_PASSWORD:?set QUESAIL_LIVE_DAMENG_PASSWORD}
    ports:
      - "127.0.0.1:${QUESAIL_LIVE_DAMENG_PORT:-5236}:5236"
"""


def is_git_tracked(path: Path, repo_root: Path) -> bool:
    proc = subprocess.run(
        ["git", "-C", str(repo_root), "ls-files", "--error-unmatch", str(path)],
        capture_output=True,
        text=True,
        check=False,
    )
    return proc.returncode == 0


def load_env_file(env_file: Path, repo_root: Path, env: dict[str, str]) -> None:
    resolved = env_file.resolve(strict=True)
    if is_git_tracked(resolved, repo_root):
        raise SystemExit(f"Refusing to load git-tracked env file (do not commit credentials): {resolved}")
    for raw_line in resolved.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        key = key.strip()
        if key.startswith("export "):
            key = key[len("export "):].strip()
        value = value.strip()
        if len(value) >= 2 and value[0] == value[-1] and value[0] in ("'", '"'):
            value = value[1:-1]
        if key:
            env[key] = value


def find_test_binary(build_dir: Path) -> Path:
    candidates = [
        build_dir / "quesail-tier1-live-golden-tests",
        build_dir / "quesail-tier1-live-golden-tests.exe",
        build_dir / "Release" / "quesail-tier1-live-golden-tests.exe",
    ]
    for cand in candidates:
        if cand.is_file():
            return cand
    raise SystemExit(f"Test binary not found under {build_dir}; run without --no-build first.")


def main() -> int:
    parser = argparse.ArgumentParser(description="Run Quesail Tier-1 live golden-path regression tests.")
    parser.add_argument("--list", action="store_true", help="List available engine slots and env configuration status")
    parser.add_argument("--engines", default="all", help="Comma-separated engines (default: all)")
    parser.add_argument("--env-file", default="", help="Path to untracked KEY=VALUE env file (never logged)")
    parser.add_argument("--build-dir", default="build", help="CMake build directory (default: build)")
    parser.add_argument("--no-build", action="store_true", help="Skip building quesail-tier1-live-golden-tests")
    parser.add_argument("--compose-template", action="store_true", help="Print ephemeral docker-compose.yml template")
    args = parser.parse_args()

    if args.compose_template:
        print(COMPOSE_TEMPLATE)
        return 0

    repo_root = Path(__file__).resolve().parent.parent
    env = dict(os.environ)
    env.setdefault("QT_QPA_PLATFORM", "offscreen")
    if args.env_file.strip():
        load_env_file(Path(args.env_file), repo_root, env)

    if args.list:
        print(f"{'Engine':<10} {'Slot':<26} {'Status'}")
        print("-" * 58)
        for eng, (slot, port_var) in ENGINE_SLOTS.items():
            if port_var is None:
                status = "ready (local fixture)"
            elif env.get(port_var, "").strip():
                status = f"configured ({port_var})"
            else:
                status = f"not set ({port_var})"
            print(f"{eng:<10} {slot:<26} {status}")
        return 0

    if args.engines.strip().lower() == "all":
        selected = list(ENGINE_SLOTS.keys())
    else:
        selected = [e.strip().lower() for e in args.engines.split(",") if e.strip()]
        unknown = [e for e in selected if e not in ENGINE_SLOTS]
        if unknown:
            raise SystemExit(f"Unknown engine(s): {', '.join(unknown)}. Valid: {', '.join(ENGINE_SLOTS.keys())}")

    build_dir = Path(args.build_dir)
    if not build_dir.is_absolute():
        build_dir = repo_root / build_dir
    if not args.no_build:
        print(f"Building quesail-tier1-live-golden-tests in {build_dir}...")
        proc = subprocess.run(
            ["cmake", "--build", str(build_dir), "--target", "quesail-tier1-live-golden-tests"],
            check=False,
        )
        if proc.returncode != 0:
            return proc.returncode

    test_bin = find_test_binary(build_dir)
    results: list[tuple[str, str, float]] = []
    failed = False
    for eng in selected:
        slot, port_var = ENGINE_SLOTS[eng]
        t0 = time.monotonic()
        proc = subprocess.run(
            [str(test_bin), slot],
            env=env,
            capture_output=True,
            text=True,
            check=False,
        )
        elapsed = time.monotonic() - t0
        combined = proc.stdout + proc.stderr
        if proc.returncode != 0:
            status = "FAIL"
            failed = True
            print(combined.strip())
        elif "SKIP   :" in combined:
            status = f"SKIP ({port_var or 'driver'})"
        else:
            status = "PASS"
        results.append((eng, status, elapsed))

    print("\n=== Tier-1 Live Golden Regression Summary ===")
    print(f"{'Engine':<10} {'Result':<34} {'Time'}")
    print("-" * 56)
    for eng, status, elapsed in results:
        print(f"{eng:<10} {status:<34} {elapsed:.2f}s")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
