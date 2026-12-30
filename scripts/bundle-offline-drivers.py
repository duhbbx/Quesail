#!/usr/bin/env python3
"""Inspect, fetch, verify, install, and bundle Quesail offline JDBC/runtime drivers.

Parses src/core/driver_packages.cpp as the single source of truth for pinned Maven
paths, SHA-256 digests, and download limits. Supports OSS-only release bundling
as well as local/intranet air-gapped bundling (including proprietary drivers).
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import datetime
import gzip
import hashlib
import io
import json
import os
import pathlib
import posixpath
import re
import shutil
import stat
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request
import zipfile

DEFAULT_MAVEN_MIRRORS = (
    "https://maven-central.storage-download.googleapis.com/maven2/",
    "https://repo1.maven.org/maven2/",
    "https://repo.maven.apache.org/maven2/",
)
MAVEN_BASE = DEFAULT_MAVEN_MIRRORS[0]
DEFAULT_MAX_BYTES = 24 * 1024 * 1024
MIB = 1024 * 1024
RETRIES = 3

# Explicit license classification for every JDBC DriverPackage entry in driver_packages.cpp.
LICENSE_CATALOG: dict[str, tuple[str, str]] = {
    "h2": ("oss", "MPL-2.0 / EPL-1.0"),
    "opengauss": ("oss", "MulanPSL-2.0"),
    "trino": ("oss", "Apache-2.0"),
    "prestosql": ("oss", "Apache-2.0"),
    "access": ("oss", "Apache-2.0"),
    "ignite2": ("oss", "Apache-2.0"),
    "hive": ("oss", "Apache-2.0"),
    "neo4j": ("oss", "Apache-2.0"),
    "spanner": ("oss", "Apache-2.0"),
    "sqlserver": ("oss", "MIT"),
    "oceanbase-oracle": ("oss", "LGPL-2.1"),
    "firebird": ("oss", "LGPL-2.1"),
    "ignite3": ("oss", "Apache-2.0"),
    "iotdb": ("oss", "Apache-2.0"),
    "postgresql": ("oss", "BSD-2-Clause"),
    "h2-legacy": ("oss", "MPL-2.0 / EPL-1.0"),
    "hsqldb": ("oss", "BSD-3-Clause"),
    "derby": ("oss", "Apache-2.0"),
    "databricks-sql": ("oss", "Apache-2.0"),
    "snowflake": ("oss", "Apache-2.0"),
    "redshift": ("oss", "Apache-2.0"),
    "kyuubi": ("oss", "Apache-2.0"),
    "dremio": ("oss", "Apache-2.0"),
    "phoenix": ("oss", "Apache-2.0"),
    "kylin": ("oss", "Apache-2.0"),
    "oracle": ("proprietary", "Oracle Free Use Terms"),
    "db2": ("proprietary", "IBM DB2 License"),
    "dameng": ("proprietary", "Dameng Vendor License"),
    "kingbase": ("proprietary", "Kingbase Vendor License"),
    "gaussdb": ("proprietary", "Huawei Cloud License"),
    "iris": ("proprietary", "InterSystems License"),
    "yashandb": ("proprietary", "YashanDB Vendor License"),
    "gbase8s": ("proprietary", "GBase Vendor License"),
    "xugudb": ("proprietary", "XuguDB Vendor License"),
    "informix": ("proprietary", "IBM Informix License"),
    "sap-hana": ("proprietary", "SAP Developer License"),
    "teradata": ("proprietary", "Teradata License"),
    "vertica": ("proprietary", "OpenText Vertica License"),
    "exasol": ("proprietary", "Exasol JDBC License"),
    "impala": ("proprietary", "Cloudera Impala JDBC License"),
}


@dataclass(frozen=True)
class DriverSpec:
    key: str
    enum_name: str
    tier: str
    license_name: str
    rel_path: str
    asset: str
    sha256: str
    max_bytes: int
    direct_url: str = ""

    def download_url(self, mirror: str = MAVEN_BASE) -> str:
        if self.direct_url:
            return self.direct_url
        base = mirror.rstrip("/") + "/"
        return base + self.rel_path.lstrip("/")


def repo_root() -> pathlib.Path:
    return pathlib.Path(__file__).resolve().parents[1]


def strip_cpp_comments(source: str) -> str:
    return re.sub(
        r'"(?:\\.|[^"\\])*"|/\*.*?\*/|//[^\n]*',
        lambda m: "" if m.group(0).startswith("/") else m.group(0),
        source,
        flags=re.DOTALL,
    )


def parse_driver_catalog(root: pathlib.Path | None = None) -> list[DriverSpec]:
    base = root or repo_root()
    cpp_path = base / "src" / "core" / "driver_packages.cpp"
    hpp_path = base / "include" / "quesail" / "driver_packages.hpp"
    if not cpp_path.is_file():
        raise RuntimeError(f"Driver catalog source not found: {cpp_path}")
    text = cpp_path.read_text(encoding="utf-8")

    # 1. Extract DriverPackage enum entries if header is present so coverage drift is caught.
    enum_members: set[str] = set()
    if hpp_path.is_file():
        hpp_text = strip_cpp_comments(hpp_path.read_text(encoding="utf-8"))
        em = re.search(r"enum\s+class\s+DriverPackage\s*\{([^}]+)\}", hpp_text)
        if em:
            enum_members = {item.strip() for item in em.group(1).split(",") if item.strip()}

    # 2. Parse packageKey(...) switch
    key_fn = re.search(
        r"QString\s+packageKey\s*\(\s*DriverPackage\s+\w+\s*\)\s*\{(?P<body>.*?)\n\}",
        text,
        re.DOTALL,
    )
    if not key_fn:
        raise RuntimeError("Could not locate packageKey(DriverPackage) in driver_packages.cpp")
    enum_to_key = {
        m.group(1): m.group(2)
        for m in re.finditer(
            r'case\s+DriverPackage::(\w+)\s*:\s*return\s+(?:QStringLiteral\s*\(\s*)?"([^"]+)"\s*\)?\s*;',
            key_fn.group("body"),
        )
    }
    if enum_members and set(enum_to_key) != enum_members:
        missing = sorted(enum_members - set(enum_to_key))
        raise RuntimeError(f"packageKey() missing DriverPackage members: {missing}")

    # 3. Parse driverDownload(...) switch
    dl_fn = re.search(
        r"DriverDownload\s+driverDownload\s*\(\s*DriverPackage\s+\w+\s*\)\s*\{(?P<body>.*?)\n\}",
        text,
        re.DOTALL,
    )
    if not dl_fn:
        raise RuntimeError("Could not locate driverDownload(DriverPackage) in driver_packages.cpp")
    dl_body = strip_cpp_comments(dl_fn.group("body"))

    switch_m = re.search(r"switch\s*\(\s*\w+\s*\)\s*\{(?P<cases>.*)", dl_body, re.DOTALL)
    if not switch_m:
        raise RuntimeError("Could not locate switch inside driverDownload()")
    cases_text = switch_m.group("cases")

    case_matches = list(re.finditer(r"case\s+DriverPackage::(\w+)\s*:", cases_text))
    specs: list[DriverSpec] = []
    seen_keys: set[str] = set()
    non_maven_platform_packages = {
        "Java",
        "Redis",
        "MongoWorker",
        "CassandraWorker",
        "KafkaWorker",
        "ZooKeeperWorker",
        "DuckDbWorker",
        "NebulaWorker",
        "ServiceBusWorker",
        "FirebirdEmbedded",
        "SqlCipher",
    }

    for idx, match in enumerate(case_matches):
        enum_name = match.group(1)
        start = match.end()
        end = case_matches[idx + 1].start() if idx + 1 < len(case_matches) else len(cases_text)
        block = cases_text[start:end]

        jar_m = re.search(
            r'jar\(\s*"([^"]+)"\s*,\s*"([0-9a-fA-F]{64})"(?:\s*,\s*(\d+)\s*\*\s*mib)?\s*\)',
            block,
        )
        direct_m = re.search(
            r'\{\s*(?:QStringLiteral\s*\(\s*)?"([^"]+)"\s*\)?\s*,\s*'
            r'QUrl\s*\(\s*(?:QStringLiteral\s*\(\s*)?"(https?://[^"]+)"\s*\)?\s*\)\s*,\s*'
            r'QByteArray::fromHex\s*\(\s*"([0-9a-fA-F]{64})"\s*\)\s*'
            r'(?:,\s*(\d+)\s*\*\s*mib)?',
            block,
        )
        if not jar_m and not direct_m:
            # JRE, Redis and out-of-process worker components are GitHub Release platform archives.
            if enum_name not in non_maven_platform_packages:
                raise RuntimeError(f"Unexpected non-jar DriverPackage in driverDownload(): {enum_name}")
            continue

        key = enum_to_key.get(enum_name)
        if not key:
            raise RuntimeError(f"No packageKey() mapping for DriverPackage::{enum_name}")
        if key not in LICENSE_CATALOG:
            raise RuntimeError(f"Driver '{key}' is missing from LICENSE_CATALOG in bundle-offline-drivers.py")

        if jar_m:
            rel_path = jar_m.group(1)
            asset = posixpath.basename(rel_path)
            sha256 = jar_m.group(2).lower()
            max_mib = jar_m.group(3)
            direct_url = ""
        else:
            assert direct_m is not None
            rel_path = ""
            asset = direct_m.group(1)
            direct_url = direct_m.group(2)
            sha256 = direct_m.group(3).lower()
            max_mib = direct_m.group(4)

        if not re.fullmatch(r"[0-9a-f]{64}", sha256):
            raise RuntimeError(f"Invalid SHA-256 for driver '{key}': {sha256}")

        if max_mib:
            max_bytes = int(max_mib) * MIB
        else:
            max_m = re.search(r"maxBytes\s*=\s*(\d+)\s*\*\s*mib", block)
            max_bytes = int(max_m.group(1)) * MIB if max_m else DEFAULT_MAX_BYTES

        tier, license_name = LICENSE_CATALOG[key]
        specs.append(
            DriverSpec(
                key=key,
                enum_name=enum_name,
                tier=tier,
                license_name=license_name,
                rel_path=rel_path,
                asset=asset,
                sha256=sha256,
                max_bytes=max_bytes,
                direct_url=direct_url,
            )
        )
        seen_keys.add(key)

    extra_catalog = sorted(set(LICENSE_CATALOG) - seen_keys)
    if extra_catalog:
        raise RuntimeError(f"LICENSE_CATALOG contains unknown drivers not in driver_packages.cpp: {extra_catalog}")

    return specs


def select_drivers(
    specs: list[DriverSpec],
    tier: str,
    only: str | None = None,
) -> list[DriverSpec]:
    if tier == "oss":
        filtered = [s for s in specs if s.tier == "oss"]
    elif tier == "proprietary":
        filtered = [s for s in specs if s.tier == "proprietary"]
    elif tier == "all":
        filtered = list(specs)
    else:
        raise RuntimeError(f"Unsupported tier: {tier}")

    if only:
        wanted = [item.strip().lower() for item in only.split(",") if item.strip()]
        by_key = {s.key.lower(): s for s in specs}
        unknown = [item for item in wanted if item not in by_key]
        if unknown:
            raise RuntimeError(f"Unknown driver key(s): {', '.join(unknown)}")
        # Notice: --only searches the full parsed catalog, but respects tier unless --tier all is active.
        selected = []
        allowed = {s.key.lower() for s in filtered}
        for key in wanted:
            if key not in allowed:
                raise RuntimeError(
                    f"Driver '{key}' belongs to tier '{by_key[key].tier}', which is excluded by --tier {tier}. "
                    "Pass --include-proprietary or --tier all to include vendor-licensed drivers."
                )
            selected.append(by_key[key])
        return selected

    return filtered


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def safe_rel_parts(raw_name: str) -> tuple[str, ...] | None:
    if not raw_name:
        return None
    normalized = raw_name.replace("\\", "/")
    if normalized.startswith("/") or re.match(r"^[A-Za-z]:", normalized):
        raise RuntimeError(f"Unsafe absolute archive path rejected: {raw_name}")
    parts: list[str] = []
    for part in normalized.split("/"):
        if not part or part == ".":
            continue
        if part == "..":
            raise RuntimeError(f"Unsafe path traversal rejected in archive: {raw_name}")
        parts.append(part)
    return tuple(parts) if parts else None


def safe_extract_tar(tar_path: pathlib.Path, dest_dir: pathlib.Path) -> None:
    dest_root = dest_dir.resolve()
    dest_root.mkdir(parents=True, exist_ok=True)
    with tarfile.open(tar_path, "r:*") as tf:
        for member in tf.getmembers():
            parts = safe_rel_parts(member.name)
            if not parts:
                continue
            target = dest_root.joinpath(*parts)
            # Ensure resolved target stays inside dest_root.
            target_parent = target.parent.resolve()
            if target_parent != dest_root and dest_root not in target_parent.parents:
                raise RuntimeError(f"Archive member escapes destination root: {member.name}")
            if member.issym() or member.islnk():
                link_target = member.linkname
                if not link_target or link_target.startswith("/") or ".." in link_target.replace("\\", "/").split("/"):
                    raise RuntimeError(f"Unsafe link target in archive: {member.name} -> {link_target}")
                resolved_link = (target.parent / link_target).resolve()
                if resolved_link != dest_root and dest_root not in resolved_link.parents:
                    raise RuntimeError(f"Link target escapes destination root: {member.name} -> {link_target}")
            elif member.isdev() or member.ischr() or member.isfifo():
                raise RuntimeError(f"Unsupported special file in archive: {member.name}")

            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
                mode = stat.S_IMODE(member.mode)
                if mode:
                    target.chmod(mode | 0o700)
            elif member.issym():
                target.parent.mkdir(parents=True, exist_ok=True)
                if target.exists() or target.is_symlink():
                    target.unlink()
                os.symlink(member.linkname, target)
            elif member.islnk():
                target.parent.mkdir(parents=True, exist_ok=True)
                src_parts = safe_rel_parts(member.linkname)
                if not src_parts:
                    raise RuntimeError(f"Empty hardlink target: {member.name}")
                src_path = dest_root.joinpath(*src_parts)
                if target.exists() or target.is_symlink():
                    target.unlink()
                os.link(src_path, target)
            elif member.isfile():
                target.parent.mkdir(parents=True, exist_ok=True)
                src = tf.extractfile(member)
                if src is None:
                    raise RuntimeError(f"Could not read archive entry: {member.name}")
                with src, target.open("wb") as out:
                    shutil.copyfileobj(src, out, length=1024 * 1024)
                mode = stat.S_IMODE(member.mode)
                target.chmod(mode or 0o644)


def safe_extract_zip(zip_path: pathlib.Path, dest_dir: pathlib.Path) -> None:
    dest_root = dest_dir.resolve()
    dest_root.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, "r") as zf:
        for info in zf.infolist():
            parts = safe_rel_parts(info.filename)
            if not parts:
                continue
            target = dest_root.joinpath(*parts)
            target_parent = target.parent.resolve()
            if target_parent != dest_root and dest_root not in target_parent.parents:
                raise RuntimeError(f"Zip entry escapes destination root: {info.filename}")
            if stat.S_ISLNK(info.external_attr >> 16):
                raise RuntimeError(f"Unsafe symlink entry rejected in zip: {info.filename}")
            if info.is_dir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                with zf.open(info, "r") as src, target.open("wb") as out:
                    shutil.copyfileobj(src, out, length=1024 * 1024)


def safe_extract_archive(archive_path: pathlib.Path, dest_dir: pathlib.Path) -> None:
    if archive_path.suffix.lower() == ".zip":
        safe_extract_zip(archive_path, dest_dir)
    else:
        safe_extract_tar(archive_path, dest_dir)


def resolve_mirrors(mirror: str) -> list[str]:
    trimmed = mirror.strip()
    if trimmed:
        return [trimmed]
    return list(DEFAULT_MAVEN_MIRRORS)


def retry_delay_seconds(exc: Exception, attempt: int) -> float:
    if isinstance(exc, urllib.error.HTTPError) and exc.headers:
        retry_after = exc.headers.get("Retry-After")
        if retry_after:
            try:
                return max(0.5, min(10.0, float(retry_after.strip())))
            except ValueError:
                pass
    return min(10.0, 1.5 * attempt)


def download_verified(spec: DriverSpec, dest_file: pathlib.Path, mirror: str, cache_dir: pathlib.Path | None) -> tuple[int, str]:
    mirrors = [""] if spec.direct_url else resolve_mirrors(mirror)
    if dest_file.is_file() and sha256_file(dest_file) == spec.sha256:
        return dest_file.stat().st_size, spec.download_url(mirrors[0])

    cache_file = (cache_dir / spec.key / spec.asset) if cache_dir else None
    if cache_file and cache_file.is_file() and sha256_file(cache_file) == spec.sha256:
        dest_file.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(cache_file, dest_file)
        return dest_file.stat().st_size, spec.download_url(mirrors[0])

    errors: list[str] = []
    dest_file.parent.mkdir(parents=True, exist_ok=True)

    for mirror_base in mirrors:
        url = spec.download_url(mirror_base)
        for attempt in range(1, RETRIES + 1):
            tmp_path = dest_file.with_suffix(dest_file.suffix + ".part")
            if tmp_path.exists():
                tmp_path.unlink()
            try:
                req = urllib.request.Request(url, headers={"User-Agent": "Quesail-Driver-Bundler/1.0"})
                with urllib.request.urlopen(req, timeout=60) as resp:
                    content_len = resp.headers.get("Content-Length")
                    if content_len and int(content_len) > spec.max_bytes:
                        raise RuntimeError(
                            f"{spec.asset}: server reports {content_len} bytes, exceeding limit {spec.max_bytes}"
                        )
                    h = hashlib.sha256()
                    total = 0
                    with tmp_path.open("wb") as out:
                        while True:
                            chunk = resp.read(256 * 1024)
                            if not chunk:
                                break
                            total += len(chunk)
                            if total > spec.max_bytes:
                                raise RuntimeError(
                                    f"{spec.asset}: downloaded stream exceeded limit {spec.max_bytes} bytes"
                                )
                            out.write(chunk)
                            h.update(chunk)
                digest = h.hexdigest()
                if digest != spec.sha256:
                    raise RuntimeError(
                        f"SHA-256 mismatch for {spec.asset} from {url}: got {digest}, expected {spec.sha256}"
                    )
                tmp_path.replace(dest_file)
                if cache_file:
                    cache_file.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(dest_file, cache_file)
                return total, url
            except (urllib.error.URLError, TimeoutError, OSError, RuntimeError) as exc:
                errors.append(f"{url} (attempt {attempt}): {exc}")
                if tmp_path.exists():
                    tmp_path.unlink()
                if isinstance(exc, urllib.error.HTTPError):
                    if exc.code == 404:
                        break
                    if exc.code in (403, 429) and attempt >= 2:
                        break
                if attempt < RETRIES:
                    time.sleep(retry_delay_seconds(exc, attempt))

    raise RuntimeError(
        f"Failed to download verified {spec.key} ({spec.asset}) across {len(mirrors)} mirror(s): {'; '.join(errors)}"
    )


def render_offline_readme(tier: str, drivers: list[dict[str, object]]) -> str:
    lines = [
        "Quesail Offline Driver Pack / Quesail 离线驱动扩展包",
        "==================================================",
        "",
        f"Tier / 包含范围: {tier} ({len(drivers)} JDBC drivers)",
        "",
        "Quick Install / 一键安装（推荐）:",
        "  python3 scripts/bundle-offline-drivers.py install --from <this-archive-or-directory>",
        "",
        "Manual Install / 手动离线安装:",
        "  Copy the contents of components/ into Quesail's components directory or beside the Portable app:",
        "  - macOS (user components): ~/Library/Application Support/Quesail/Quesail/components/<driver>/<jar>",
        "  - Windows (user components): %LOCALAPPDATA%\\Quesail\\Quesail\\components\\<driver>\\<jar>",
        "  - Windows (Portable adjacent): <QuesailDir>\\components\\<driver>\\<jar>",
        "  - Linux (user components): ~/.local/share/Quesail/Quesail/components/<driver>/<jar>",
        "  - Linux (Portable): <QuesailDir>/lib/quesail/components/<driver>/<jar>",
        "",
        "Included Drivers / 包含的驱动清单:",
    ]
    for drv in drivers:
        lines.append(
            f"  - {drv['key']:10s} | {drv['tier']:11s} | {drv['license']:24s} | {drv['asset']}"
        )
    lines.extend([
        "",
        "Need Oracle / IBM DB2 / Dameng / Kingbase / GaussDB / IRIS in air-gapped intranets?",
        "Run on a networked machine: python3 scripts/bundle-offline-drivers.py fetch --include-proprietary --out-archive Quesail-Drivers-All-Offline.tar.gz",
    ])
    return "\n".join(lines) + "\n"


def write_deterministic_targz(source_dir: pathlib.Path, out_archive: pathlib.Path, files_rel: list[pathlib.Path]) -> str:
    out_archive.parent.mkdir(parents=True, exist_ok=True)
    tmp_archive = out_archive.with_suffix(out_archive.suffix + ".tmp")
    with tmp_archive.open("wb") as raw:
        with gzip.GzipFile(fileobj=raw, mode="wb", compresslevel=6, mtime=0) as gz:
            with tarfile.open(fileobj=gz, mode="w") as tf:
                added_dirs: set[str] = set()
                for rel in sorted(files_rel, key=lambda p: p.as_posix()):
                    arc_parts = rel.parts
                    for i in range(1, len(arc_parts)):
                        d_rel = pathlib.Path(*arc_parts[:i]).as_posix()
                        if d_rel not in added_dirs:
                            d_info = tarfile.TarInfo(d_rel)
                            d_info.type = tarfile.DIRTYPE
                            d_info.mode = 0o755
                            d_info.mtime = 0
                            d_info.uid = 0
                            d_info.gid = 0
                            tf.addfile(d_info)
                            added_dirs.add(d_rel)
                    full = source_dir / rel
                    ti = tf.gettarinfo(str(full), arcname=rel.as_posix())
                    ti.uid = 0
                    ti.gid = 0
                    ti.uname = ""
                    ti.gname = ""
                    ti.mtime = 0
                    ti.mode = 0o644
                    with full.open("rb") as f:
                        tf.addfile(ti, fileobj=f)
    tmp_archive.replace(out_archive)
    return sha256_file(out_archive)


def default_target_dir() -> pathlib.Path:
    home = pathlib.Path.home()
    if sys.platform == "darwin":
        return home / "Library" / "Application Support" / "Quesail" / "Quesail" / "components"
    if os.name == "nt":
        local = os.environ.get("LOCALAPPDATA")
        base = pathlib.Path(local) if local else (home / "AppData" / "Local")
        return base / "Quesail" / "Quesail" / "components"
    xdg = os.environ.get("XDG_DATA_HOME")
    base = pathlib.Path(xdg) if xdg else (home / ".local" / "share")
    return base / "Quesail" / "Quesail" / "components"


def cmd_list(args: argparse.Namespace) -> int:
    specs = parse_driver_catalog()
    selected = select_drivers(specs, tier=args.tier, only=args.only)
    if args.verify_catalog:
        oss_count = sum(1 for s in specs if s.tier == "oss")
        prop_count = sum(1 for s in specs if s.tier == "proprietary")
        if args.json:
            print(json.dumps({"verified": True, "total": len(specs), "oss": oss_count, "proprietary": prop_count}, indent=2))
        else:
            print(f"Verified driver catalog: {len(specs)} JDBC drivers ({oss_count} oss, {prop_count} proprietary)")
        if not args.show_table and args.verify_catalog:
            return 0

    if args.json:
        display_mirror = resolve_mirrors(args.mirror)[0]
        payload = [
            {
                "key": s.key,
                "enum": s.enum_name,
                "tier": s.tier,
                "license": s.license_name,
                "asset": s.asset,
                "url": s.download_url(display_mirror),
                "sha256": s.sha256,
                "maxBytes": s.max_bytes,
            }
            for s in selected
        ]
        print(json.dumps(payload, indent=2, ensure_ascii=False))
        return 0

    print(f"{'Key':10s} | {'Tier':11s} | {'License':23s} | {'Asset'}")
    print("-" * 80)
    for s in selected:
        print(f"{s.key:10s} | {s.tier:11s} | {s.license_name:23s} | {s.asset}")
    return 0


def resolve_tier(args: argparse.Namespace) -> str:
    if getattr(args, "include_proprietary", False):
        return "all"
    return args.tier


def fetch_to_dir(
    specs: list[DriverSpec],
    out_dir: pathlib.Path,
    mirror: str,
    cache_dir: pathlib.Path | None,
    tier: str,
) -> tuple[pathlib.Path, list[pathlib.Path]]:
    comp_dir = out_dir / "components"
    comp_dir.mkdir(parents=True, exist_ok=True)
    rel_files: list[pathlib.Path] = []
    manifest_drivers: list[dict[str, object]] = []
    mirrors = resolve_mirrors(mirror)

    for spec in specs:
        dest = comp_dir / spec.key / spec.asset
        size, used_url = download_verified(spec, dest, mirror=mirror, cache_dir=cache_dir)
        rel_files.append(pathlib.Path("components") / spec.key / spec.asset)
        manifest_drivers.append({
            "key": spec.key,
            "tier": spec.tier,
            "license": spec.license_name,
            "asset": spec.asset,
            "url": used_url,
            "sha256": spec.sha256,
            "byteSize": size,
        })
        print(f"Verified [{spec.tier}] {spec.key}: {spec.asset} ({size} bytes)")

    manifest_path = out_dir / "manifest.json"
    manifest_path.write_text(
        json.dumps(
            {
                "tier": tier,
                "generatedAtIso": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
                "mirror": mirrors[0],
                "mirrors": mirrors,
                "drivers": manifest_drivers,
            },
            indent=2,
            ensure_ascii=False,
        )
        + "\n",
        encoding="utf-8",
    )
    readme_path = out_dir / "README.txt"
    readme_path.write_text(render_offline_readme(tier, manifest_drivers), encoding="utf-8")
    rel_files.extend([pathlib.Path("manifest.json"), pathlib.Path("README.txt")])
    return comp_dir, rel_files


def cmd_fetch(args: argparse.Namespace) -> int:
    specs = parse_driver_catalog()
    tier = resolve_tier(args)
    selected = select_drivers(specs, tier=tier, only=args.only)

    out_dir = pathlib.Path(args.out_dir).resolve() if args.out_dir else None
    cache_dir = pathlib.Path(args.cache_dir).resolve() if args.cache_dir else None
    if out_dir is None and not args.out_archive:
        out_dir = pathlib.Path("dist/offline-drivers").resolve()

    with tempfile.TemporaryDirectory(prefix="quesail-drivers-") as tmp:
        stage = out_dir if out_dir is not None else pathlib.Path(tmp)
        stage.mkdir(parents=True, exist_ok=True)
        _, rel_files = fetch_to_dir(selected, stage, mirror=args.mirror, cache_dir=cache_dir, tier=tier)
        if args.out_archive:
            archive_path = pathlib.Path(args.out_archive).resolve()
            digest = write_deterministic_targz(stage, archive_path, rel_files)
            archive_path.with_suffix(archive_path.suffix + ".sha256").write_text(
                f"{digest}  {archive_path.name}\n", encoding="ascii"
            )
            print(f"Created offline driver archive: {archive_path} (sha256={digest})")
    return 0


def find_components_root(extracted_dir: pathlib.Path) -> pathlib.Path:
    if (extracted_dir / "components").is_dir():
        return extracted_dir / "components"
    # Accept either <dir>/components/<key>/<jar> or directly <dir>/<key>/<jar>.
    return extracted_dir


def cmd_install(args: argparse.Namespace) -> int:
    specs = parse_driver_catalog()
    by_key = {s.key: s for s in specs}
    target_dir = pathlib.Path(args.target_dir).resolve() if args.target_dir else default_target_dir()
    target_dir.mkdir(parents=True, exist_ok=True)

    if not args.from_path:
        tier = resolve_tier(args)
        selected = select_drivers(specs, tier=tier, only=args.only)
        with tempfile.TemporaryDirectory(prefix="quesail-install-") as tmp:
            comp_dir, _ = fetch_to_dir(
                selected,
                pathlib.Path(tmp),
                mirror=args.mirror,
                cache_dir=pathlib.Path(args.cache_dir).resolve() if args.cache_dir else None,
                tier=tier,
            )
            for s in selected:
                src = comp_dir / s.key / s.asset
                dst = target_dir / s.key / s.asset
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src, dst)
        print(f"Installed {len(selected)} driver(s) into {target_dir}")
        return 0

    src_path = pathlib.Path(args.from_path).resolve()
    if not src_path.exists():
        raise RuntimeError(f"Source path does not exist: {src_path}")

    only_keys = {item.strip().lower() for item in args.only.split(",") if item.strip()} if args.only else None

    with tempfile.TemporaryDirectory(prefix="quesail-offline-install-") as tmp:
        if src_path.is_dir():
            source_root = find_components_root(src_path)
        elif src_path.name.endswith(".zip"):
            ext = pathlib.Path(tmp) / "ext"
            safe_extract_zip(src_path, ext)
            source_root = find_components_root(ext)
        elif src_path.name.endswith((".tar.gz", ".tgz", ".tar")):
            ext = pathlib.Path(tmp) / "ext"
            safe_extract_tar(src_path, ext)
            source_root = find_components_root(ext)
        else:
            raise RuntimeError(f"Unsupported source format: {src_path}")

        installed = 0
        for key, spec in by_key.items():
            if only_keys is not None and key not in only_keys:
                continue
            cand = source_root / key / spec.asset
            if not cand.is_file():
                continue
            digest = sha256_file(cand)
            if digest != spec.sha256:
                raise RuntimeError(
                    f"Refusing to install tampered or corrupted {key}/{spec.asset}: "
                    f"got {digest}, expected {spec.sha256}"
                )
            dst = target_dir / key / spec.asset
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(cand, dst)
            installed += 1
            print(f"Installed verified {key}: {dst}")

        if installed == 0:
            raise RuntimeError(f"No matching verified driver JARs found in {src_path}")

    print(f"Installed {installed} verified driver(s) into {target_dir}")
    return 0


def collect_driver_files(drivers_dir: pathlib.Path, specs: list[DriverSpec]) -> list[tuple[DriverSpec, pathlib.Path]]:
    root = find_components_root(drivers_dir.resolve())
    found: list[tuple[DriverSpec, pathlib.Path]] = []
    for spec in specs:
        jar_path = root / spec.key / spec.asset
        if not jar_path.is_file():
            continue
        digest = sha256_file(jar_path)
        if digest != spec.sha256:
            raise RuntimeError(
                f"SHA-256 mismatch in {jar_path}: got {digest}, expected {spec.sha256}"
            )
        found.append((spec, jar_path))
    if not found:
        raise RuntimeError(f"No verified driver JARs found under {root}")
    return found


def assemble_windows(
    portable_zip: pathlib.Path,
    output_zip: pathlib.Path,
    found_drivers: list[tuple[DriverSpec, pathlib.Path]],
    jre_tar: pathlib.Path | None,
    redis_tar: pathlib.Path | None,
) -> None:
    output_zip.parent.mkdir(parents=True, exist_ok=True)
    tmp_out = output_zip.with_suffix(output_zip.suffix + ".tmp")

    with tempfile.TemporaryDirectory(prefix="quesail-win-full-") as tmp:
        tmp_path = pathlib.Path(tmp)
        jre_dir: pathlib.Path | None = None
        redis_dir: pathlib.Path | None = None
        if jre_tar and jre_tar.is_file():
            jre_dir = tmp_path / "jre"
            safe_extract_archive(jre_tar, jre_dir)
        if redis_tar and redis_tar.is_file():
            redis_dir = tmp_path / "redis"
            safe_extract_archive(redis_tar, redis_dir)

        with zipfile.ZipFile(portable_zip, "r") as zin:
            prefix = ""
            for name in zin.namelist():
                norm = name.replace("\\", "/")
                if norm.lower().endswith("/quesail.exe") or norm.lower() == "quesail.exe":
                    prefix = norm.rsplit("/", 1)[0] + "/" if "/" in norm else ""
                    break

            injected_paths: set[str] = set()
            entries_to_add: list[tuple[pathlib.Path, str]] = []
            for spec, jar_path in found_drivers:
                arc = f"{prefix}components/{spec.key}/{spec.asset}"
                injected_paths.add(arc)
                entries_to_add.append((jar_path, arc))

            if jre_dir:
                for path in sorted(jre_dir.rglob("*")):
                    if path.is_file():
                        arc = f"{prefix}jdbc/runtime/{path.relative_to(jre_dir).as_posix()}"
                        injected_paths.add(arc)
                        entries_to_add.append((path, arc))

            if redis_dir:
                for path in sorted(redis_dir.rglob("*")):
                    if path.is_file():
                        arc = f"{prefix}driver-runtime/redis/{path.relative_to(redis_dir).as_posix()}"
                        injected_paths.add(arc)
                        entries_to_add.append((path, arc))

            with zipfile.ZipFile(tmp_out, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zout:
                for info in zin.infolist():
                    norm = info.filename.replace("\\", "/")
                    if norm in injected_paths:
                        continue
                    data = zin.read(info.filename)
                    zout.writestr(info, data)
                for src_file, arc in entries_to_add:
                    zout.write(src_file, arcname=arc)

    tmp_out.replace(output_zip)


def assemble_linux(
    portable_tar: pathlib.Path,
    output_tar: pathlib.Path,
    found_drivers: list[tuple[DriverSpec, pathlib.Path]],
    jre_tar: pathlib.Path | None,
    redis_tar: pathlib.Path | None,
) -> None:
    output_tar.parent.mkdir(parents=True, exist_ok=True)
    tmp_out = output_tar.with_suffix(output_tar.suffix + ".tmp")

    with tempfile.TemporaryDirectory(prefix="quesail-linux-full-") as tmp:
        work = pathlib.Path(tmp) / "pkg"
        safe_extract_tar(portable_tar, work)

        top_dirs = [p for p in work.iterdir() if p.is_dir()]
        app_root = work / "Quesail" if (work / "Quesail").is_dir() else (top_dirs[0] if len(top_dirs) == 1 else work)

        comp_root = app_root / "lib" / "quesail" / "components"
        for spec, jar_path in found_drivers:
            dst = comp_root / spec.key / spec.asset
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(jar_path, dst)

        if jre_tar and jre_tar.is_file():
            jre_dst = app_root / "lib" / "quesail" / "jdbc" / "runtime"
            safe_extract_archive(jre_tar, jre_dst)

        if redis_tar and redis_tar.is_file():
            redis_dst = app_root / "bin" / "driver-runtime" / "redis"
            safe_extract_archive(redis_tar, redis_dst)

        with tmp_out.open("wb") as raw:
            with gzip.GzipFile(fileobj=raw, mode="wb", compresslevel=6, mtime=0) as gz:
                with tarfile.open(fileobj=gz, mode="w") as tf:
                    for item in sorted(work.rglob("*"), key=lambda p: p.as_posix()):
                        rel = item.relative_to(work).as_posix()
                        tf.add(item, arcname=rel, recursive=False)

    tmp_out.replace(output_tar)


def assemble_macos(
    portable_zip: pathlib.Path,
    output_zip: pathlib.Path,
    found_drivers: list[tuple[DriverSpec, pathlib.Path]],
    jre_tar: pathlib.Path | None,
    redis_tar: pathlib.Path | None,
    allow_unsigned: bool,
) -> None:
    if not allow_unsigned:
        raise RuntimeError(
            "Refusing to mutate a signed macOS .app bundle without --allow-unsigned-macos: "
            "modifying Quesail.app invalidates its Gatekeeper/codesign signature. "
            "macOS users should install Drivers-Offline-OSS.tar.gz into "
            "~/Library/Application Support/Quesail/Quesail/components via 'bundle-offline-drivers.py install'."
        )
    output_zip.parent.mkdir(parents=True, exist_ok=True)
    tmp_out = output_zip.with_suffix(output_zip.suffix + ".tmp")
    with tempfile.TemporaryDirectory(prefix="quesail-macos-full-") as tmp:
        tmp_path = pathlib.Path(tmp)
        jre_dir = tmp_path / "jre" if jre_tar and jre_tar.is_file() else None
        redis_dir = tmp_path / "redis" if redis_tar and redis_tar.is_file() else None
        if jre_dir and jre_tar:
            safe_extract_archive(jre_tar, jre_dir)
        if redis_dir and redis_tar:
            safe_extract_archive(redis_tar, redis_dir)

        with zipfile.ZipFile(portable_zip, "r") as zin:
            prefix = "Quesail.app/"
            for name in zin.namelist():
                norm = name.replace("\\", "/")
                if ".app/Contents/" in norm:
                    prefix = norm.split(".app/Contents/", 1)[0] + ".app/"
                    break
            entries: list[tuple[pathlib.Path, str]] = []
            injected: set[str] = set()
            for spec, jar_path in found_drivers:
                arc = f"{prefix}Contents/Resources/components/{spec.key}/{spec.asset}"
                injected.add(arc)
                entries.append((jar_path, arc))
            if jre_dir:
                for p in sorted(jre_dir.rglob("*")):
                    if p.is_file():
                        arc = f"{prefix}Contents/Resources/jdbc/runtime/{p.relative_to(jre_dir).as_posix()}"
                        injected.add(arc)
                        entries.append((p, arc))
            if redis_dir:
                for p in sorted(redis_dir.rglob("*")):
                    if p.is_file():
                        arc = f"{prefix}Contents/MacOS/driver-runtime/redis/{p.relative_to(redis_dir).as_posix()}"
                        injected.add(arc)
                        entries.append((p, arc))

            with zipfile.ZipFile(tmp_out, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zout:
                for info in zin.infolist():
                    if info.filename.replace("\\", "/") in injected:
                        continue
                    zout.writestr(info, zin.read(info.filename))
                for src_file, arc in entries:
                    zout.write(src_file, arcname=arc)
    tmp_out.replace(output_zip)


def cmd_assemble_full(args: argparse.Namespace) -> int:
    specs = parse_driver_catalog()
    tier = resolve_tier(args)
    allowed_specs = select_drivers(specs, tier=tier, only=args.only)
    found_drivers = collect_driver_files(pathlib.Path(args.drivers_dir), allowed_specs)

    portable_in = pathlib.Path(args.portable).resolve()
    output = pathlib.Path(args.output).resolve()
    jre_tar = pathlib.Path(args.jre_tar).resolve() if args.jre_tar else None
    redis_tar = pathlib.Path(args.redis_tar).resolve() if args.redis_tar else None

    if not portable_in.is_file():
        raise RuntimeError(f"Input portable archive does not exist: {portable_in}")

    if args.platform == "windows":
        assemble_windows(portable_in, output, found_drivers, jre_tar, redis_tar)
    elif args.platform == "linux":
        assemble_linux(portable_tar=portable_in, output_tar=output, found_drivers=found_drivers, jre_tar=jre_tar, redis_tar=redis_tar)
    elif args.platform == "macos":
        assemble_macos(
            portable_in,
            output,
            found_drivers,
            jre_tar,
            redis_tar,
            allow_unsigned=args.allow_unsigned_macos,
        )
    else:
        raise RuntimeError(f"Unsupported platform: {args.platform}")

    digest = sha256_file(output)
    output.with_suffix(output.suffix + ".sha256").write_text(
        f"{digest}  {output.name}\n", encoding="ascii"
    )
    print(f"Assembled {args.platform} Full ({tier}) portable with {len(found_drivers)} drivers: {output}")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Inspect, fetch, verify, install, and bundle Quesail offline JDBC/runtime drivers."
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_list = sub.add_parser("list", help="List and verify drivers declared in src/core/driver_packages.cpp")
    p_list.add_argument("--tier", choices=("oss", "proprietary", "all"), default="all")
    p_list.add_argument("--only", default="", help="Comma-separated driver keys")
    p_list.add_argument("--mirror", default="", help="Custom Maven base URL (default: auto-fallback across official Central mirrors)")
    p_list.add_argument("--verify-catalog", action="store_true", help="Assert 100%% coverage & valid hashes")
    p_list.add_argument("--show-table", action="store_true", help="Also print driver table with --verify-catalog")
    p_list.add_argument("--json", action="store_true", help="Emit JSON output")
    p_list.set_defaults(func=cmd_list)

    p_fetch = sub.add_parser("fetch", help="Download and SHA-256-verify drivers into components/ or a .tar.gz")
    p_fetch.add_argument("--tier", choices=("oss", "all"), default="oss")
    p_fetch.add_argument(
        "--include-proprietary",
        action="store_true",
        help="Also fetch vendor-licensed proprietary drivers (Oracle, DB2, Dameng, Kingbase, GaussDB, IRIS)",
    )
    p_fetch.add_argument("--only", default="", help="Comma-separated driver keys")
    p_fetch.add_argument("--mirror", default="", help="Custom Maven base URL (default: auto-fallback across official Central mirrors)")
    p_fetch.add_argument("--cache-dir", default="", help="Optional download cache directory")
    p_fetch.add_argument("--out-dir", default="", help="Target output directory (writes components/, manifest.json, README.txt)")
    p_fetch.add_argument("--out-archive", default="", help="Optional output .tar.gz path")
    p_fetch.set_defaults(func=cmd_fetch)

    p_install = sub.add_parser("install", help="Install verified drivers from an offline pack or online Maven")
    p_install.add_argument("--from", dest="from_path", default="", help="Offline archive (.tar.gz/.zip) or extracted components directory")
    p_install.add_argument("--tier", choices=("oss", "all"), default="oss")
    p_install.add_argument("--include-proprietary", action="store_true", help="Include proprietary drivers when fetching online")
    p_install.add_argument("--only", default="", help="Comma-separated driver keys")
    p_install.add_argument("--mirror", default="", help="Custom Maven base URL (default: auto-fallback across official Central mirrors)")
    p_install.add_argument("--cache-dir", default="", help="Optional download cache directory")
    p_install.add_argument("--target-dir", default="", help="Override Quesail components directory")
    p_install.set_defaults(func=cmd_install)

    p_asm = sub.add_parser("assemble-full", help="Inject verified drivers (and optional JRE/Redis) into a Portable bundle")
    p_asm.add_argument("--platform", required=True, choices=("windows", "linux", "macos"))
    p_asm.add_argument("--portable", required=True, help="Input Portable .zip or .tar.gz path")
    p_asm.add_argument("--drivers-dir", required=True, help="Directory containing components/<key>/<jar>")
    p_asm.add_argument("--tier", choices=("oss", "all"), default="oss")
    p_asm.add_argument("--include-proprietary", action="store_true", help="Allow proprietary drivers in custom local bundle")
    p_asm.add_argument("--only", default="", help="Comma-separated driver keys")
    p_asm.add_argument("--jre-tar", default="", help="Optional JRE .tar.gz or .zip component archive")
    p_asm.add_argument("--redis-tar", default="", help="Optional Redis driver .tar.gz component archive")
    p_asm.add_argument("--output", required=True, help="Output Full Portable archive path")
    p_asm.add_argument("--allow-unsigned-macos", action="store_true", help="Allow mutating Quesail.app (breaks codesign unless re-signed)")
    p_asm.set_defaults(func=cmd_assemble_full)

    return parser


def main() -> int:
    parser = build_parser()
    args = parser.parse_args()
    try:
        return args.func(args)
    except RuntimeError as exc:
        sys.stderr.write(f"error: {exc}\n")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
