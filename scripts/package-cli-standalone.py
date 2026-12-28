#!/usr/bin/env python3
"""Package standalone quesail-cli (and optional quesail-sql) with SHA-256 sidecar."""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import platform
import sys
import tarfile
import zipfile


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest().lower()


def find_binaries(build_dir: pathlib.Path) -> list[pathlib.Path]:
    found: list[pathlib.Path] = []
    for candidates in (
        [build_dir / "quesail-cli", build_dir / "quesail-cli.exe", build_dir / "bin" / "quesail-cli"],
        [build_dir / "bin" / "quesail-sql", build_dir / "quesail-sql", build_dir / "quesail-sql.exe"],
    ):
        for c in candidates:
            if c.is_file():
                found.append(c)
                break
    return found


def package_cli(
    build_dir: pathlib.Path,
    output_dir: pathlib.Path,
    version: str,
    target_os: str,
    arch: str,
    archive_format: str = "tar.gz",
) -> dict:
    binaries = find_binaries(build_dir)
    if not binaries:
        raise FileNotFoundError(f"No quesail-cli binary found in {build_dir}")

    output_dir.mkdir(parents=True, exist_ok=True)
    stem = f"Quesail-{version}-{target_os}-{arch}-CLI"
    if archive_format == "zip":
        archive_path = output_dir / f"{stem}.zip"
        with zipfile.ZipFile(archive_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            for b in binaries:
                zf.write(b, arcname=f"{stem}/{b.name}")
    else:
        archive_path = output_dir / f"{stem}.tar.gz"
        with tarfile.open(archive_path, "w:gz") as tf:
            for b in binaries:
                tf.add(b, arcname=f"{stem}/{b.name}")

    digest = sha256_file(archive_path)
    sidecar = output_dir / f"{archive_path.name}.sha256"
    sidecar.write_text(f"{digest}  {archive_path.name}\n", encoding="utf-8")

    total_binary_bytes = sum(b.stat().st_size for b in binaries)
    return {
        "archive": str(archive_path),
        "sidecar": str(sidecar),
        "sha256": digest,
        "archiveBytes": archive_path.stat().st_size,
        "binaryBytes": total_binary_bytes,
        "binaries": [b.name for b in binaries],
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Package standalone Quesail CLI binaries.")
    parser.add_argument("--build-dir", type=pathlib.Path, required=True)
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--os", dest="target_os", default=platform.system().lower())
    parser.add_argument("--arch", default=platform.machine().lower())
    parser.add_argument("--format", dest="archive_format", choices=("tar.gz", "zip"), default="tar.gz")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()

    try:
        info = package_cli(args.build_dir, args.output_dir, args.version, args.target_os, args.arch, args.archive_format)
    except Exception as exc:
        sys.stderr.write(f"Error: {exc}\n")
        return 1

    if args.json:
        print(json.dumps(info, indent=2, ensure_ascii=False))
    else:
        mb = info["archiveBytes"] / (1024 * 1024)
        print(f"Packaged standalone CLI: {info['archive']} ({mb:.2f} MB, sha256={info['sha256'][:12]}...)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
