#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

BUILD_DIR="build"
JOBS="4"
SKIP_ASAN=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --skip-asan)
      SKIP_ASAN=1
      shift
      ;;
    --build-dir)
      BUILD_DIR="${2:-build}"
      shift 2
      ;;
    --jobs)
      JOBS="${2:-4}"
      shift 2
      ;;
    -h|--help)
      cat <<'EOF'
Usage: scripts/pre-release-gate.sh [--skip-asan] [--build-dir <dir>] [--jobs <N>]
Runs the consolidated pre-release anti-crash and quality verification gate.
EOF
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 2
      ;;
  esac
done

echo "==> [1/5] UI / i18n / Qt-lifetime / re-entrancy standards..."
bash scripts/check-ui-standards.sh

echo ""
echo "==> [2/5] Python guardrail unit tests..."
python3 -m unittest discover -s tests -p "*_test.py"
if [[ -x "$BUILD_DIR/quesail-top10-golden-live-tests" ]]; then
  echo ""
  echo "==> [2b/5] Embedded SQLite Top-10 golden journeys smoke check..."
  python3 scripts/run-top10-golden-live.py --build-dir "$BUILD_DIR" --tier embedded --ci-gate
fi

echo ""
echo "==> [3/5] Desktop sharded UI + chaos + invariant CTest suites..."
cmake --build "$BUILD_DIR" --target \
  quesail-ui-tests \
  quesail-ui-chaos-tests \
  quesail-compile-error-locator-tests \
  quesail-node-action-invariants-tests \
  quesail-navigation-actions-dispatch-tests
QT_QPA_PLATFORM=offscreen ctest --test-dir "$BUILD_DIR" -j"$JOBS" --output-on-failure \
  -R "^(quesail-ui-shard-|quesail-ui-chaos|quesail-compile-error-locator|quesail-node-action-invariants|quesail-navigation-actions-dispatch)$"

if [[ "$SKIP_ASAN" -eq 0 ]]; then
  echo ""
  echo "==> [4/5] ASan + UBSan desktop & core suite..."
  bash scripts/run-sanitizer-tests.sh --mode asan
else
  echo ""
  echo "==> [4/5] ASan + UBSan skipped (--skip-asan)."
fi

echo ""
echo "==> [5/5] Technical debt & release checklist..."
python3 scripts/check-file-line-limits.py --top 10
echo ""
echo "Manual checklist before tagging release:"
if command -v gh >/dev/null 2>&1; then
  echo "  - Latest live-top20-regression.yml run:"
  gh run list --workflow live-top20-regression.yml --limit 1 2>/dev/null | sed 's/^/      /' || true
else
  echo "  - Confirm latest live-top20-regression.yml workflow run is green."
fi
echo "  - Confirm local macOS dSYM symbols exist under ~/Library/Caches/quesail-dsyms/."
echo "Pre-release gate passed."
