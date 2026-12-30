#!/usr/bin/env python3
"""Create self-contained release assets separate from Quesail application packages."""
import argparse
import hashlib
import json
import os
import platform as py_platform
import re
import shutil
import subprocess
import tarfile
import tempfile
import zipfile
from pathlib import Path


def write_sha256(output: Path) -> str:
    with output.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    output.with_suffix(output.suffix + ".sha256").write_text(
        f"{digest}  {output.name}\n", encoding="ascii"
    )
    return digest


def write_asset(source: Path, paths: list[Path], output: Path) -> str:
    with tarfile.open(output, "w:gz", compresslevel=6, dereference=True) as archive:
        for path in paths:
            archive.add(path, arcname=path.relative_to(source))
    return write_sha256(output)


def write_zip_asset(source: Path, paths: list[Path], output: Path) -> str:
    with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        for root_path in paths:
            if root_path.is_file():
                archive.write(root_path, arcname=root_path.relative_to(source).as_posix())
                continue
            for item in sorted(root_path.rglob("*")):
                if item.is_file():
                    archive.write(item, arcname=item.relative_to(source).as_posix())
    return write_sha256(output)


def host_platform() -> str:
    sys_name = py_platform.system().lower()
    mach = py_platform.machine().lower()
    if mach in ("aarch64", "arm64"):
        arch = "arm64"
    elif mach in ("x86_64", "amd64"):
        arch = "x86_64"
    else:
        return ""
    if sys_name == "darwin":
        return f"macos-{arch}"
    if sys_name == "linux":
        return f"linux-{arch}"
    if sys_name == "windows":
        return f"windows-{arch}"
    return ""


def probe_worker_info(exe: Path) -> dict:
    try:
        res = subprocess.run(
            [str(exe), "--info"],
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )
        if res.returncode == 0 and res.stdout.strip():
            data = json.loads(res.stdout.strip())
            if isinstance(data, dict):
                return data
    except (OSError, subprocess.SubprocessError, json.JSONDecodeError):
        pass
    return {}


def fix_macos_duckdb_install_name(binary: Path, lib_file: Path) -> None:
    if py_platform.system().lower() != "darwin":
        return
    install_name_tool = shutil.which("install_name_tool")
    otool = shutil.which("otool")
    if not install_name_tool or not otool:
        return
    out = subprocess.check_output([otool, "-L", str(binary)], text=True)
    for line in out.splitlines()[1:]:
        dep = line.strip().split(" (", 1)[0]
        if "duckdb" in Path(dep).name.lower() and not dep.startswith("@loader_path/"):
            subprocess.check_call(
                [install_name_tool, "-change", dep, f"@loader_path/{lib_file.name}", str(binary)]
            )
    codesign = shutil.which("codesign")
    if codesign:
        subprocess.check_call([codesign, "--force", "--sign", "-", str(lib_file)])
        subprocess.check_call([codesign, "--force", "--sign", "-", str(binary)])


def find_duckdb_library(build_dir: Path, cache: str, target_platform: str, explicit_lib: Path | None = None) -> Path | None:
    os_name = target_platform.split("-")[0]
    if os_name == "windows":
        candidates: list[Path] = []
        if explicit_lib:
            if explicit_lib.suffix.lower() == ".dll":
                candidates.append(explicit_lib)
            candidates.extend([
                explicit_lib.with_name("duckdb.dll"),
                explicit_lib.parent.parent / "bin" / "duckdb.dll",
            ])
        m = re.search(r"^QUESAIL_DUCKDB_LIBRARY:FILEPATH=(.+)$", cache, re.MULTILINE)
        if m:
            p = Path(m.group(1).strip())
            if p.suffix.lower() == ".dll":
                candidates.append(p)
            candidates.extend([
                p.with_name("duckdb.dll"),
                p.parent.parent / "bin" / "duckdb.dll",
            ])
        candidates.append(build_dir / "duckdb.dll")
        for candidate in candidates:
            if candidate.is_file() and candidate.suffix.lower() == ".dll":
                return candidate
        return None
    if explicit_lib and explicit_lib.is_file():
        return explicit_lib
    m = re.search(r"^QUESAIL_DUCKDB_LIBRARY:FILEPATH=(.+)$", cache, re.MULTILINE)
    if m:
        p = Path(m.group(1).strip())
        if p.is_file():
            return p
    names = {
        "macos": ("libduckdb.dylib",),
        "linux": ("libduckdb.so",),
    }.get(os_name, ())
    for name in names:
        candidate = build_dir / name
        if candidate.is_file():
            return candidate
    return None


def find_duckdb_license(lib_path: Path | None) -> Path | None:
    if not lib_path:
        return None
    for parent in (lib_path.parent, lib_path.parent.parent):
        for name in ("LICENSE", "DuckDB-LICENSE", "LICENSE.txt"):
            c = parent / name
            if c.is_file():
                return c
    return None


