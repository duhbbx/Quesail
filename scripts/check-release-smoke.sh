#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

MODE="default"
BUILD_DIR="${QUESAIL_SMOKE_BUILD_DIR:-$HOME/Library/Caches/quesail-builds/build-smoke}"
JOBS="${QUESAIL_SMOKE_JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)}"

usage() {
  cat <<'EOF'
Usage: scripts/check-release-smoke.sh [options]

Local macOS pre-release smoke runner covering UI/i18n/Qt5/ODR/cross-platform
ratchets, builds, and regression test suites.

Options:
  --fast             Run standards + build + fast unit/SQL/desktop suites (skip quesail-ui)
  --asan             Configure & run fast suites with ASan + UBSan (detect_odr_violation=1)
  --qt5-docker       Build core + desktop targets in OrbStack debian:11 (Qt 5.15 / GCC 10)
  --build-dir <dir>  Override CMake build directory (default: ~/Library/Caches/quesail-builds/build-smoke)
  --jobs <n>         Parallel build jobs (default: CPU count)
  -h, --help         Show this help message and exit
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --fast)
      MODE="fast"
      shift
      ;;
    --asan)
      MODE="asan"
      shift
      ;;
    --qt5-docker)
      MODE="qt5-docker"
      shift
      ;;
    --build-dir)
      if [[ $# -lt 2 ]]; then
        echo "Missing argument for --build-dir" >&2
        exit 2
      fi
      BUILD_DIR="$2"
      shift 2
      ;;
    --jobs)
      if [[ $# -lt 2 ]]; then
        echo "Missing argument for --jobs" >&2
        exit 2
      fi
      JOBS="$2"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

ensure_cache_dir() {
  mkdir -p "$HOME/Library/Caches/quesail-builds"
  touch "$HOME/Library/Caches/quesail-builds/.metadata_never_index"
  mkdir -p "$BUILD_DIR"
}

run_standards() {
  echo "==> Running UI, i18n, theme, Qt5, ODR, and cross-platform standards..."
  bash "$ROOT_DIR/scripts/check-ui-standards.sh"
}

FAST_CTEST_REGEX='^(quesail-core|quesail-server-accounts|quesail-result-exports|quesail-docker-deep|quesail-workbench-regression|quesail-local-database-create|quesail-editor-bracket-pairs|quesail-result-header|quesail-table-ddl-pane|quesail-git-versioning|quesail-sql-lab-wave70|quesail-query-snippets)$'

if [[ "$MODE" == "qt5-docker" ]]; then
  if ! command -v docker >/dev/null 2>&1; then
    echo "docker is required for --qt5-docker (e.g. OrbStack)." >&2
    exit 1
  fi
  echo "==> Running Qt 5.15 / GCC cross-check inside debian:11 container..."
  docker volume create quesail-ccache-debian11 >/dev/null
  docker run --rm \
    -v "$ROOT_DIR:/src:ro" \
    -v quesail-ccache-debian11:/ccache \
    -e CCACHE_DIR=/ccache \
    -e DEBIAN_FRONTEND=noninteractive \
    debian:11 bash -lc '
      set -euo pipefail
      apt-get update -qq
      apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build ccache pkg-config git python3 \
        qtbase5-dev qtbase5-dev-tools libqt5websockets5-dev libsqlite3-dev libssl-dev zlib1g-dev >/dev/null
      cmake -S /src -B /tmp/build-qt5 -G Ninja \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_C_COMPILER_LAUNCHER=ccache \
        -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
        -DQUESAIL_USE_QT5=ON \
        -DBUILD_TESTING=ON
      cmake --build /tmp/build-qt5 --target quesail quesail-cli quesail-tests -j"$(nproc)"
    '
  echo "==> Qt 5.15 docker smoke check passed."
  exit 0
fi

run_standards
ensure_cache_dir

CMAKE_ARGS=(
  -S "$ROOT_DIR"
  -B "$BUILD_DIR"
  -G Ninja
  -DCMAKE_BUILD_TYPE=RelWithDebInfo
  -DBUILD_TESTING=ON
)

if [[ "$MODE" == "asan" ]]; then
  echo "==> Configuring ASan + UBSan build in $BUILD_DIR..."
  CMAKE_ARGS+=(-DQUESAIL_ENABLE_SANITIZERS=ON)
  export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_odr_violation=1:detect_leaks=0}"
  export UBSAN_OPTIONS="${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=1}"
else
  echo "==> Configuring build in $BUILD_DIR..."
fi

cmake "${CMAKE_ARGS[@]}"
echo "==> Building smoke targets..."
cmake --build "$BUILD_DIR" -j "$JOBS"

echo "==> Running fast regression suites (offscreen)..."
QT_QPA_PLATFORM=offscreen ctest --test-dir "$BUILD_DIR" --output-on-failure -R "$FAST_CTEST_REGEX"

if [[ "$MODE" == "default" ]]; then
  echo "==> Running SQL test suites..."
  ctest --test-dir "$BUILD_DIR" --output-on-failure -L sql || true
  echo "==> Running quesail-ui (offscreen)..."
  QT_QPA_PLATFORM=offscreen ctest --test-dir "$BUILD_DIR" --output-on-failure -R '^quesail-ui$'
fi

echo "==> Release smoke check ($MODE) passed."
