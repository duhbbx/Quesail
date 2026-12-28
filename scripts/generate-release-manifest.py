#!/usr/bin/env python3
"""Generate per-file .sha256, SHA256SUMS.txt, and quesail-release-manifest.json for release assets."""

from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import pathlib
import re
import sys

ARTIFACT_SUFFIXES = (
    ".pkg.tar.zst",
    ".tar.gz",
    ".zip",
    ".pkg",
    ".exe",
    ".deb",
    ".rpm",
    ".hap",
)


def detect_metadata(filename: str) -> tuple[str, str, str]:
    low = filename.lower()
    fmt = "bin"
    for suffix in ARTIFACT_SUFFIXES:
        if low.endswith(suffix):
            fmt = suffix.lstrip(".")
            break

    if "drivers-offline" in low:
        return "all", "noarch", fmt

    if "macos" in low or ".pkg" == f".{fmt}" and "pkg.tar.zst" not in low:
        platform = "macos"
    elif "-win" in low or low.endswith(".exe"):
        platform = "windows"
    elif "harmonyos" in low or low.endswith(".hap"):
        platform = "harmonyos"
    else:
        platform = "linux"

    if "universal" in low:
        arch = "universal"
    elif "arm64" in low or "aarch64" in low or "-arm-" in low:
        arch = "arm64"
    elif "x86_64" in low or "amd64" in low or "-x64-" in low:
        arch = "x64"
    else:
        arch = "x64"

    return platform, arch, fmt


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def is_artifact(path: pathlib.Path) -> bool:
    if not path.is_file():
        return False
    low = path.name.lower()
    if low.endswith(".sha256") or low.endswith(".json") or low.endswith(".txt") or low.endswith(".xml"):
        return False
    return any(low.endswith(s) for s in ARTIFACT_SUFFIXES)


def format_size(num_bytes: int) -> str:
    value = float(num_bytes)
    for unit in ("B", "KB", "MB", "GB"):
        if value < 1024.0 or unit == "GB":
            return f"{int(value)} B" if unit == "B" else f"{value:.1f} {unit}"
        value /= 1024.0
    return f"{num_bytes} B"


def _find_matching(files: dict[str, int], pattern: str) -> tuple[str, int] | None:
    rx = re.compile(pattern)
    for name in sorted(files):
        if rx.fullmatch(name):
            return name, files[name]
    return None


def _asset_link(repo: str, tag: str, label: str, match: tuple[str, int] | None) -> str:
    if not match:
        return "—"
    name, size = match
    url = f"https://github.com/{repo}/releases/download/{tag}/{name}"
    return f"[{label}]({url}) (`{format_size(size)}`)"


