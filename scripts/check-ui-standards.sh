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

run_check "[1/22] Checking dynamic .arg() i18n wrapping..." \
  python3 scripts/wrap-i18n-arg.py --check ${REPORT_ARGS[@]+"${REPORT_ARGS[@]}"}

run_check "[2/22] Checking C++ source strings vs zh_CN i18n packs..." \
  python3 scripts/extract-i18n.py --check ${REPORT_ARGS[@]+"${REPORT_ARGS[@]}"}

run_check "[3/22] Validating 8-locale modular i18n completeness & CJK leaks..." \
  python3 scripts/check-i18n.py --require-complete --check-cjk-leaks ${REPORT_ARGS[@]+"${REPORT_ARGS[@]}"}

run_check "[4/22] Checking repo-wide drawText, HTML, item-widget & concat i18n..." \
  python3 scripts/check-i18n-code.py "${DIFF_ARGS[@]}" --all-strict ${REPORT_ARGS[@]+"${REPORT_ARGS[@]}"}

run_check "[5/22] Validating JSON theme packs & contrast..." \
  python3 scripts/check-themes.py

run_check "[6/22] Checking incremental desktop code for hardcoded colors..." \
  python3 scripts/check-theme-hardcode.py "${DIFF_ARGS[@]}"

run_check "[7/22] Checking Qt 5.15 / C++17 legacy compatibility..." \
  python3 scripts/check-qt5-compat.py "${DIFF_ARGS[@]}"

run_check "[8/22] Checking desktop worker thread exception & lifetime guards..." \
  python3 scripts/check-thread-safety.py "${DIFF_ARGS[@]}"

run_check "[9/22] Checking source file line-count limits (ratchet baseline)..." \
  python3 scripts/check-file-line-limits.py "${DIFF_ARGS[@]}"

run_check "[10/22] Checking architecture layer & include boundaries..." \
  python3 scripts/check-arch-boundaries.py "${DIFF_ARGS[@]}"

run_check "[11/22] Checking Qt native child window & IOSurface hygiene..." \
  python3 scripts/check-qt-native-widgets.py "${DIFF_ARGS[@]}"

run_check "[12/22] Checking desktop Qt UI performance anti-patterns (full repo)..." \
  python3 scripts/check-ui-perf.py --all

FANOUT_ARGS=(--check)
if [[ "$STAGED_MODE" -eq 1 ]]; then
  if git diff --cached --name-only | grep -Eq '^(CMakeLists\.txt|cmake/Quesail.*\.cmake|src/sql/.*/CMakeLists\.txt|docs/architecture-deps\.mmd)$'; then
    FANOUT_ARGS+=(--check-graph)
  fi
else
  FANOUT_ARGS+=(--check-graph)
fi
run_check "[13/22] Checking header include fan-out & target DAG..." \
  python3 scripts/check-include-fanout.py "${FANOUT_ARGS[@]}"

run_check "[14/22] Checking QueryPane capability-driven surface boundary..." \
  python3 scripts/check-query-surface-boundary.py

run_check "[15/22] Checking SQL core dialect-branch ratchet boundary..." \
  python3 scripts/check-sql-dialect-boundary.py

run_check "[16/22] Checking legacy SQL AST boundary (apps/core/drivers)..." \
  python3 scripts/check-legacy-ast-boundary.py

run_check "[17/22] Checking QueryLimits bounds & Bridge.java sync..." \
  python3 scripts/check-query-limits.py

run_check "[18/22] Checking flat UI radius tokens & QSplitter panel hygiene..." \
  python3 scripts/check-ui-flat-style.py --all

run_check "[19/22] Checking cross-TU ODR duplicate type definitions..." \
  python3 scripts/check-odr-types.py --all

run_check "[20/22] Checking cross-platform std headers & Windows DLL allowlists..." \
  python3 scripts/check-crossplatform-hygiene.py "${DIFF_ARGS[@]}"

run_check "[21/22] Checking MainWindow friend & header freeze ratchet (ADR-0007)..." \
  python3 scripts/check-mainwindow-freeze.py

run_check "[22/24] Checking Database virtuals & switch(DatabaseKind) ratchet (ADR-0006)..." \
  python3 scripts/check-engine-switch-ratchet.py "${DIFF_ARGS[@]}"

run_check "[23/24] Checking unified statusLabel error usage..." \
  python3 scripts/check-status-label-usage.py "${DIFF_ARGS[@]}"

run_check "[24/24] Checking Schema-First RPC contracts & legacy monolith ratchet (ADR-0010)..." \
  python3 scripts/check-rpc-contracts.py

run_check "[25/25] Checking navigation menu capability boundary & handler coverage..." \
  python3 scripts/check-nav-menu-boundary.py

run_check "[26/26] Checking SQL dialect compatibility & folded-driver hygiene..." \
  python3 scripts/check-sql-compat.py "${DIFF_ARGS[@]}"

run_check "[27/27] Checking global event-bus re-entrancy & auth notification hygiene..." \
  python3 scripts/check-event-bus-reentrancy.py

run_check "[28/28] Checking Qt lambda context & modal exec lifetime hygiene..." \
  python3 scripts/check-qt-lifetime.py "${DIFF_ARGS[@]}"

run_check "[29/29] Checking table column auto-fit wiring & ratchet..." \
  python3 scripts/check-table-autofit.py --all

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
