#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: scripts/build-pgo.sh [options]

Options:
  --build-dir <dir>   Root directory for PGO build artifacts (default: build-pgo)
  --mode <mode>       full | generate | use (default: full)
  --targets <list>    Comma-separated CMake targets to build in USE mode (default: quesail)
  --profile <path>    Merged profile path (.profdata for Clang)
  -h, --help          Show this help
EOF
}

BUILD_DIR="build-pgo"
MODE="full"
TARGETS="quesail"
PROFILE=""

while [[ $# -gt 0 ]]; do
  case "$1" in
    --build-dir)
      BUILD_DIR="${2:-}"
      shift 2
      ;;
    --mode)
      MODE="${2:-}"
      shift 2
      ;;
    --targets)
      TARGETS="${2:-}"
      shift 2
      ;;
    --profile)
      PROFILE="${2:-}"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 1
      ;;
  esac
done

case "$MODE" in
  full|generate|use) ;;
  *)
    echo "Invalid --mode '$MODE' (expected full, generate, or use)" >&2
    exit 1
    ;;
esac

if [[ -z "$PROFILE" ]]; then
  PROFILE="${BUILD_DIR}/quesail.profdata"
fi

GEN_DIR="${BUILD_DIR}/generate"
USE_DIR="${BUILD_DIR}/use"
RAW_DIR="${GEN_DIR}/pgo-raw"

find_llvm_profdata() {
  if command -v llvm-profdata >/dev/null 2>&1; then
    command -v llvm-profdata
    return 0
  fi
  if command -v xcrun >/dev/null 2>&1 && xcrun -f llvm-profdata >/dev/null 2>&1; then
    echo "xcrun llvm-profdata"
    return 0
  fi
  return 1
}

if [[ "$MODE" == "full" || "$MODE" == "generate" ]]; then
  mkdir -p "$RAW_DIR"
  cmake -S . -B "$GEN_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DQUESAIL_PGO_MODE=GENERATE \
    -DQUESAIL_BUILD_TESTS=ON
  cmake --build "$GEN_DIR" --target quesail-sql-phase-trace quesail-sql-fuzz-regression
  LLVM_PROFILE_FILE="${RAW_DIR}/default-%p.profraw" ctest --test-dir "$GEN_DIR" \
    -R "^(quesail-sql-phase-trace|quesail-sql-fuzz-regression)$" --output-on-failure
  if PROFDATA_BIN="$(find_llvm_profdata)"; then
    # shellcheck disable=SC2086
    $PROFDATA_BIN merge -output="$PROFILE" "${RAW_DIR}"/*.profraw
    echo "Merged PGO profile written to: $PROFILE"
  else
    echo "WARNING: llvm-profdata not found; raw profiles saved in ${RAW_DIR}" >&2
  fi
fi

if [[ "$MODE" == "full" || "$MODE" == "use" ]]; then
  if [[ ! -f "$PROFILE" ]]; then
    echo "ERROR: PGO profile not found: $PROFILE" >&2
    exit 1
  fi
  cmake -S . -B "$USE_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DQUESAIL_PGO_MODE=USE \
    -DQUESAIL_PGO_PROFILE="$PROFILE"
  IFS=',' read -r -a TARGET_ARR <<< "$TARGETS"
  cmake --build "$USE_DIR" --target "${TARGET_ARR[@]}"
  echo "PGO-optimized build complete in: $USE_DIR"
fi