def build_download_matrix_markdown(
    version: str,
    repo: str,
    tag: str,
    files: dict[str, int],
    asset_version: str | None = None,
) -> str:
    base_ver = asset_version or version.split("-", 1)[0]
    if base_ver == version:
        ver = re.escape(version)
    else:
        ver = f"(?:{re.escape(version)}|{re.escape(base_ver)})"

    def link(label: str, pattern_tmpl: str) -> str:
        pat = pattern_tmpl.replace("{VER}", ver)
        return _asset_link(repo, tag, label, _find_matching(files, pat))

    def row(name: str, left: str, right: str, notes: str) -> str:
        return f"| {name} | {left} | {right} | {notes} |"

    windows_rows = [
        ("**Windows 11 (x64)**", "Setup.exe", r"Quesail-{VER}-Win11-x64-Setup\.exe", "Portable.zip", r"Quesail-{VER}-Win11-x64-Portable\.zip", "Modern Qt 6.8 MSVC edition"),
        ("**Windows 10 (x64)**", "Setup.exe", r"Quesail-{VER}-Win10-x64-Setup\.exe", "Portable.zip", r"Quesail-{VER}-Win10-x64-Portable\.zip", "Modern Qt 6.8 MSVC edition"),
        ("**Windows 8 / 8.1 (x64)**", "Setup.exe", r"Quesail-{VER}-Win8-x64-Setup\.exe", "Portable.zip", r"Quesail-{VER}-Win8-x64-Portable\.zip", "Legacy Qt 5.15 MinGW (no UCRT needed; built-in SQLite + JDBC bridge with on-demand JRE 17)"),
        ("**Windows 7 SP1 (x64)**", "Setup.exe", r"Quesail-{VER}-Win7-x64-Setup\.exe", "Portable.zip", r"Quesail-{VER}-Win7-x64-Portable\.zip", "Legacy Qt 5.15 MinGW (no UCRT needed for app; built-in SQLite + JDBC bridge with on-demand JRE 17; Java 17 needs KB2999226 on bare Win7)"),
    ]
    macos_rows = [
        ("**Apple Silicon (M1–M4, arm64)** *(Recommended)*", "Setup.pkg", r"Quesail-{VER}-macOS-Arm-Setup\.pkg", "Portable.zip", r"Quesail-{VER}-macOS-Arm-Portable\.zip", "Native arm64 build"),
        ("**Intel (x86_64)**", "Setup.pkg", r"Quesail-{VER}-macOS-Intel-Setup\.pkg", "Portable.zip", r"Quesail-{VER}-macOS-Intel-Portable\.zip", "Native Intel Mac build"),
        ("**Universal (arm64 + x86_64)**", "Setup.pkg", r"Quesail-{VER}-macOS-Universal-Setup\.pkg", "Portable.zip", r"Quesail-{VER}-macOS-Universal-Portable\.zip", "Single fat binary for any Mac"),
    ]
    linux_rows = [
        ("**Universal Linux** *(Recommended, glibc >= 2.34)*", None, None, "Linux-x86_64-Portable.tar.gz", r"Quesail-{VER}-Linux-x86_64-Portable\.tar\.gz", "Built on Rocky 9 (`glibc 2.34`); works across Ubuntu 22.04+/24.04, Debian 12/13, RHEL/Rocky/Alma 9+, Fedora, Arch, openSUSE, Mint, etc."),
        ("**Ubuntu 24.04 LTS**", ".deb", r"Quesail-{VER}-Ubuntu-24\.04-amd64\.deb", "Portable.tar.gz", r"Quesail-{VER}-ubuntu-[^/]*-x86_64-Portable\.tar\.gz", "Native `.deb` (`sudo apt install ./Quesail-*.deb`)"),
        ("**Debian 12 (Bookworm)**", ".deb", r"Quesail-{VER}-Debian-12-amd64\.deb", "Portable.tar.gz", r"Quesail-{VER}-debian-12-[^/]*-x86_64-Portable\.tar\.gz", "Native `.deb`"),
        ("**Debian 13 (Trixie)**", ".deb", r"Quesail-{VER}-Debian-13-amd64\.deb", "Portable.tar.gz", r"Quesail-{VER}-debian-13-[^/]*-x86_64-Portable\.tar\.gz", "Native `.deb`"),
        ("**RHEL / Rocky / AlmaLinux 9**", ".rpm", r"Quesail-{VER}-RockyLinux-9[^/]*-x86_64\.rpm", "Portable.tar.gz", r"Quesail-{VER}-rocky9-[^/]*-x86_64-Portable\.tar\.gz", "Low-glibc EL9 baseline (`sudo dnf install ./Quesail-*.rpm`)"),
        ("**Kylin V10 SP1 / Ubuntu 20.04 / Debian 11** *(glibc >= 2.31)*", ".deb", r"Quesail-{VER}-Linux-glibc231-amd64\.deb", "Portable.tar.gz", r"Quesail-{VER}-Linux-glibc231-x86_64-Portable\.tar\.gz", "Self-contained Qt 5.15 (`glibc >= 2.31`); identical `Kylin-V10-SP1-amd64.deb` & `Kylin-V10-SP1-x86_64-Portable.tar.gz` assets also attached"),
        ("**Fedora**", ".rpm", r"Quesail-{VER}-Fedora-[^/]*-x86_64\.rpm", "Portable.tar.gz", r"Quesail-{VER}-fedora-[^/]*-x86_64-Portable\.tar\.gz", "Native `.rpm` (`sudo dnf install ./Quesail-*.rpm`)"),
        ("**Arch Linux / Manjaro**", ".pkg.tar.zst", r"quesail-{VER}-[^/]*-x86_64\.pkg\.tar\.zst", "Portable.tar.gz", r"Quesail-{VER}-archlinux-[^/]*-x86_64-Portable\.tar\.gz", "Native pacman package (`sudo pacman -U ./quesail-*.pkg.tar.zst`)"),
    ]
    linux_arm64_rows = [
        ("**Universal Linux (ARM64)** *(Recommended, glibc >= 2.34)*", None, None, "Linux-aarch64-Portable.tar.gz", r"Quesail-{VER}-Linux-aarch64-Portable\.tar\.gz", "Built on Rocky 9 (`glibc 2.34`); works across Ubuntu ARM64, Debian ARM64, openKylin/Kylin ARM64, Rocky/Alma 9 ARM64, etc."),
        ("**Ubuntu 24.04 LTS (ARM64)**", ".deb", r"Quesail-{VER}-Ubuntu-24\.04-arm64\.deb", "Portable.tar.gz", r"Quesail-{VER}-ubuntu-[^/]*-aarch64-Portable\.tar\.gz", "Native `arm64` `.deb` (`sudo apt install ./Quesail-*.deb`)"),
        ("**Debian 12 (Bookworm ARM64)**", ".deb", r"Quesail-{VER}-Debian-12-arm64\.deb", "Portable.tar.gz", r"Quesail-{VER}-debian-12-[^/]*-aarch64-Portable\.tar\.gz", "Native `arm64` `.deb`"),
        ("**RHEL / Rocky / AlmaLinux 9 (ARM64)**", ".rpm", r"Quesail-{VER}-RockyLinux-9[^/]*-aarch64\.rpm", "Portable.tar.gz", r"Quesail-{VER}-rocky9-[^/]*-aarch64-Portable\.tar\.gz", "Native `aarch64` `.rpm` (`sudo dnf install ./Quesail-*.rpm`)"),
        ("**Kylin V10 SP1 / Ubuntu 20.04 / Debian 11 (ARM64)** *(glibc >= 2.31)*", ".deb", r"Quesail-{VER}-Linux-glibc231-arm64\.deb", "Portable.tar.gz", r"Quesail-{VER}-Linux-glibc231-aarch64-Portable\.tar\.gz", "Self-contained Qt 5.15 (`glibc >= 2.31`); identical `Kylin-V10-SP1-arm64.deb` & `Kylin-V10-SP1-aarch64-Portable.tar.gz` assets also attached"),
    ]

    lines = [
        "## Download Matrix",
        "",
        "### Windows (x64)",
        "| System | Installer (Recommended for daily use) | Portable (No install, extract & run `quesail.exe`) | Notes |",
        "|---|---|---|---|",
    ]
    for name, l_lbl, l_pat, r_lbl, r_pat, notes in windows_rows:
        lines.append(row(name, link(l_lbl, l_pat), link(r_lbl, r_pat), notes))

    lines.extend([
        "",
        "### macOS",
        "| Architecture | Installer (`.pkg`) | Portable (`.zip`, extract `Quesail.app`) | Notes |",
        "|---|---|---|---|",
    ])
    for name, l_lbl, l_pat, r_lbl, r_pat, notes in macos_rows:
        lines.append(row(name, link(l_lbl, l_pat), link(r_lbl, r_pat), notes))

    lines.extend([
        "",
        "### Linux (x86_64)",
        "| Distribution | Native Package | Portable (`.tar.gz`, unpack & run `./Quesail`) | Notes |",
        "|---|---|---|---|",
    ])
    for name, l_lbl, l_pat, r_lbl, r_pat, notes in linux_rows:
        left_cell = link(l_lbl, l_pat) if l_lbl and l_pat else "—"
        lines.append(row(name, left_cell, link(r_lbl, r_pat), notes))

    lines.extend([
        "",
        "### Linux (ARM64 / aarch64)",
        "| Distribution | Native Package | Portable (`.tar.gz`, unpack & run `./Quesail`) | Notes |",
        "|---|---|---|---|",
    ])
    for name, l_lbl, l_pat, r_lbl, r_pat, notes in linux_arm64_rows:
        left_cell = link(l_lbl, l_pat) if l_lbl and l_pat else "—"
        lines.append(row(name, left_cell, link(r_lbl, r_pat), notes))

    oss_drivers_link = link("Drivers-Offline-OSS.tar.gz", r"Quesail-{VER}-Drivers-Offline-OSS\.tar\.gz")
    win_full_link = link("Win11-x64-Full-OSS-Portable.zip", r"Quesail-{VER}-Win11-x64-Full-OSS-Portable\.zip")
    win7_full_link = link("Win7-x64-Full-OSS-Portable.zip", r"Quesail-{VER}-Win7-x64-Full-OSS-Portable\.zip")
    linux_full_link = link("Linux-x86_64-Full-OSS-Portable.tar.gz", r"Quesail-{VER}-Linux-x86_64-Full-OSS-Portable\.tar\.gz")
    linux_arm64_full_link = link("Linux-aarch64-Full-OSS-Portable.tar.gz", r"Quesail-{VER}-Linux-aarch64-Full-OSS-Portable\.tar\.gz")
    glibc231_x64_full_link = link("Linux-glibc231-x86_64-Full-OSS-Portable.tar.gz", r"Quesail-{VER}-Linux-glibc231-x86_64-Full-OSS-Portable\.tar\.gz")
    glibc231_arm64_full_link = link("Linux-glibc231-aarch64-Full-OSS-Portable.tar.gz", r"Quesail-{VER}-Linux-glibc231-aarch64-Full-OSS-Portable\.tar\.gz")
    jre_links = " · ".join([
        link("macOS arm64", r"Quesail-{VER}-JRE-macos-arm64\.tar\.gz"),
        link("macOS x86_64", r"Quesail-{VER}-JRE-macos-x86_64\.tar\.gz"),
        link("Windows x64", r"Quesail-{VER}-JRE-windows-x86_64\.tar\.gz"),
        link("Windows 7/8 x64 (JRE 17)", r"Quesail-{VER}-JRE-windows7-x86_64\.zip"),
        link("Linux x86_64", r"Quesail-{VER}-JRE-linux-x86_64\.tar\.gz"),
        link("Linux arm64", r"Quesail-{VER}-JRE-linux-arm64\.tar\.gz"),
    ])

    lines.extend([
        "",
        "### Offline Driver Packs & Full-OSS Editions",
        "| Package | Download | Contents & Notes |",
        "|---|---|---|",
        f"| **Cross-platform OSS Offline Driver Pack** *(macOS / Windows / Linux)* | {oss_drivers_link} | All 10 verified OSS JDBC drivers (`H2`, `openGauss`, `Trino`, `PrestoSQL`, `Access`, `Ignite 2`, `Hive`, `Neo4j`, `Spanner`, `SQL Server`). Extract or run `python3 scripts/bundle-offline-drivers.py install --from ...` |",
        f"| **Windows 10/11 (x64) Full-OSS Portable** | {win_full_link} | Turnkey extract & run with bundled JRE + Redis + all 10 OSS JDBC drivers |",
        f"| **Windows 7/8 (x64) Full-OSS Portable** | {win7_full_link} | Turnkey legacy Portable with bundled JRE 17 + Redis + all 10 OSS JDBC drivers |",
        f"| **Universal Linux (x86_64) Full-OSS Portable** | {linux_full_link} | Rocky 9 (`glibc >= 2.34`) turnkey Portable with bundled JRE + Redis + all 10 OSS JDBC drivers |",
        f"| **Universal Linux (aarch64) Full-OSS Portable** | {linux_arm64_full_link} | Rocky 9 ARM64 (`glibc >= 2.34`) turnkey Portable with bundled JRE + Redis + all 10 OSS JDBC drivers |",
        f"| **Kylin V10 SP1 / Linux glibc 2.31 (x86_64) Full-OSS Portable** | {glibc231_x64_full_link} | Debian 11 Qt 5.15 (`glibc >= 2.31`) turnkey Portable with bundled JRE + Redis + all OSS JDBC drivers (also attached as `Kylin-V10-SP1-x86_64-Full-OSS-Portable.tar.gz`) |",
        f"| **Kylin V10 SP1 / Linux glibc 2.31 (aarch64) Full-OSS Portable** | {glibc231_arm64_full_link} | Debian 11 ARM64 Qt 5.15 (`glibc >= 2.31`) turnkey Portable with bundled JRE + Redis + all OSS JDBC drivers (also attached as `Kylin-V10-SP1-aarch64-Full-OSS-Portable.tar.gz`) |",
        f"| **Standalone On-Demand JRE Runtimes** | {jre_links} | Optional Java runtime archives downloaded automatically by *Tools → Drivers & Runtime* for standard packages |",
        "",
        f"> Need vendor-licensed drivers (**Oracle**, **IBM DB2**, **Dameng**, **Kingbase**, **GaussDB**, **IRIS**) in air-gapped intranets? Run `python3 scripts/bundle-offline-drivers.py fetch --include-proprietary` on a networked machine (see [docs/offline-drivers.md](https://github.com/{repo}/blob/{tag}/docs/offline-drivers.md)).",
        "",
        "### Checksums & Manifest",
        f"- [SHA256SUMS.txt](https://github.com/{repo}/releases/download/{tag}/SHA256SUMS.txt) — verify downloads with `sha256sum -c SHA256SUMS.txt` (or `shasum -a 256 -c` on macOS)",
        f"- [quesail-release-manifest.json](https://github.com/{repo}/releases/download/{tag}/quesail-release-manifest.json) — machine-readable release & update manifest",
    ])
    return "\n".join(lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate Quesail release checksums and update manifest.")
    parser.add_argument("--dir", required=True, help="Directory containing release artifacts")
    parser.add_argument("--version", required=True, help="Release version (e.g. 0.61.0 or 0.61.0-beta.1)")
    parser.add_argument("--asset-version", default="", help="Optional numeric asset filename version (defaults to SemVer core)")
    parser.add_argument("--repo", required=True, help="GitHub repository owner/name")
    parser.add_argument("--tag", required=True, help="Release git tag (e.g. v0.61.0 or v0.61.0-beta.1)")
    parser.add_argument("--notes", default="", help="Optional path to release notes markdown file")
    parser.add_argument("--channel", default="stable", choices=("stable", "beta"))
    parser.add_argument("--write-release-notes", default="", help="Optional output markdown path with release notes + download matrix")
    args = parser.parse_args()

    out_dir = pathlib.Path(args.dir)
    if not out_dir.is_dir():
        sys.stderr.write(f"Asset directory does not exist: {out_dir}\n")
        return 1

    notes_text = ""
    if args.notes:
        notes_path = pathlib.Path(args.notes)
        if notes_path.is_file():
            notes_text = notes_path.read_text(encoding="utf-8")

    artifacts = []
    sha_lines = []
    artifact_sizes: dict[str, int] = {}
    for path in sorted(out_dir.iterdir(), key=lambda p: p.name):
        if not is_artifact(path):
            continue
        digest = sha256_file(path)
        size = path.stat().st_size
        artifact_sizes[path.name] = size
        sidecar = out_dir / f"{path.name}.sha256"
        sidecar.write_text(f"{digest}  {path.name}\n", encoding="utf-8")
        sha_lines.append(f"{digest}  {path.name}\n")

        platform, arch, fmt = detect_metadata(path.name)
        artifacts.append({
            "platform": platform,
            "arch": arch,
            "format": fmt,
            "downloadUrl": f"https://github.com/{args.repo}/releases/download/{args.tag}/{path.name}",
            "sha256Hex": digest,
            "byteSize": size,
        })

    if not artifacts:
        sys.stderr.write(f"No release artifacts found in {out_dir}\n")
        return 1

    (out_dir / "SHA256SUMS.txt").write_text("".join(sha_lines), encoding="utf-8")
    manifest = {
        "version": args.version,
        "channel": args.channel,
        "publishedAtIso": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "releaseNotes": notes_text,
        "artifacts": artifacts,
    }
    (out_dir / "quesail-release-manifest.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )
    if args.write_release_notes:
        matrix_md = build_download_matrix_markdown(
            args.version,
            args.repo,
            args.tag,
            artifact_sizes,
            asset_version=args.asset_version or None,
        )
        combined = f"{notes_text.rstrip()}\n\n{matrix_md}" if notes_text.strip() else matrix_md
        pathlib.Path(args.write_release_notes).write_text(combined, encoding="utf-8")
    print(f"Generated checksums and manifest for {len(artifacts)} artifact(s) in {out_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