def smoke_test_archive(archive_path: Path, exe_name: str, expected_worker: str, expected_proto: int) -> None:
    with tempfile.TemporaryDirectory(prefix="quesail-worker-smoke-") as tmp:
        tmp_path = Path(tmp)
        if archive_path.suffix == ".zip":
            with zipfile.ZipFile(archive_path, "r") as zf:
                zf.extractall(tmp_path)
        else:
            with tarfile.open(archive_path, "r:gz") as tf:
                tf.extractall(tmp_path)
        exe = tmp_path / exe_name
        if not exe.is_file():
            raise RuntimeError(f"Smoke test failed: {exe_name} missing from {archive_path.name}")
        if os.name != "nt":
            exe.chmod(exe.stat().st_mode | 0o755)
        res = subprocess.run([str(exe), "--info"], cwd=tmp_path, capture_output=True, text=True, timeout=10, check=False)
        if res.returncode != 0:
            raise RuntimeError(
                f"Smoke test failed for {archive_path.name}: rc={res.returncode}, stderr={res.stderr.strip()}"
            )
        info = json.loads(res.stdout.strip())
        if info.get("worker") != expected_worker or int(info.get("protocolVersion", 0)) != expected_proto:
            raise RuntimeError(f"Smoke test manifest mismatch for {archive_path.name}: {info}")
        print(f"Smoke test OK: {archive_path.name} -> {res.stdout.strip()}")


