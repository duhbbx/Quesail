#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

STAGED_MODE=0
if [[ "${1:-}" == "--staged" ]]; then
  STAGED_MODE=1
fi

echo "[1/4] Checking dynamic .arg() i18n wrapping..."
python3 scripts/wrap-i18n-arg.py --check

echo "[2/4] Validating 8-locale modular i18n packs..."
python3 scripts/check-i18n.py

echo "[3/4] Validating JSON theme packs & contrast..."
python3 scripts/check-themes.py

echo "[4/4] Checking incremental desktop code for hardcoded colors..."
if [[ "$STAGED_MODE" -eq 1 ]]; then
  python3 scripts/check-theme-hardcode.py --staged
elif [[ -n "${QUESAIL_DIFF_BASE:-}" ]]; then
  python3 scripts/check-theme-hardcode.py --diff "$QUESAIL_DIFF_BASE"
else
  python3 scripts/check-theme-hardcode.py --diff
fi

echo "All UI, i18n, and theme standard checks passed."
