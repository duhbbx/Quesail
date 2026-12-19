#!/usr/bin/env bash
set -uo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

STAGED_MODE=0
if [[ "${1:-}" == "--staged" ]]; then
  STAGED_MODE=1
fi

REPORT_PATH="${QUESAIL_I18N_REPORT:-}"
REPORT_ARGS=()
if [[ -n "$REPORT_PATH" ]]; then
  mkdir -p "$(dirname "$REPORT_PATH")"
  : > "$REPORT_PATH"
  REPORT_ARGS=(--report "$REPORT_PATH")
fi

OVERALL_RC=0
SUMMARY_LINES=()

run_check() {
  local label="$1"
  shift
  echo "$label"
  if "$@"; then
    SUMMARY_LINES+=("  PASS  $label")
  else
    SUMMARY_LINES+=("  FAIL  $label")
    OVERALL_RC=1
  fi
}

if [[ "$STAGED_MODE" -eq 1 ]]; then
  DIFF_ARGS=(--staged)
elif [[ -n "${QUESAIL_DIFF_BASE:-}" ]]; then
  DIFF_ARGS=(--diff "$QUESAIL_DIFF_BASE")
else
  DIFF_ARGS=(--diff)
fi

run_check "[1/11] Checking dynamic .arg() i18n wrapping..." \
  python3 scripts/wrap-i18n-arg.py --check ${REPORT_ARGS[@]+"${REPORT_ARGS[@]}"}

run_check "[2/11] Checking C++ source strings vs zh_CN i18n packs..." \
  python3 scripts/extract-i18n.py --check ${REPORT_ARGS[@]+"${REPORT_ARGS[@]}"}

run_check "[3/11] Validating 8-locale modular i18n completeness & CJK leaks..." \
  python3 scripts/check-i18n.py --require-complete --check-cjk-leaks ${REPORT_ARGS[@]+"${REPORT_ARGS[@]}"}

run_check "[4/11] Checking repo-wide drawText, HTML, item-widget & concat i18n..." \
  python3 scripts/check-i18n-code.py "${DIFF_ARGS[@]}" --all-strict ${REPORT_ARGS[@]+"${REPORT_ARGS[@]}"}

run_check "[5/11] Validating JSON theme packs & contrast..." \
  python3 scripts/check-themes.py

run_check "[6/11] Checking incremental desktop code for hardcoded colors..." \
  python3 scripts/check-theme-hardcode.py "${DIFF_ARGS[@]}"

run_check "[7/11] Checking Qt 5.15 / C++17 legacy compatibility..." \
  python3 scripts/check-qt5-compat.py "${DIFF_ARGS[@]}"

run_check "[8/11] Checking desktop worker thread exception & lifetime guards..." \
  python3 scripts/check-thread-safety.py "${DIFF_ARGS[@]}"

run_check "[9/11] Checking source file line-count limits (ratchet baseline)..." \
  python3 scripts/check-file-line-limits.py "${DIFF_ARGS[@]}"

run_check "[10/11] Checking architecture layer & include boundaries..." \
  python3 scripts/check-arch-boundaries.py "${DIFF_ARGS[@]}"

run_check "[11/11] Checking Qt native child window & IOSurface hygiene..." \
  python3 scripts/check-qt-native-widgets.py "${DIFF_ARGS[@]}"

echo ""
echo "=== UI / i18n / Theme Standards Summary ==="
for line in "${SUMMARY_LINES[@]}"; do
  echo "$line"
done
if [[ -n "$REPORT_PATH" ]]; then
  echo "Full i18n audit report written to: $REPORT_PATH"
fi

if [[ "$OVERALL_RC" -ne 0 ]]; then
  echo "One or more UI, i18n, or theme checks failed (see full list above)." >&2
  exit 1
fi

echo "All UI, i18n, and theme standard checks passed."
