#!/usr/bin/env python3
"""Create unversioned stable release asset aliases for /releases/latest/download/ links."""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import shutil
import subprocess
import tempfile

VER_RE = r"[0-9]+\.[0-9]+\.[0-9]+(?:-[A-Za-z0-9.]+)?"
DOWNLOAD_PREFIX = "https://github.com/duhbbx/Quesail/releases/latest/download/"

ALIAS_RULES: list[tuple[str, str]] = [
    # Windows
    (rf"Quesail-{VER_RE}-Win11-x64-Setup\.exe", "Quesail-Win11-x64-Setup.exe"),
    (rf"Quesail-{VER_RE}-Win11-x64-Portable\.zip", "Quesail-Win11-x64-Portable.zip"),
    (rf"Quesail-{VER_RE}-Win11-x64-Full-OSS-Portable\.zip", "Quesail-Win11-x64-Full-OSS-Portable.zip"),
    (rf"Quesail-{VER_RE}-Win10-x64-Setup\.exe", "Quesail-Win10-x64-Setup.exe"),
    (rf"Quesail-{VER_RE}-Win10-x64-Portable\.zip", "Quesail-Win10-x64-Portable.zip"),
    (rf"Quesail-{VER_RE}-Win8-x64-Setup\.exe", "Quesail-Win8-x64-Setup.exe"),
    (rf"Quesail-{VER_RE}-Win8-x64-Portable\.zip", "Quesail-Win8-x64-Portable.zip"),
    (rf"Quesail-{VER_RE}-Win7-x64-Setup\.exe", "Quesail-Win7-x64-Setup.exe"),
    (rf"Quesail-{VER_RE}-Win7-x64-Portable\.zip", "Quesail-Win7-x64-Portable.zip"),
    (rf"Quesail-{VER_RE}-Win7-x64-Full-OSS-Portable\.zip", "Quesail-Win7-x64-Full-OSS-Portable.zip"),
    # macOS
    (rf"Quesail-{VER_RE}-macOS-Arm-Setup\.pkg", "Quesail-macOS-Arm-Setup.pkg"),
    (rf"Quesail-{VER_RE}-macOS-Arm-Portable\.zip", "Quesail-macOS-Arm-Portable.zip"),
    (rf"Quesail-{VER_RE}-macOS-Intel-Setup\.pkg", "Quesail-macOS-Intel-Setup.pkg"),
    (rf"Quesail-{VER_RE}-macOS-Intel-Portable\.zip", "Quesail-macOS-Intel-Portable.zip"),
    (rf"Quesail-{VER_RE}-macOS-Universal-Setup\.pkg", "Quesail-macOS-Universal-Setup.pkg"),
    (rf"Quesail-{VER_RE}-macOS-Universal-Portable\.zip", "Quesail-macOS-Universal-Portable.zip"),
    # Linux (Universal + Distro packages)
    (rf"Quesail-{VER_RE}-Linux-x86_64-Portable\.tar\.gz", "Quesail-Linux-x86_64-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Linux-x86_64-Full-OSS-Portable\.tar\.gz", "Quesail-Linux-x86_64-Full-OSS-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Linux-aarch64-Portable\.tar\.gz", "Quesail-Linux-aarch64-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Linux-aarch64-Full-OSS-Portable\.tar\.gz", "Quesail-Linux-aarch64-Full-OSS-Portable.tar.gz"),
    # Linux glibc 2.31 & Kylin V10 SP1 (Qt 5.15 self-contained)
    (rf"Quesail-{VER_RE}-Linux-glibc231-amd64\.deb", "Quesail-Linux-glibc231-amd64.deb"),
    (rf"Quesail-{VER_RE}-Linux-glibc231-arm64\.deb", "Quesail-Linux-glibc231-arm64.deb"),
    (rf"Quesail-{VER_RE}-Linux-glibc231-x86_64-Portable\.tar\.gz", "Quesail-Linux-glibc231-x86_64-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Linux-glibc231-aarch64-Portable\.tar\.gz", "Quesail-Linux-glibc231-aarch64-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Linux-glibc231-x86_64-Full-OSS-Portable\.tar\.gz", "Quesail-Linux-glibc231-x86_64-Full-OSS-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Linux-glibc231-aarch64-Full-OSS-Portable\.tar\.gz", "Quesail-Linux-glibc231-aarch64-Full-OSS-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Kylin-V10-SP1-amd64\.deb", "Quesail-Kylin-V10-SP1-amd64.deb"),
    (rf"Quesail-{VER_RE}-Kylin-V10-SP1-arm64\.deb", "Quesail-Kylin-V10-SP1-arm64.deb"),
    (rf"Quesail-{VER_RE}-Kylin-V10-SP1-x86_64-Portable\.tar\.gz", "Quesail-Kylin-V10-SP1-x86_64-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Kylin-V10-SP1-aarch64-Portable\.tar\.gz", "Quesail-Kylin-V10-SP1-aarch64-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Kylin-V10-SP1-x86_64-Full-OSS-Portable\.tar\.gz", "Quesail-Kylin-V10-SP1-x86_64-Full-OSS-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Kylin-V10-SP1-aarch64-Full-OSS-Portable\.tar\.gz", "Quesail-Kylin-V10-SP1-aarch64-Full-OSS-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Ubuntu-24\.04-amd64\.deb", "Quesail-Ubuntu-24.04-amd64.deb"),
    (rf"Quesail-{VER_RE}-ubuntu-24\.04-x86_64-Portable\.tar\.gz", "Quesail-ubuntu-24.04-x86_64-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Ubuntu-24\.04-arm64\.deb", "Quesail-Ubuntu-24.04-arm64.deb"),
    (rf"Quesail-{VER_RE}-ubuntu-24\.04-aarch64-Portable\.tar\.gz", "Quesail-ubuntu-24.04-aarch64-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Debian-12-amd64\.deb", "Quesail-Debian-12-amd64.deb"),
    (rf"Quesail-{VER_RE}-debian-12-x86_64-Portable\.tar\.gz", "Quesail-debian-12-x86_64-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Debian-13-amd64\.deb", "Quesail-Debian-13-amd64.deb"),
    (rf"Quesail-{VER_RE}-debian-13-x86_64-Portable\.tar\.gz", "Quesail-debian-13-x86_64-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-RockyLinux-[^/]+-x86_64\.rpm", "Quesail-RockyLinux-9-x86_64.rpm"),
    (rf"Quesail-{VER_RE}-rocky9-[^/]+-x86_64-Portable\.tar\.gz", "Quesail-rocky9-x86_64-Portable.tar.gz"),
    (rf"Quesail-{VER_RE}-Fedora-[^/]+-x86_64\.rpm", "Quesail-Fedora-x86_64.rpm"),
    (rf"Quesail-{VER_RE}-fedora-[^/]+-x86_64-Portable\.tar\.gz", "Quesail-fedora-x86_64-Portable.tar.gz"),
    (rf"quesail-{VER_RE}-\d+-x86_64\.pkg\.tar\.zst", "Quesail-Arch-x86_64.pkg.tar.zst"),
    (rf"Quesail-{VER_RE}-archlinux-[^/]+-x86_64-Portable\.tar\.gz", "Quesail-archlinux-x86_64-Portable.tar.gz"),
    # Shared offline JDBC drivers bundle
    (rf"Quesail-{VER_RE}-Drivers-Offline-OSS\.tar\.gz", "Quesail-Drivers-Offline-OSS.tar.gz"),
]


