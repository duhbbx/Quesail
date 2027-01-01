#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

MODE="asan"
while [[ $# -gt 0 ]]; do
  case "$1" in
    --mode)
      MODE="${2:-asan}"
      shift 2
      ;;
    *)
      echo "Usage: $0 [--mode asan|tsan]" >&2
      exit 2
      ;;
  esac
done

JOBS="$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)"

if [[ "$MODE" == "asan" ]]; then
  BUILD_DIR="build-asan"
  TARGETS=(
    quesail-ui-chaos-tests
    quesail-compile-error-locator-tests
    quesail-node-action-invariants-tests
    quesail-navigation-actions-dispatch-tests
    quesail-memory-diagnostics-tests
    quesail-fault-injection-tests
    quesail-session-reconnect-tests
  )
  CTEST_REGEX="^(quesail-ui-chaos|quesail-compile-error-locator|quesail-node-action-invariants|quesail-navigation-actions-dispatch|quesail-memory-diagnostics|quesail-fault-injection|quesail-session-reconnect)$"
  cmake -S . -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DQUESAIL_ENABLE_SANITIZERS=ON \
    -DQUESAIL_STACK_FRAME_WARNING_BYTES=32768
  cmake --build "$BUILD_DIR" --target "${TARGETS[@]}" --parallel "$JOBS"
  QT_QPA_PLATFORM=offscreen \
  ASAN_OPTIONS="detect_leaks=0:detect_stack_use_after_return=1:halt_on_error=1" \
  UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1" \
    ctest --test-dir "$BUILD_DIR" -R "$CTEST_REGEX" --output-on-failure
elif [[ "$MODE" == "tsan" ]]; then
  BUILD_DIR="build-tsan"
  TARGETS=(
    quesail-session-reconnect-tests
    quesail-background-task-persistence-tests
    quesail-metadata-extras-tests
    quesail-multi-query-tests
    quesail-fault-injection-tests
  )
  CTEST_REGEX="^(quesail-session-reconnect|quesail-background-task-persistence|quesail-metadata-extras|quesail-multi-query|quesail-fault-injection)$"
  cmake -S . -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DQUESAIL_ENABLE_TSAN=ON
  cmake --build "$BUILD_DIR" --target "${TARGETS[@]}" --parallel "$JOBS"
  QT_QPA_PLATFORM=offscreen \
  TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1" \
    ctest --test-dir "$BUILD_DIR" -R "$CTEST_REGEX" --output-on-failure
else
  echo "Unknown mode: $MODE (expected asan or tsan)" >&2
  exit 2
fi
