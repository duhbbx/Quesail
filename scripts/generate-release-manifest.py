#!/usr/bin/env python3
"""Generate per-file .sha256, SHA256SUMS.txt, and quesail-release-manifest.json for release assets."""

from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import pathlib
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


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate Quesail release checksums and update manifest.")
    parser.add_argument("--dir", required=True, help="Directory containing release artifacts")
    parser.add_argument("--version", required=True, help="Release version (e.g. 0.59.90)")
    parser.add_argument("--repo", required=True, help="GitHub repository owner/name")
    parser.add_argument("--tag", required=True, help="Release git tag (e.g. v0.59.90)")
    parser.add_argument("--notes", default="", help="Optional path to release notes markdown file")
    parser.add_argument("--channel", default="stable", choices=("stable", "beta"))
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
    for path in sorted(out_dir.iterdir(), key=lambda p: p.name):
        if not is_artifact(path):
            continue
        digest = sha256_file(path)
        size = path.stat().st_size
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
    print(f"Generated checksums and manifest for {len(artifacts)} artifact(s) in {out_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
