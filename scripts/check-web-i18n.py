#!/usr/bin/env python3
"""Verify 100% key parity across Web i18n packs (zh_CN, en_US, zh_TW, ja_JP)."""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

def check_file(path: pathlib.Path, pattern: str, base_loc: str) -> bool:
    text = path.read_text(encoding="utf-8")
    blocks = re.findall(pattern, text)
    if len(blocks) < 4:
        print(f"ERROR: expected 4 locale blocks in {path}, found {len(blocks)}")
        return False
    locale_keys = {loc: set(re.findall(r"'([a-zA-Z0-9._-]+)'\s*:", body)) for loc, body in blocks}
    base = locale_keys[base_loc]
    ok = True
    print(f"=== {path.relative_to(ROOT)} ===")
    print("Locale | Keys | Coverage")
    print("-------+------+---------")
    for loc, keys in locale_keys.items():
        missing = sorted(base - keys)
        extra = sorted(keys - base)
        pct = 100.0 if not base else (len(keys & base) / len(base)) * 100.0
        print(f"{loc:6s} | {len(keys):4d} | {pct:6.1f}%")
        if missing or extra:
            ok = False
            if missing:
                print(f"  MISSING in {loc}: {missing}")
            if extra:
                print(f"  EXTRA in {loc}: {extra}")
    return ok

ok1 = check_file(ROOT / "apps/web/src/i18n/extraMessages.ts", r"'([a-z]{2}-[A-Z]{2})'\s*:\s*\{([^}]+)\}", "zh-CN")
ok2 = check_file(ROOT / "apps/web/src/i18n/localePacks.ts", r"\b(zh_CN|en_US|zh_TW|ja_JP)\s*:\s*\{([^}]+)\}", "zh_CN")
if not (ok1 and ok2):
    sys.exit(1)
print("Web 4-locale i18n parity check PASSED.")