def load_worker_versions(path: Path | None) -> dict[str, str]:
    if not path or not path.is_file():
        return {}
    data = json.loads(path.read_text(encoding="utf-8"))
    workers = data.get("workers", {}) if isinstance(data, dict) else {}
    out: dict[str, str] = {}
    if isinstance(workers, dict):
        for worker_id, meta in workers.items():
            if isinstance(meta, dict):
                ver = str(meta.get("version", "")).strip()
                if ver:
                    out[str(worker_id).strip()] = ver.lstrip("vV")
    return out


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument(
        "platform",
        choices=("macos-arm64", "macos-x86_64", "windows-x86_64", "windows7-x86_64", "linux-x86_64", "linux-arm64"),
    )
    parser.add_argument("--version", default="", help="Override version (or 'auto' to use apps/tools/worker-versions.json per worker)")
    parser.add_argument(
        "--worker-versions",
        type=Path,
        default=Path(__file__).resolve().parent.parent / "apps" / "tools" / "worker-versions.json",
        help="Path to worker-versions.json single source of truth",
    )
    parser.add_argument("--duckdb-lib", type=Path, default=None, help="Explicit path to libduckdb shared library")
    parser.add_argument("--sqlcipher-dir", type=Path, default=None, help="Directory containing built libsqlcipher shared library and LICENSE")
    parser.add_argument("--asset-template", default="default", choices=("default", "decoupled"),
                        help="Asset naming: default (Quesail-<ver>-Worker-<Label>-<plat>) or decoupled (Quesail-Worker-<Label>-<ver>-p<N>-<plat>)")
    args = parser.parse_args()
    cache_path = args.build / "CMakeCache.txt"
    cache = cache_path.read_text(encoding="utf-8") if cache_path.is_file() else ""
    worker_versions = load_worker_versions(args.worker_versions)
    raw_version = args.version.strip()
    explicit_version = "" if raw_version in ("", "auto") else raw_version.lstrip("vV")
    if explicit_version:
        app_version = explicit_version
    else:
        version_match = re.search(r"^CMAKE_PROJECT_VERSION:STATIC=(\d+\.\d+\.\d+)$", cache, re.MULTILINE)
        if version_match is not None:
            app_version = version_match[1]
        elif args.asset_template == "decoupled" and worker_versions:
            app_version = ""
        else:
            parser.error("build version missing from CMakeCache.txt (pass --version or provide worker-versions.json with --asset-template decoupled)")
    args.output.mkdir(parents=True, exist_ok=True)
    stem = f"Quesail-{app_version}" if app_version else "Quesail"
    runtime = args.build / "jdbc" / "runtime"
    java = "java.exe" if args.platform.startswith("windows") else "java"
    if app_version and (runtime / "bin" / java).is_file() and (runtime / "release").is_file():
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
    if app_version and (redis / library).is_file() and (redis / "COPYING").is_file():
        write_asset(redis, [redis / library, redis / "COPYING"],
                    args.output / f"{stem}-Driver-Redis-{args.platform}.tar.gz")
    sqlcipher_dir = args.sqlcipher_dir if args.sqlcipher_dir else (args.build / "sqlcipher")
    sqlcipher_lib_name = {
        "macos": "libsqlcipher.dylib",
        "windows": "sqlcipher.dll",
        "windows7": "sqlcipher.dll",
        "linux": "libsqlcipher.so",
    }[args.platform.split("-")[0]]
    if sqlcipher_dir and (sqlcipher_dir / sqlcipher_lib_name).is_file():
        sc_ver = explicit_version or worker_versions.get("sqlcipher", "") or "4.6.1"
        sc_ext = ".zip" if args.platform.startswith("windows") else ".tar.gz"
        sc_asset_name = f"Quesail-Driver-SqlCipher-{sc_ver}-p1-{args.platform}{sc_ext}"
        sc_asset_out = args.output / sc_asset_name
        with tempfile.TemporaryDirectory(prefix="quesail-pkg-sqlcipher-") as sc_tmp:
            sc_stage = Path(sc_tmp)
            for item in sorted(sqlcipher_dir.iterdir()):
                if item.is_file():
                    shutil.copy2(item, sc_stage / item.name)
            sc_manifest = {
                "package": "sqlcipher",
                "worker": "sqlcipher",
                "platform": args.platform,
                "protocolVersion": 1,
                "workerVersion": sc_ver,
                "engineVersion": sc_ver,
                "asset": sc_asset_name,
            }
            (sc_stage / "manifest.json").write_text(
                json.dumps(sc_manifest, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            sc_items = sorted(sc_stage.iterdir())
            if args.platform.startswith("windows"):
                write_zip_asset(sc_stage, sc_items, sc_asset_out)
            else:
                write_asset(sc_stage, sc_items, sc_asset_out)
        print(f"Packaged SQLCipher: {sc_asset_out.name}")
    if args.platform != "windows7-x86_64":
        exe_suffix = ".exe" if args.platform.startswith("windows") else ""
        workers = (
            ("quesail-mongo-worker", "Mongo", "mongo-worker", "mongo", 1),
            ("quesail-cassandra-worker", "Cassandra", "cassandra-worker", "cassandra", 1),
            ("quesail-kafka-worker", "Kafka", "kafka-worker", "kafka", 1),
            ("quesail-zookeeper-worker", "ZooKeeper", "zookeeper-worker", "zookeeper", 1),
            ("quesail-duckdb-worker", "DuckDB", "duckdb-worker", "duckdb", 2),
            ("quesail-nebula-worker", "Nebula", "nebula-worker", "nebula", 1),
            ("quesail-servicebus-worker", "ServiceBus", "servicebus-worker", "servicebus", 1),
        )
        can_smoke = host_platform() == args.platform or (
            host_platform() == "macos-arm64"
            and args.platform == "macos-x86_64"
            and subprocess.run(["arch", "-x86_64", "/usr/bin/true"], check=False).returncode == 0
        )
        for binary_base, label, pkg_key, worker_id, proto_ver in workers:
            binary = args.build / f"{binary_base}{exe_suffix}"
            if not binary.is_file():
                continue
            ext = ".zip" if args.platform.startswith("windows") else ".tar.gz"
            worker_ver = explicit_version or worker_versions.get(worker_id, "") or app_version
            if not worker_ver:
                raise RuntimeError(f"Missing version for worker '{worker_id}' (pass --version or update worker-versions.json)")
            if args.asset_template == "decoupled":
                asset_name = f"Quesail-Worker-{label}-{worker_ver}-p{proto_ver}-{args.platform}{ext}"
            else:
                asset_name = f"{stem}-Worker-{label}-{args.platform}{ext}"
            asset_out = args.output / asset_name
            with tempfile.TemporaryDirectory(prefix=f"quesail-pkg-{label}-") as stage_tmp:
                stage = Path(stage_tmp)
                staged_bin = stage / binary.name
                shutil.copy2(binary, staged_bin)
                if os.name != "nt":
                    staged_bin.chmod(0o755)
                if binary_base == "quesail-duckdb-worker":
                    duck_lib = find_duckdb_library(args.build, cache, args.platform, args.duckdb_lib)
                    if duck_lib is None:
                        raise RuntimeError("libduckdb not found when packaging quesail-duckdb-worker")
                    staged_lib = stage / duck_lib.name
                    shutil.copy2(duck_lib, staged_lib)
                    if args.platform.startswith("macos"):
                        fix_macos_duckdb_install_name(staged_bin, staged_lib)
                    elif args.platform.startswith("linux") and not duck_lib.name.endswith(".so"):
                        pass
                    lic = find_duckdb_license(duck_lib)
                    if lic:
                        shutil.copy2(lic, stage / "DuckDB-LICENSE")
                info = probe_worker_info(staged_bin) if can_smoke else {}
                probed_ver = str(info.get("workerVersion", "")).strip()
                if not probed_ver or probed_ver == "dev":
                    probed_ver = worker_ver
                manifest = {
                    "package": pkg_key,
                    "worker": worker_id,
                    "platform": args.platform,
                    "protocolVersion": int(info.get("protocolVersion", proto_ver)),
                    "workerVersion": probed_ver,
                    "engineVersion": str(info.get("engineVersion", "")),
                    "capabilities": list(info.get("capabilities", [])),
                    "asset": asset_out.name,
                }
                (stage / "manifest.json").write_text(
                    json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                    encoding="utf-8",
                )
                items = sorted(stage.iterdir())
                if args.platform.startswith("windows"):
                    write_zip_asset(stage, items, asset_out)
                else:
                    write_asset(stage, items, asset_out)
                if can_smoke:
                    smoke_test_archive(asset_out, binary.name, worker_id, proto_ver)


if __name__ == "__main__":
    main()
