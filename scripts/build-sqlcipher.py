#!/usr/bin/env python3
"""Build standalone libsqlcipher shared library from SQLCipher amalgamation + OpenSSL."""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import tarfile
import tempfile
import urllib.request
from pathlib import Path

DEFAULT_VERSION = "4.6.1"
COMMON_CFLAGS = [
    "-DSQLITE_HAS_CODEC",
    "-DSQLITE_TEMP_STORE=2",
    "-DSQLCIPHER_CRYPTO_OPENSSL",
    "-DSQLITE_EXTRA_INIT=sqlcipher_extra_init",
    "-DSQLITE_EXTRA_SHUTDOWN=sqlcipher_extra_shutdown",
    "-DSQLITE_ENABLE_FTS5",
    "-DSQLITE_ENABLE_JSON1",
    "-DSQLITE_ENABLE_RTREE",
    "-DSQLITE_ENABLE_COLUMN_METADATA",
    "-DSQLITE_THREADSAFE=1",
]


def download_and_extract_source(version: str, work_dir: Path) -> Path:
    url = f"https://github.com/sqlcipher/sqlcipher/archive/refs/tags/v{version}.tar.gz"
    archive = work_dir / f"sqlcipher-{version}.tar.gz"
    print(f"Downloading {url}")
    urllib.request.urlretrieve(url, archive)
    with tarfile.open(archive, "r:gz") as tf:
        tf.extractall(work_dir)
    src = work_dir / f"sqlcipher-{version}"
    if not src.is_dir():
        candidates = [p for p in work_dir.iterdir() if p.is_dir() and p.name.startswith("sqlcipher")]
        if not candidates:
            raise RuntimeError(f"Extracted SQLCipher source directory not found under {work_dir}")
        src = candidates[0]
    return src


def ensure_amalgamation(src_dir: Path, platform: str) -> Path:
    amalgamation = src_dir / "sqlite3.c"
    if amalgamation.is_file():
        return amalgamation
    if platform.startswith("windows"):
        raise RuntimeError(
            "SQLCipher sqlite3.c amalgamation not found; pass --source-dir pointing to a prepared amalgamation on Windows."
        )
    configure = src_dir / "configure"
    if not configure.is_file():
        raise RuntimeError(f"Neither sqlite3.c nor configure found in {src_dir}")
    cmd = [
        str(configure),
        "--with-tempstore=yes",
        "CFLAGS=-DSQLITE_HAS_CODEC -DSQLCIPHER_CRYPTO_OPENSSL",
    ]
    subprocess.check_call(cmd, cwd=src_dir)
    subprocess.check_call(["make", "sqlite3.c"], cwd=src_dir)
    if not amalgamation.is_file():
        raise RuntimeError("Failed to generate sqlite3.c amalgamation")
    return amalgamation


def openssl_flags_unix(platform: str) -> tuple[list[str], list[str]]:
    if platform.startswith("macos"):
        brew_prefix = os.environ.get("OPENSSL_ROOT_DIR", "")
        if not brew_prefix:
            brew = shutil.which("brew")
            if brew:
                res = subprocess.run([brew, "--prefix", "openssl@3"], capture_output=True, text=True, check=False)
                if res.returncode == 0 and res.stdout.strip():
                    brew_prefix = res.stdout.strip()
        if brew_prefix and Path(brew_prefix).is_dir():
            return [f"-I{brew_prefix}/include"], [f"-L{brew_prefix}/lib", "-lcrypto"]
    pkg_config = shutil.which("pkg-config")
    if pkg_config:
        res_c = subprocess.run([pkg_config, "--cflags", "libcrypto"], capture_output=True, text=True, check=False)
        res_l = subprocess.run([pkg_config, "--libs", "libcrypto"], capture_output=True, text=True, check=False)
        if res_c.returncode == 0 and res_l.returncode == 0:
            return res_c.stdout.split(), res_l.stdout.split()
    return [], ["-lcrypto"]


