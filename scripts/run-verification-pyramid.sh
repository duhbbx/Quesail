#!/usr/bin/env bash
set -euo pipefail

mode="quick"
build_dir="build"
live_tier="core"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --quick)
      mode="quick"
      shift
      ;;
    --full)
      mode="full"
      shift
      ;;
    --live)
      mode="live"
      if [[ $# -gt 1 && "${2}" != --* ]]; then
        live_tier="$2"
        shift
      fi
      shift
      ;;
    --build-dir)
      build_dir="$2"
      shift 2
      ;;
    *)
      echo "Usage: $0 [--quick | --full | --live [embedded|core|extended|olap|all]] [--build-dir <dir>]" >&2
      exit 2
      ;;
  esac
done

case "$mode" in
  quick)
    echo "[Pyramid 1/3] Building Layer 1 & Layer 2 verification targets..."
    cmake --build "$build_dir" --target \
      quesail-all-connectors-ui-smoke-tests \
      quesail-protocol-family-contract-tests \
      quesail-vault-secret-client-tests \
      quesail-iotdb-export-tests \
      quesail-multi-engine-surface-tests \
      quesail-query-surface-spec-tests \
      quesail-fault-injection-tests \
      quesail-cloud-auth-tests \
      quesail-transport-tests

    echo "[Pyramid 2/3] Running Layer 1 (220+ UI smoke) & Layer 2 (protocol contracts)..."
    QT_QPA_PLATFORM=offscreen ctest --test-dir "$build_dir" --output-on-failure \
      -R "^(quesail-all-connectors-ui-smoke|quesail-protocol-family-contract|quesail-vault-secret-client|quesail-iotdb-export|quesail-multi-engine-surface|quesail-query-surface-spec|quesail-fault-injection|quesail-cloud-auth|quesail-transport)$"

    echo "[Pyramid 3/3] Running static UI / i18n / Qt5 / architecture gates..."
    bash scripts/check-ui-standards.sh
    ;;

  full)
    echo "[Pyramid Full] Running all non-live-db CTest suites..."
    QT_QPA_PLATFORM=offscreen ctest --test-dir "$build_dir" -LE live-db --output-on-failure
    echo "[Pyramid Full] Running static UI / i18n / Qt5 / architecture gates..."
    bash scripts/check-ui-standards.sh
    ;;

  live)
    echo "[Pyramid Live] Top-20 Live-DB regression matrix (tier=$live_tier)"
    echo "Compose file: deploy/docker/docker-compose.top20-live.yml"
    echo "CI workflow : .github/workflows/live-top20-regression.yml"
    if [[ ! -x "$build_dir/quesail-top20-live-regression-tests" ]]; then
      cmake --build "$build_dir" --target quesail-top20-live-regression-tests
    fi
    QUESAIL_TIER="$live_tier" "$build_dir/quesail-top20-live-regression-tests"
    ;;
esac
