#!/usr/bin/env python3
"""Create release assets separate from the Quesail application packages."""
import argparse
import hashlib
import re
import tarfile
import zipfile
from pathlib import Path


def write_asset(source: Path, paths: list[Path], output: Path) -> None:
    with tarfile.open(output, "w:gz", compresslevel=6, dereference=True) as archive:
        for path in paths:
            archive.add(path, arcname=path.relative_to(source))
    with output.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    output.with_suffix(output.suffix + ".sha256").write_text(
        f"{digest}  {output.name}\n", encoding="ascii"
    )


def write_zip_asset(source: Path, paths: list[Path], output: Path) -> None:
    with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        for root_path in paths:
            if root_path.is_file():
                archive.write(root_path, arcname=root_path.relative_to(source).as_posix())
                continue
            for item in sorted(root_path.rglob("*")):
                if item.is_file():
                    archive.write(item, arcname=item.relative_to(source).as_posix())
    with output.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    output.with_suffix(output.suffix + ".sha256").write_text(
        f"{digest}  {output.name}\n", encoding="ascii"
    )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("platform", choices=("macos-arm64", "macos-x86_64", "windows-x86_64", "windows7-x86_64", "linux-x86_64", "linux-arm64"))
    args = parser.parse_args()
    cache = (args.build / "CMakeCache.txt").read_text(encoding="utf-8")
    version = re.search(r"^CMAKE_PROJECT_VERSION:STATIC=(\d+\.\d+\.\d+)$", cache, re.MULTILINE)
    if version is None:
        parser.error("build version missing from CMakeCache.txt")
    args.output.mkdir(parents=True, exist_ok=True)
    stem = f"Quesail-{version[1]}"
    runtime = args.build / "jdbc" / "runtime"
    java = "java.exe" if args.platform.startswith("windows") else "java"
    if (runtime / "bin" / java).is_file() and (runtime / "release").is_file():
        if args.platform == "windows7-x86_64":
            write_zip_asset(runtime, sorted(runtime.iterdir()), args.output / f"{stem}-JRE-{args.platform}.zip")
        else:
            write_asset(runtime, sorted(runtime.iterdir()), args.output / f"{stem}-JRE-{args.platform}.tar.gz")
    redis = args.build / "driver-runtime" / "redis"
    library = {
        "macos": "libquesail-hiredis.dylib",
        "windows": "quesail-hiredis.dll",
        "windows7": "quesail-hiredis.dll",
        "linux": "libquesail-hiredis.so",
    }[args.platform.split("-")[0]]
    if (redis / library).is_file() and (redis / "COPYING").is_file():
        write_asset(redis, [redis / library, redis / "COPYING"],
                    args.output / f"{stem}-Driver-Redis-{args.platform}.tar.gz")
    if args.platform != "windows7-x86_64":
        exe_suffix = ".exe" if args.platform.startswith("windows") else ""
        workers = (
            ("quesail-mongo-worker", "Mongo"),
            ("quesail-cassandra-worker", "Cassandra"),
            ("quesail-kafka-worker", "Kafka"),
            ("quesail-zookeeper-worker", "ZooKeeper"),
            ("quesail-duckdb-worker", "DuckDB"),
            ("quesail-nebula-worker", "Nebula"),
        )
        for binary_base, label in workers:
            binary = args.build / f"{binary_base}{exe_suffix}"
            if not binary.is_file():
                continue
            ext = ".zip" if args.platform.startswith("windows") else ".tar.gz"
            asset_out = args.output / f"{stem}-Worker-{label}-{args.platform}{ext}"
            if args.platform.startswith("windows"):
                write_zip_asset(args.build, [binary], asset_out)
            else:
                write_asset(args.build, [binary], asset_out)


if __name__ == "__main__":
    main()
