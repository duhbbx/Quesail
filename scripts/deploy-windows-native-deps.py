#!/usr/bin/env python3
"""Bundle and verify native runtime DLLs (libmariadb, libpq, licenses) for modern Windows."""
from collections import deque
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

SYSTEM_DLLS = {
    "advapi32.dll", "bcrypt.dll", "bcryptprimitives.dll", "combase.dll",
    "comctl32.dll", "comdlg32.dll", "credui.dll", "crypt32.dll", "cryptui.dll",
    "d3d11.dll", "d3d9.dll", "dbghelp.dll", "dnsapi.dll", "dwmapi.dll",
    "dxgi.dll", "dxguid.dll", "gdi32.dll", "glu32.dll", "hid.dll",
    "imm32.dll", "iphlpapi.dll", "kernel32.dll", "mpr.dll", "msimg32.dll",
    "msvcrt.dll", "ncrypt.dll", "netapi32.dll", "normaliz.dll",
    "odbc32.dll", "odbccp32.dll", "ole32.dll", "oleaut32.dll", "opengl32.dll",
    "pdh.dll", "powrprof.dll", "psapi.dll", "rpcrt4.dll", "sechost.dll",
    "secur32.dll", "setupapi.dll", "shcore.dll", "shell32.dll", "shlwapi.dll",
    "sspicli.dll", "ucrtbase.dll", "user32.dll", "userenv.dll", "uuid.dll",
    "uxtheme.dll", "version.dll", "winhttp.dll", "wininet.dll", "winmm.dll",
    "winspool.drv", "wintrust.dll", "wldap32.dll", "ws2_32.dll", "wtsapi32.dll",
}

VENDORS_NEVER_SYSTEM = (
    "libpq", "libmariadb", "libmysql", "libcrypto", "libssl",
    "libiconv", "libintl", "libssh2", "zlib", "zstd",
)