def verify_symbols_unix(lib_path: Path) -> None:
    nm = shutil.which("nm")
    if not nm:
        return
    flags = ["-gU"] if lib_path.suffix == ".dylib" else ["-D", "--defined-only"]
    out = subprocess.check_output([nm, *flags, str(lib_path)], text=True)
    for sym in ("sqlite3_open_v2", "sqlite3_key"):
        if sym not in out:
            raise RuntimeError(f"Expected exported symbol '{sym}' missing from {lib_path}")
    print(f"Verified symbols in {lib_path.name}")


def build_unix(amalgamation: Path, dest: Path, platform: str) -> Path:
    dest.mkdir(parents=True, exist_ok=True)
    inc_flags, lib_flags = openssl_flags_unix(platform)
    is_macos = platform.startswith("macos")
    lib_name = "libsqlcipher.dylib" if is_macos else "libsqlcipher.so"
    out_lib = dest / lib_name
    cc = os.environ.get("CC") or ("clang" if is_macos else "gcc")
    cmd = [cc, "-O2", "-fPIC"]
    if is_macos:
        cmd.extend(["-dynamiclib", "-install_name", f"@loader_path/{lib_name}"])
    else:
        cmd.append("-shared")
    cmd.extend(COMMON_CFLAGS)
    cmd.extend(inc_flags)
    cmd.extend([str(amalgamation), "-o", str(out_lib)])
    cmd.extend(lib_flags)
    if not is_macos:
        cmd.extend(["-lpthread", "-ldl", "-lm"])
    else:
        cmd.append("-lpthread")
    print("Running:", " ".join(cmd))
    subprocess.check_call(cmd)
    if is_macos:
        codesign = shutil.which("codesign")
        if codesign:
            subprocess.check_call([codesign, "--force", "--sign", "-", str(out_lib)])
    verify_symbols_unix(out_lib)
    return out_lib


def build_windows(amalgamation: Path, dest: Path) -> Path:
    dest.mkdir(parents=True, exist_ok=True)
    out_lib = dest / "sqlcipher.dll"
    openssl_root = os.environ.get("OPENSSL_ROOT_DIR", "")
    cflags = ["/nologo", "/O2", "/LD", "/MD", *COMMON_CFLAGS, "/DSQLITE_API=__declspec(dllexport)"]
    link_args: list[str] = []
    if openssl_root and Path(openssl_root).is_dir():
        cflags.append(f"/I{openssl_root}/include")
        link_args.append(f"/LIBPATH:{openssl_root}/lib")
        link_args.append(f"/LIBPATH:{openssl_root}/lib/VC/x64/MD")
    link_args.extend(["libcrypto.lib", "ws2_32.lib", "crypt32.lib", "advapi32.lib"])
    cmd = ["cl", *cflags, str(amalgamation), f"/Fe:{out_lib}", "/link", *link_args]
    print("Running:", " ".join(cmd))
    subprocess.check_call(cmd)
    return out_lib


def copy_license(src_dir: Path, dest: Path) -> None:
    for name in ("LICENSE", "LICENSE.md", "LICENSE.txt"):
        candidate = src_dir / name
        if candidate.is_file():
            shutil.copy2(candidate, dest / "LICENSE")
            return


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--platform",
        required=True,
        choices=("macos-arm64", "macos-x86_64", "windows-x86_64", "linux-x86_64", "linux-arm64"),
    )
    parser.add_argument("--version", default=DEFAULT_VERSION)
    parser.add_argument("--source-dir", type=Path, default=None, help="Existing SQLCipher source directory")
    parser.add_argument("--dest", type=Path, required=True)
    args = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix="quesail-sqlcipher-") as tmp:
        src_dir = args.source_dir if args.source_dir else download_and_extract_source(args.version, Path(tmp))
        amalgamation = ensure_amalgamation(src_dir, args.platform)
        if args.platform.startswith("windows"):
            build_windows(amalgamation, args.dest)
        else:
            build_unix(amalgamation, args.dest, args.platform)
        copy_license(src_dir, args.dest)


if __name__ == "__main__":
    main()
