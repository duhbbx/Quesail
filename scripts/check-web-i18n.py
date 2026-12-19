#!/usr/bin/env python3
"""Verify 100% key parity across Web extra i18n locales (zh-CN, en-US, zh-TW, ja-JP)."""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
TARGET = ROOT / "apps/web/src/i18n/extraMessages.ts"

text = TARGET.read_text(encoding="utf-8")
blocks = re.findall(r"'([a-z]{2}-[A-Z]{2})'\s*:\s*\{([^}]+)\}", text)
if len(blocks) < 4:
    print(f"ERROR: expected 4 locale blocks in {TARGET}, found {len(blocks)}")
    sys.exit(1)

locale_keys = {}
for loc, body in blocks:
    keys = set(re.findall(r"'([a-z0-9._-]+)'\s*:", body))
    locale_keys[loc] = keys

base_loc = "zh-CN"
base = locale_keys[base_loc]
failed = False
print("Locale | Keys | Coverage")
print("-------+------+---------")
for loc, keys in locale_keys.items():
    missing = sorted(base - keys)
    extra = sorted(keys - base)
    pct = 100.0 if not base else (len(keys & base) / len(base)) * 100.0
    print(f"{loc:6s} | {len(keys):4d} | {pct:6.1f}%")
    if missing or extra:
        failed = True
        if missing:
            print(f"  MISSING in {loc}: {missing}")
        if extra:
            print(f"  EXTRA in {loc}: {extra}")

if failed:
    sys.exit(1)
print("Web extra i18n parity check PASSED.")
