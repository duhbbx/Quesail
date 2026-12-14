#!/usr/bin/env python3
"""Validate Quesail modular i18n JSON packs across all supported locales and modules."""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
I18N_DIR = ROOT / "resources" / "i18n"
EXPECTED_LOCALES = ["zh_CN", "zh_TW", "en_US", "fr_FR", "de_DE", "ja_JP", "ko_KR", "es_ES"]
NON_HAN_LOCALES = {"en_US", "fr_FR", "de_DE", "es_ES", "ko_KR"}
PLACEHOLDER_RE = re.compile(r"%([1-9][0-9]*)")
CJK_RE = re.compile(r"[\u4e00-\u9fff]")


def extract_placeholders(text: str) -> list[str]:
    return sorted(set(PLACEHOLDER_RE.findall(text)))


def append_report(report_path: str | None, title: str, lines: list[str]) -> None:
    if not report_path:
        return
    p = Path(report_path)
    p.parent.mkdir(parents=True, exist_ok=True)
    with p.open("a", encoding="utf-8") as fh:
        fh.write(f"\n=== {title} ===\n")
        for line in lines:
            fh.write(line + "\n")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--require-complete",
        action="store_true",
        help="Fail if any locale contains empty or whitespace-only translations (collects all).",
    )
    parser.add_argument(
        "--check-cjk-leaks",
        action="store_true",
        help="Fail if non-Han locales (en_US, fr_FR, de_DE, es_ES, ko_KR) contain CJK characters (collects all).",
    )
    parser.add_argument(
        "--report",
        metavar="PATH",
        help="Append complete untruncated validation findings to PATH.",
    )
    args = parser.parse_args()
    modules_path = I18N_DIR / "modules.json"
    if not modules_path.is_file():
        print(f"ERROR: missing {modules_path}", file=sys.stderr)
        return 1

    modules_meta = json.loads(modules_path.read_text(encoding="utf-8"))
    source_locale = modules_meta.get("sourceLocale", "zh_CN")
    modules = [m["id"] for m in modules_meta.get("modules", [])]
    if not modules:
        print("ERROR: no modules listed in modules.json", file=sys.stderr)
        return 1

    errors: list[str] = []
    source_entries: dict[str, dict[str, str]] = {}

    for mod in modules:
        p = I18N_DIR / source_locale / f"{mod}.json"
        if not p.is_file():
            errors.append(f"Missing source pack: {p}")
            continue
        doc = json.loads(p.read_text(encoding="utf-8"))
        entries = doc.get("entries")
        if not isinstance(entries, dict):
            errors.append(f"{p}: 'entries' must be a JSON object")
            continue
        source_entries[mod] = entries

    coverage_rows: list[tuple[str, int, int]] = []
    for locale in EXPECTED_LOCALES:
        locale_dir = I18N_DIR / locale
        manifest_path = locale_dir / "manifest.json"
        if not manifest_path.is_file():
            errors.append(f"Missing manifest: {manifest_path}")
        else:
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            if manifest.get("locale") != locale:
                errors.append(f"{manifest_path}: locale mismatch ({manifest.get('locale')} != {locale})")
            if manifest.get("modules") != modules:
                errors.append(f"{manifest_path}: modules mismatch")

        total_keys = 0
        translated_keys = 0
        for mod in modules:
            pack_path = locale_dir / f"{mod}.json"
            if not pack_path.is_file():
                errors.append(f"Missing module pack: {pack_path}")
                continue
            doc = json.loads(pack_path.read_text(encoding="utf-8"))
            if doc.get("locale") != locale or doc.get("module") != mod:
                errors.append(f"{pack_path}: header locale/module mismatch")
            entries = doc.get("entries")
            if not isinstance(entries, dict):
                errors.append(f"{pack_path}: 'entries' must be a JSON object")
                continue

            ref = source_entries.get(mod, {})
            missing = sorted(set(ref.keys()) - set(entries.keys()))
            extra = sorted(set(entries.keys()) - set(ref.keys()))
            if missing:
                errors.append(f"{pack_path}: missing {len(missing)} keys:")
                for k in missing:
                    errors.append(f"    missing key: {k!r}")
            if extra:
                errors.append(f"{pack_path}: unexpected {len(extra)} keys:")
                for k in extra:
                    errors.append(f"    unexpected key: {k!r}")

            for key, src_val in ref.items():
                total_keys += 1
                val = entries.get(key)
                if not isinstance(val, str):
                    errors.append(f"{pack_path}: key {key!r} value must be a string")
                    continue
                if val.strip():
                    translated_keys += 1
                    src_ph = extract_placeholders(src_val)
                    dst_ph = extract_placeholders(val)
                    if src_ph != dst_ph:
                        errors.append(
                            f"{pack_path}: placeholder mismatch on {key!r}: expected %{src_ph}, got %{dst_ph}"
                        )
                    if args.check_cjk_leaks and locale in NON_HAN_LOCALES and CJK_RE.search(val):
                        errors.append(
                            f"{pack_path}: CJK leak in {locale} on {key!r} -> {val!r}"
                        )
                elif args.require_complete and locale != source_locale:
                    errors.append(f"{pack_path}: empty translation on {key!r}")

        coverage_rows.append((locale, translated_keys, total_keys))

    table_lines = [
        "Locale   | Translated / Total | Coverage",
        "---------+--------------------+---------",
    ]
    for locale, done, total in coverage_rows:
        pct = (100.0 * done / total) if total else 0.0
        table_lines.append(f"{locale:<8} | {done:>8} / {total:<7} | {pct:6.1f}%")
    for ln in table_lines:
        print(ln)

    if errors:
        print(f"\nValidation FAILED ({len(errors)} issue line(s)):", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        append_report(args.report, "check-i18n (FAIL)", table_lines + ["", f"Errors ({len(errors)}):"] + errors)
        return 1

    print("\nAll modular i18n packs validated successfully.")
    append_report(args.report, "check-i18n (PASS)", table_lines)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