def match_alias(filename: str) -> str | None:
    for pattern, alias in ALIAS_RULES:
        if re.fullmatch(pattern, filename):
            return alias
    return None


def create_aliases(src_dir: pathlib.Path, out_dir: pathlib.Path) -> list[pathlib.Path]:
    out_dir.mkdir(parents=True, exist_ok=True)
    created: list[pathlib.Path] = []
    seen_aliases: dict[str, str] = {}
    for entry in sorted(src_dir.iterdir()):
        if not entry.is_file():
            continue
        alias = match_alias(entry.name)
        if not alias:
            continue
        if alias in seen_aliases:
            raise RuntimeError(f"Duplicate source match for alias {alias}: {seen_aliases[alias]} and {entry.name}")
        seen_aliases[alias] = entry.name
        dst = out_dir / alias
        shutil.copy2(entry, dst)
        created.append(dst)
    print(f"Prepared {len(created)} stable release alias(es) in {out_dir}")
    return created


def verify_readme(paths: list[pathlib.Path]) -> None:
    known_aliases = {alias for _, alias in ALIAS_RULES}
    link_re = re.compile(re.escape(DOWNLOAD_PREFIX) + r"([^\s)>\"]+)")
    total = 0
    missing: list[str] = []
    for path in paths:
        text = path.read_text(encoding="utf-8")
        found = link_re.findall(text)
        total += len(found)
        for name in found:
            if name not in known_aliases:
                missing.append(f"{path.name}: {name}")
    if total == 0:
        raise RuntimeError("No stable /releases/latest/download/ links found in README files")
    if missing:
        raise RuntimeError("README links missing from ALIAS_RULES: " + ", ".join(missing))
    print(f"Verified {total} README direct download links against {len(known_aliases)} alias rules")


