#!/usr/bin/env python3
"""Download and verify the official DuckDB C SDK for building quesail-duckdb-worker."""
import argparse
import hashlib
import shutil
import tempfile
import time
import urllib.request
import zipfile
from pathlib import Path

DUCKDB_VERSION = "1.2.2"
BASE_URL = f"https://github.com/duckdb/duckdb/releases/download/v{DUCKDB_VERSION}"

PLATFORM_ASSETS = {
    "macos-arm64": (
        "libduckdb-osx-universal.zip",
        "libduckdb.dylib",
        "150588828afd4e84cc7b13f69ba62247147a20c814a8b9a21efa55531d2fd3c9",
    ),
    "macos-x86_64": (
        "libduckdb-osx-universal.zip",
        "libduckdb.dylib",
        "150588828afd4e84cc7b13f69ba62247147a20c814a8b9a21efa55531d2fd3c9",
    ),
    "windows-x86_64": (
        "libduckdb-windows-amd64.zip",
        "duckdb.dll",
        "8fa8b50b49d0ec9a84a95edff9bfa926b8ae336d5d9a3a6442ea494606ebc9c7",
    ),
    "linux-x86_64": (
        "libduckdb-linux-amd64.zip",
        "libduckdb.so",
        "91b06f8d4bca471bab4f46c676ae2a58c9ca18987d0ec3d25fd95aabaf9eef3e",
    ),
    "linux-arm64": (
        "libduckdb-linux-aarch64.zip",
        "libduckdb.so",
        "dc7146d861712a3b5f75a08e4e220306db713133933246c5b2cc39274d188828",
    ),
}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1024 * 1024):
            h.update(chunk)
    return h.hexdigest()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--platform", required=True, choices=sorted(PLATFORM_ASSETS.keys()))
    parser.add_argument("--dest", required=True, type=Path)
    args = parser.parse_args()

    asset_name, lib_name, expected_sha = PLATFORM_ASSETS[args.platform]
    if len(expected_sha) != 64:
        raise SystemExit(f"Pinned SHA-256 missing for {args.platform}")

    include_dir = args.dest / "include"
    lib_dir = args.dest / "lib"
    marker = args.dest / ".duckdb-version"
    if (
        (include_dir / "duckdb.h").is_file()
        and (lib_dir / lib_name).is_file()
        and marker.is_file()
        and marker.read_text(encoding="ascii").strip() == DUCKDB_VERSION
    ):
        print(f"Reusing cached DuckDB {DUCKDB_VERSION} SDK at {args.dest}")
        return

    with tempfile.TemporaryDirectory(prefix="quesail-duckdb-sdk-") as tmp:
        tmp_path = Path(tmp)
        archive = tmp_path / asset_name
        url = f"{BASE_URL}/{asset_name}"
        print(f"Downloading {url} ...")
        last_err: Exception | None = None
        for attempt in range(1, 4):
            try:
                urllib.request.urlretrieve(url, archive)
                last_err = None
                break
            except Exception as exc:
                last_err = exc
                if attempt < 3:
                    time.sleep(2 * attempt)
        if last_err is not None:
            raise SystemExit(f"Failed to download {url}: {last_err}")
        actual_sha = sha256_file(archive)
        if actual_sha != expected_sha:
            raise SystemExit(
                f"SHA-256 mismatch for {asset_name}: expected {expected_sha}, got {actual_sha}"
            )
        raw_dir = tmp_path / "raw"
        with zipfile.ZipFile(archive, "r") as zf:
            zf.extractall(raw_dir)
        if args.dest.exists():
            shutil.rmtree(args.dest)
        include_dir.mkdir(parents=True, exist_ok=True)
        lib_dir.mkdir(parents=True, exist_ok=True)
        for header in raw_dir.glob("*.h*"):
            shutil.copy2(header, include_dir / header.name)
        for lib_file in raw_dir.iterdir():
            if lib_file.is_file() and (
                lib_file.name == lib_name
                or lib_file.name.endswith((".dylib", ".so", ".dll", ".lib"))
            ):
                shutil.copy2(lib_file, lib_dir / lib_file.name)
        if not (include_dir / "duckdb.h").is_file() or not (lib_dir / lib_name).is_file():
            raise SystemExit(f"Expected duckdb.h and {lib_name} in extracted {asset_name}")
        marker.write_text(f"{DUCKDB_VERSION}\n", encoding="ascii")
        print(f"Installed DuckDB {DUCKDB_VERSION} SDK for {args.platform} at {args.dest}")


if __name__ == "__main__":
    main()
