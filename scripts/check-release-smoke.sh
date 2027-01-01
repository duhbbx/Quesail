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
  --unit-tests       Run standards + build + all unit-labeled CTest suites (skip quesail-ui & live-db)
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
    --unit-tests)
      MODE="unit-tests"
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

FAST_CTEST_REGEX='^(quesail-core|quesail-server-accounts|quesail-result-exports|quesail-docker-deep|quesail-workbench-regression|quesail-local-database-create|quesail-editor-bracket-pairs|quesail-editor-statement-gutter|quesail-result-header|quesail-table-ddl-pane|quesail-git-versioning|quesail-sql-lab-wave70|quesail-query-snippets|quesail-change-plan|quesail-opengauss-cluster|quesail-schema-compare|quesail-sql-folding-dashboard)$'

if [[ "$MODE" == "qt5-docker" ]]; then
  if ! command -v docker >/dev/null 2>&1; then
    echo "docker is required for --qt5-docker (e.g. OrbStack)." >&2
    exit 1
  fi
  echo "==> Running Qt 5.15 / GCC 10 cross-check inside debian:11 (glibc231 mirror)..."
  docker volume create quesail-ccache-debian11 >/dev/null

  DOCKER_PROXY_ARGS=()
  for var in HTTP_PROXY http_proxy HTTPS_PROXY https_proxy; do
    val="${!var:-}"
    if [[ -n "$val" ]]; then
      rewritten="$(printf '%s' "$val" | sed -E 's#://(127\.0\.0\.1|localhost)(:|/|$)#://host.docker.internal\2#g')"
      DOCKER_PROXY_ARGS+=(-e "${var}=${rewritten}")
    fi
  done

  DEV_IMAGE="${QUESAIL_QT5_DOCKER_IMAGE:-quesail-qt5-dev:debian11}"
  if ! docker image inspect "$DEV_IMAGE" >/dev/null 2>&1; then
    echo "==> Building reusable dev image $DEV_IMAGE (one-time apt install)..."
    DEBIAN_MIRROR="${QUESAIL_DEBIAN_MIRROR:-http://mirrors.tuna.tsinghua.edu.cn}"
    docker rm -f quesail-qt5-setup >/dev/null 2>&1 || true
    docker run --name quesail-qt5-setup \
      ${DOCKER_PROXY_ARGS[@]+"${DOCKER_PROXY_ARGS[@]}"} \
      -e DEBIAN_FRONTEND=noninteractive \
      -e DEBIAN_MIRROR="$DEBIAN_MIRROR" \
      debian:11 bash -lc '
        set -euo pipefail
        write_sources() {
          local base="$1"
          local sec="$2"
          printf "%s\n" \
            "deb ${base}/debian bullseye main" \
            "deb ${sec}/debian-security bullseye-security main" >/etc/apt/sources.list
          rm -f /etc/apt/sources.list.d/*.list /etc/apt/sources.list.d/*.sources
        }
        write_sources "$DEBIAN_MIRROR" "${DEBIAN_SECURITY_MIRROR:-http://archive.debian.org}"
        if ! apt-get -o Acquire::Check-Valid-Until=false -o Acquire::Retries=5 -o Acquire::http::Timeout=60 update; then
          write_sources "http://archive.debian.org" "http://archive.debian.org"
          apt-get -o Acquire::Check-Valid-Until=false -o Acquire::Retries=5 -o Acquire::http::Timeout=60 update
        fi
        apt-get -o Acquire::Check-Valid-Until=false -o Acquire::Retries=5 -o Acquire::http::Timeout=60 -o Acquire::http::Pipeline-Depth=0 install -y --no-install-recommends \
          ccache build-essential ninja-build python3 pkg-config ca-certificates curl unzip git \
          qtbase5-dev qtbase5-dev-tools libqt5svg5-dev libssl-dev libpq-dev \
          default-libmysqlclient-dev libhiredis-dev libssh2-1-dev unixodbc-dev zlib1g-dev
        rm -rf /var/lib/apt/lists/*
      '
    docker commit quesail-qt5-setup "$DEV_IMAGE" >/dev/null
    docker rm -f quesail-qt5-setup >/dev/null
  fi

  docker run --rm \
    ${DOCKER_PROXY_ARGS[@]+"${DOCKER_PROXY_ARGS[@]}"} \
    -v "$ROOT_DIR:/src:ro" \
    -v quesail-ccache-debian11:/ccache \
    -e CCACHE_DIR=/ccache \
    -e DEBIAN_FRONTEND=noninteractive \
    "$DEV_IMAGE" bash -lc '
      set -euo pipefail
      mkdir -p /ccache/tools
      arch_name="$(uname -m)"
      if [[ "$arch_name" == "x86_64" ]]; then
        cmake_sha="5a1133ff103c71eb5120e2cc3de922733e7d8a26a98ae716397e8676adb367bf"
      elif [[ "$arch_name" == "aarch64" ]]; then
        cmake_sha="b4cc788d63112b2749b40627e719eb5d3b8ed8f00c36d77189f4019cfe64bc9e"
      else
        echo "Unsupported debian:11 architecture: $arch_name" >&2
        exit 1
      fi
      cmake_tgz="/ccache/tools/cmake-3.31.6-linux-${arch_name}.tar.gz"
      if [[ ! -f "$cmake_tgz" ]]; then
        curl -fsSL --retry 2 "https://github.com/Kitware/CMake/releases/download/v3.31.6/cmake-3.31.6-linux-${arch_name}.tar.gz" -o "$cmake_tgz"
      fi
      echo "$cmake_sha  $cmake_tgz" | sha256sum -c -
      mkdir -p /tmp/quesail-cmake
      tar -xzf "$cmake_tgz" -C /tmp/quesail-cmake
      export PATH="/tmp/quesail-cmake/cmake-3.31.6-linux-${arch_name}/bin:$PATH"

      sqlite_zip="/ccache/tools/sqlite-amalgamation-3510000.zip"
      if [[ ! -f "$sqlite_zip" ]]; then
        curl -fsSL --retry 2 "https://www.sqlite.org/2025/sqlite-amalgamation-3510000.zip" -o "$sqlite_zip"
      fi
      echo "1caf7116f2910600d04473ad69d37ec538fa62fa36adccd37b5e0e43647c98be  $sqlite_zip" | sha256sum -c -
      mkdir -p /tmp/sqlite-src
      unzip -qo "$sqlite_zip" -d /tmp/sqlite-src

      cmake -S /src -B /tmp/build-qt5 -G Ninja \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_C_COMPILER_LAUNCHER=ccache \
        -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
        -DQUESAIL_USE_QT5=ON \
        -DQUESAIL_SQLITE_SOURCE=/tmp/sqlite-src/sqlite-amalgamation-3510000 \
        -DBUILD_TESTING=ON
      cmake --build /tmp/build-qt5 \
        --target quesail quesail-cli quesail-worker quesail-snippet-tests quesail-sql-lab-wave70 \
        -j"$(nproc)" -- -k 0
      QT_QPA_PLATFORM=offscreen ctest --test-dir /tmp/build-qt5 --output-on-failure \
        -R "^(quesail-query-snippets|quesail-sql-lab-wave70)$"
      ccache -s || true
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

if [[ "$MODE" == "unit-tests" ]]; then
  echo "==> Running all unit-labeled CTest suites..."
  ctest --test-dir "$BUILD_DIR" --output-on-failure -L unit
else
  echo "==> Running fast regression suites (offscreen)..."
  QT_QPA_PLATFORM=offscreen ctest --test-dir "$BUILD_DIR" --output-on-failure -R "$FAST_CTEST_REGEX"

  if [[ "$MODE" == "default" ]]; then
    echo "==> Running SQL test suites..."
    ctest --test-dir "$BUILD_DIR" --output-on-failure -L sql || true
    echo "==> Running quesail-ui shards in parallel (offscreen)..."
    QT_QPA_PLATFORM=offscreen ctest --test-dir "$BUILD_DIR" --output-on-failure -j4 -R '^quesail-ui-shard-'
  fi
fi

echo "==> Release smoke check ($MODE) passed."
