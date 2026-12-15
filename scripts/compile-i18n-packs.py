#!/usr/bin/env python3
"""Compile modular JSON i18n packs into compact indexed zlib bundles (.qi18n)."""

from __future__ import annotations

import argparse
import json
import pathlib
import shutil
import struct
import zlib

LOCALES = ["zh_CN", "zh_TW", "en_US", "fr_FR", "de_DE", "ja_JP", "ko_KR", "es_ES"]


def compress_qbytes(payload: bytes) -> bytes:
    """Encode payload in Qt qCompress/qUncompress framing (BE uint32 size + zlib)."""
    return struct.pack(">I", len(payload)) + zlib.compress(payload, level=9)


def compile_packs(input_dir: pathlib.Path, output_dir: pathlib.Path) -> tuple[int, int]:
    modules_doc = json.loads((input_dir / "modules.json").read_text(encoding="utf-8"))
    source_locale = modules_doc.get("sourceLocale", "zh_CN")
    modules = [m["id"] for m in modules_doc.get("modules", [])]
    if not modules:
        raise SystemExit(f"No modules defined in {input_dir / 'modules.json'}")

    output_dir.mkdir(parents=True, exist_ok=True)
    for meta_name in ("modules.json", "schema.json"):
        src_meta = input_dir / meta_name
        if src_meta.is_file():
            shutil.copy2(src_meta, output_dir / meta_name)

    raw_bytes = 0
    packed_bytes = 0

    zh_keys_by_module: dict[str, list[str]] = {}
    for mod in modules:
        src_file = input_dir / source_locale / f"{mod}.json"
        raw_bytes += src_file.stat().st_size
        entries = json.loads(src_file.read_text(encoding="utf-8")).get("entries", {})
        zh_keys_by_module[mod] = sorted(entries.keys())

    zh_manifest = input_dir / source_locale / "manifest.json"
    if zh_manifest.is_file():
        raw_bytes += zh_manifest.stat().st_size

    zh_payload = json.dumps(
        {"v": 2, "locale": source_locale, "modules": zh_keys_by_module},
        ensure_ascii=False,
        separators=(",", ":"),
    ).encode("utf-8")
    zh_packed = compress_qbytes(zh_payload)
    (output_dir / f"{source_locale}.qi18n").write_bytes(zh_packed)
    packed_bytes += len(zh_packed)

    for loc in LOCALES:
        if loc == source_locale:
            continue
        loc_dir = input_dir / loc
        if not loc_dir.is_dir():
            continue
        loc_manifest = loc_dir / "manifest.json"
        if loc_manifest.is_file():
            raw_bytes += loc_manifest.stat().st_size

        values_by_module: dict[str, list[str]] = {}
        for mod in modules:
            mod_file = loc_dir / f"{mod}.json"
            raw_bytes += mod_file.stat().st_size
            entries = json.loads(mod_file.read_text(encoding="utf-8")).get("entries", {})
            ordered_keys = zh_keys_by_module[mod]
            values_by_module[mod] = [entries.get(k, "") for k in ordered_keys]

        loc_payload = json.dumps(
            {"v": 2, "locale": loc, "values": values_by_module},
            ensure_ascii=False,
            separators=(",", ":"),
        ).encode("utf-8")
        loc_packed = compress_qbytes(loc_payload)
        (output_dir / f"{loc}.qi18n").write_bytes(loc_packed)
        packed_bytes += len(loc_packed)

    return raw_bytes, packed_bytes


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=pathlib.Path, help="Input resources/i18n directory")
    parser.add_argument("--output", required=True, type=pathlib.Path, help="Output directory for .qi18n files")
    parser.add_argument("--quiet", action="store_true", help="Suppress summary output")
    args = parser.parse_args()

    raw_bytes, packed_bytes = compile_packs(args.input, args.output)
    if not args.quiet:
        ratio = (100.0 * (1.0 - packed_bytes / raw_bytes)) if raw_bytes else 0.0
        print(
            f"Compiled i18n packs into {args.output}: "
            f"{raw_bytes / (1024 * 1024):.2f} MiB raw -> {packed_bytes / (1024 * 1024):.2f} MiB .qi18n "
            f"({ratio:.1f}% reduction)"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
