#!/usr/bin/env python3
"""Symbolicate macOS Quesail crash reports (.ips JSON or Translated Report text) using local .dSYM bundles."""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path
from typing import Any

FRAME_RE = re.compile(
    r"^\s*(?P<idx>\d+)\s+(?P<image>\S+)\s+(?P<addr>0x[0-9a-fA-F]+)\s+(?P<load>0x[0-9a-fA-F]+)\s+\+\s+(?P<offset>\d+)\s*$"
)
BINARY_IMAGE_RE = re.compile(
    r"^\s*(?P<base>0x[0-9a-fA-F]+)\s+-\s+(?P<end>0x[0-9a-fA-F]+)\s+(?P<name>\S+)\s+\((?P<version>[^)]*)\)\s+<(?P<uuid>[^>]+)>\s+(?P<path>.+)$"
)
VERSION_RE = re.compile(r"^Version:\s*([0-9][^\s(]*)", re.MULTILINE)
CODE_TYPE_RE = re.compile(r"^Code Type:\s*(ARM-64|X86-64)", re.MULTILINE)


def normalize_arch(raw: str) -> str:
    low = raw.lower()
    if "arm" in low:
        return "arm64"
    if "x86" in low:
        return "x86_64"
    return "arm64"


def parse_translated_report(text: str) -> dict[str, Any]:
    ver_m = VERSION_RE.search(text)
    arch_m = CODE_TYPE_RE.search(text)
    arch = normalize_arch(arch_m.group(1) if arch_m else "arm64")
    version = ver_m.group(1) if ver_m else ""

    images: dict[str, dict[str, str]] = {}
    for line in text.splitlines():
        im = BINARY_IMAGE_RE.match(line)
        if im:
            name = Path(im.group("path").strip()).name
            images[name] = {
                "base": im.group("base"),
                "uuid": im.group("uuid"),
                "path": im.group("path").strip(),
            }

    frames: list[dict[str, Any]] = []
    for line in text.splitlines():
        fm = FRAME_RE.match(line)
        if not fm:
            continue
        image = fm.group("image")
        if image not in ("quesail", "quesail-cli") and not image.startswith("libquesail"):
            continue
        frames.append(
            {
                "index": int(fm.group("idx")),
                "image": image,
                "addr": fm.group("addr"),
                "load": fm.group("load"),
                "offset": int(fm.group("offset")),
            }
        )
    return {"version": version, "arch": arch, "images": images, "frames": frames}


def parse_ips_json(text: str) -> dict[str, Any]:
    # macOS .ips files have a 1-line JSON header followed by the crash JSON body.
    stripped = text.strip()
    if "\n" in stripped and stripped.startswith("{"):
        first, rest = stripped.split("\n", 1)
        try:
            body = json.loads(rest)
            header = json.loads(first)
            version = str(header.get("app_version") or body.get("bundleInfo", {}).get("CFBundleShortVersionString") or "")
        except json.JSONDecodeError:
            body = json.loads(stripped)
            version = str(body.get("bundleInfo", {}).get("CFBundleShortVersionString") or "")
    else:
        body = json.loads(stripped)
        version = str(body.get("bundleInfo", {}).get("CFBundleShortVersionString") or "")

    arch = normalize_arch(str(body.get("cpuType") or "arm64"))
    used_images = body.get("usedImages") or []
    images: dict[str, dict[str, str]] = {}
    for entry in used_images:
        name = str(entry.get("name") or "")
        if not name:
            continue
        base_val = entry.get("base")
        if isinstance(base_val, int):
            images[name] = {"base": hex(base_val), "uuid": str(entry.get("uuid") or ""), "path": str(entry.get("path") or "")}

    fault_idx = int(body.get("faultingThread") or 0)
    threads = body.get("threads") or []
    raw_frames = threads[fault_idx].get("frames") if 0 <= fault_idx < len(threads) else []
    frames: list[dict[str, Any]] = []
    for i, fr in enumerate(raw_frames or []):
        if fr.get("symbol"):
            continue
        img_idx = fr.get("imageIndex")
        if not isinstance(img_idx, int) or not (0 <= img_idx < len(used_images)):
            continue
        img = used_images[img_idx]
        name = str(img.get("name") or "")
        if name not in ("quesail", "quesail-cli") and not name.startswith("libquesail"):
            continue
        base_val = img.get("base")
        offset_val = fr.get("imageOffset")
        if isinstance(base_val, int) and isinstance(offset_val, int):
            frames.append(
                {
                    "index": i,
                    "image": name,
                    "addr": hex(base_val + offset_val),
                    "load": hex(base_val),
                    "offset": offset_val,
                }
            )
    return {"version": version, "arch": arch, "images": images, "frames": frames}


def find_dwarf_binary(image_name: str, search_dirs: list[Path]) -> Path | None:
    for root in search_dirs:
        if not root.exists():
            continue
        candidates = [
            root / f"{image_name}.dSYM" / "Contents" / "Resources" / "DWARF" / image_name,
            root / "quesail.app" / "Contents" / "MacOS" / image_name,
            root / image_name,
        ]
        for c in candidates:
            if c.is_file():
                return c
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description="Symbolicate macOS Quesail crash reports using local .dSYM archives.")
    parser.add_argument("crash_file", type=Path, help="Path to .ips or Translated Report text file.")
    parser.add_argument("--dsym-dir", type=Path, default=None, help="Directory containing *.dSYM bundles.")
    args = parser.parse_args()

    raw = args.crash_file.read_text(encoding="utf-8", errors="replace")
    parsed = parse_ips_json(raw) if args.crash_file.suffix.lower() == ".ips" else parse_translated_report(raw)

    default_root = Path(os.environ.get("QUESAIL_LOCAL_DSYM_DIR", str(Path.home() / "Library/Caches/quesail-dsyms")))
    search_dirs: list[Path] = []
    if args.dsym_dir:
        search_dirs.append(args.dsym_dir)
    if parsed["version"]:
        search_dirs.append(default_root / parsed["version"])
    search_dirs.append(default_root)
    search_dirs.append(Path("build"))

    frames = parsed["frames"]
    if not frames:
        print("No unsymbolicated Quesail frames found.")
        return 0

    atos = shutil.which("atos")
    print(f"Crash version={parsed['version'] or 'unknown'} arch={parsed['arch']} frames={len(frames)}")
    for fr in frames:
        dwarf = find_dwarf_binary(fr["image"], search_dirs)
        if atos and dwarf:
            proc = subprocess.run(
                [atos, "-arch", parsed["arch"], "-o", str(dwarf), "-l", fr["load"], fr["addr"]],
                capture_output=True,
                text=True,
                check=False,
            )
            sym = proc.stdout.strip() if proc.returncode == 0 else proc.stderr.strip()
            print(f"  #{fr['index']:<3} {fr['image']:<24} {fr['addr']} -> {sym}")
        else:
            target = str(dwarf) if dwarf else f"<path-to>/{fr['image']}.dSYM/Contents/Resources/DWARF/{fr['image']}"
            print(
                f"  #{fr['index']:<3} {fr['image']:<24} {fr['addr']} "
                f"(run: atos -arch {parsed['arch']} -o {target} -l {fr['load']} {fr['addr']})"
            )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