def backfill_release(tag: str, repo: str, force: bool) -> None:
    view_raw = subprocess.check_output(
        ["gh", "release", "view", tag, "--repo", repo, "--json", "assets"],
        text=True,
    )
    existing = {asset["name"] for asset in json.loads(view_raw).get("assets", [])}
    pairs: list[tuple[str, str]] = []
    for src_name in sorted(existing):
        alias = match_alias(src_name)
        if not alias:
            continue
        if not force and alias in existing:
            continue
        pairs.append((src_name, alias))
    if not pairs:
        print(f"Release {tag} already has all stable aliases.")
        return

    print(f"Backfilling {len(pairs)} alias(es) on {repo}@{tag}...")
    with tempfile.TemporaryDirectory(prefix="quesail-aliases-") as tmp:
        tmp_dir = pathlib.Path(tmp)
        dl_dir = tmp_dir / "dl"
        alias_dir = tmp_dir / "aliases"
        dl_dir.mkdir(parents=True, exist_ok=True)
        alias_dir.mkdir(parents=True, exist_ok=True)
        dl_cmd = ["gh", "release", "download", tag, "--repo", repo, "-D", str(dl_dir)]
        for src_name, _ in pairs:
            dl_cmd.extend(["-p", src_name])
        subprocess.run(dl_cmd, check=True)
        upload_paths: list[str] = []
        for src_name, alias in pairs:
            src_path = dl_dir / src_name
            dst_path = alias_dir / alias
            src_path.rename(dst_path)
            upload_paths.append(str(dst_path))
        subprocess.run(
            ["gh", "release", "upload", tag, *upload_paths, "--clobber", "--repo", repo],
            check=True,
        )
    print(f"Uploaded {len(pairs)} stable alias(es) to {tag}.")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--src-dir", type=pathlib.Path, help="Directory with versioned release files")
    parser.add_argument("--out-dir", type=pathlib.Path, help="Output directory for unversioned aliases")
    parser.add_argument("--verify-readme", nargs="+", type=pathlib.Path, help="Verify README download URLs")
    parser.add_argument("--backfill-release", help="Backfill stable aliases onto an existing GitHub release tag")
    parser.add_argument("--repo", default="duhbbx/Quesail", help="GitHub repository owner/name")
    parser.add_argument("--force", action="store_true", help="Re-upload aliases even if already present")
    args = parser.parse_args()

    if args.verify_readme:
        verify_readme(args.verify_readme)
    if args.src_dir or args.out_dir:
        if not args.src_dir or not args.out_dir:
            parser.error("--src-dir and --out-dir must be provided together")
        create_aliases(args.src_dir, args.out_dir)
    if args.backfill_release:
        backfill_release(args.backfill_release, args.repo, args.force)


if __name__ == "__main__":
    main()