def parse_cmake_cache(cache_path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith(("#", "//")):
            continue
        match = re.match(r"^([^:=]+):[^=]*=(.*)$", line)
        if match:
            values[match.group(1)] = match.group(2)
    return values


def dumpbin_dependents(dumpbin_exe: str, binary: Path) -> list[str]:
    out = subprocess.check_output(
        [dumpbin_exe, "/nologo", "/dependents", str(binary)],
        text=True,
        errors="replace",
    )
    deps: list[str] = []
    in_section = False
    for line in out.splitlines():
        stripped = line.strip()
        if "Image has the following dependencies:" in line:
            in_section = True
            continue
        if in_section:
            if not stripped:
                continue
            if stripped.startswith(("Summary", "Dump of file")):
                break
            if stripped.lower().endswith(".dll"):
                deps.append(stripped)
    return deps


def is_virtual_api_set(name_lower: str) -> bool:
    return name_lower.startswith(("api-ms-win-", "ext-ms-win-"))


def find_dll(dep: str, search_dirs: list[Path]) -> Path | None:
    dep_lower = dep.lower()
    for directory in search_dirs:
        if not directory.is_dir():
            continue
        direct = directory / dep
        if direct.is_file():
            return direct
        for candidate in directory.iterdir():
            if candidate.is_file() and candidate.name.lower() == dep_lower:
                return candidate
    return None


def main() -> int:
    if len(sys.argv) != 3:
        raise SystemExit("Usage: deploy-windows-native-deps.py <build_dir> <stage_dir>")
    build_dir = Path(sys.argv[1]).resolve(strict=True)
    stage_dir = Path(sys.argv[2]).resolve(strict=True)
    cache = parse_cmake_cache(build_dir / "CMakeCache.txt")

    # 1. Copy bundled libmariadb.dll if built.
    for candidate in (build_dir / "libmariadb.dll", build_dir / "Release" / "libmariadb.dll"):
        if candidate.is_file():
            shutil.copy2(candidate, stage_dir / "libmariadb.dll")
            break

    # 2. Copy collected third-party driver licenses.
    licenses_src = build_dir / "driver-licenses"
    if licenses_src.is_dir():
        licenses_dst = stage_dir / "licenses"
        licenses_dst.mkdir(parents=True, exist_ok=True)
        for item in licenses_src.iterdir():
            if item.is_file():
                shutil.copy2(item, licenses_dst / item.name)

    # 3. Discover PostgreSQL bin directories if PostgreSQL is enabled.
    search_dirs: list[Path] = []
    seed_dlls: list[Path] = []
    pg_enabled = cache.get("QUESAIL_POSTGRES_ENABLED", "").upper() in ("1", "TRUE", "ON")
    for key in ("PostgreSQL_LIBRARY_RELEASE", "PostgreSQL_LIBRARY_DEBUG", "PostgreSQL_LIBRARIES", "PostgreSQL_INCLUDE_DIR"):
        raw = cache.get(key, "")
        for part in raw.split(";"):
            part = part.strip()
            if not part:
                continue
            p = Path(part)
            for ancestor in (p.parent, p.parent.parent):
                for sub in (ancestor / "bin", ancestor / "lib", ancestor):
                    if sub.is_dir() and sub not in search_dirs:
                        search_dirs.append(sub)
    for pg_env in ("PostgreSQL_ROOT", "PGHOME", "PGBIN"):
        val = os.environ.get(pg_env)
        if val:
            root = Path(val)
            for sub in (root / "bin", root):
                if sub.is_dir() and sub not in search_dirs:
                    search_dirs.append(sub)
    for path_entry in os.environ.get("PATH", "").split(os.pathsep):
        if path_entry:
            p = Path(path_entry)
            if p.is_dir() and p not in search_dirs:
                search_dirs.append(p)

    if pg_enabled:
        libpq = find_dll("libpq.dll", search_dirs)
        if not libpq:
            raise SystemExit(f"PostgreSQL enabled in CMakeCache.txt, but libpq.dll not found in {search_dirs}")
        dest = stage_dir / libpq.name
        if not dest.exists():
            shutil.copy2(libpq, dest)
        seed_dlls.append(dest)

    dumpbin_exe = shutil.which("dumpbin")
    if not dumpbin_exe:
        raise SystemExit("dumpbin.exe not found on PATH; run inside Visual Studio developer environment")

    # Recursively stage non-system dependencies for seed DLLs and quesail.exe / libmariadb.dll.
    system_root = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32"
    queue: deque[Path] = deque()
    for candidate in (stage_dir / "quesail.exe", stage_dir / "quesail-cli.exe", stage_dir / "libmariadb.dll", *seed_dlls):
        if candidate.is_file():
            queue.append(candidate)

    inspected: set[Path] = set()
    copied: list[str] = []
    missing: list[tuple[str, str]] = []
    while queue:
        target = queue.popleft()
        if target in inspected:
            continue
        inspected.add(target)
        for dep in dumpbin_dependents(dumpbin_exe, target):
            dep_lower = dep.lower()
            if (stage_dir / dep).is_file() or any(p.name.lower() == dep_lower for p in stage_dir.iterdir() if p.is_file()):
                continue
            if is_virtual_api_set(dep_lower) or dep_lower in SYSTEM_DLLS:
                continue
            # Check System32 only for Windows OS DLLs, never vendor runtime libs.
            if not dep_lower.startswith(VENDORS_NEVER_SYSTEM) and (system_root / dep).is_file():
                continue
            found = find_dll(dep, search_dirs)
            if found:
                dst = stage_dir / found.name
                shutil.copy2(found, dst)
                copied.append(f"{found} -> {dst.name}")
                queue.append(dst)
            else:
                missing.append((target.name, dep))

    if copied:
        print("Staged native dependency DLLs:")
        for line in copied:
            print(" ", line)
    if missing:
        details = ", ".join(f"{src} -> {dep}" for src, dep in missing)
        raise SystemExit(f"Missing non-system Windows runtime DLL(s): {details}")
    print(f"Verified PE dependencies across {len(inspected)} Windows binaries.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
