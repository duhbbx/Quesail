#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
Usage:
  scripts/check-memory-leaks.sh --pid <pid>
  scripts/check-memory-leaks.sh --test <binary> [args...]
  scripts/check-memory-leaks.sh --asan-build [build-dir]

Modes:
  --pid <pid>         Inspect a live process using macOS footprint, vmmap --summary, and leaks
  --test <bin> [...]  Run a test executable with MallocStackLogging=1 under leaks --atExit
  --asan-build [dir]  Configure and build Quesail with AddressSanitizer + UBSan (default dir: build-asan)
EOF
}

if [[ $# -lt 1 ]]; then
  usage >&2
  exit 1
fi

MODE="$1"
shift

case "$MODE" in
  --pid)
    PID="${1:-}"
    if [[ -z "$PID" ]]; then
      echo "Missing <pid> after --pid" >&2
      exit 1
    fi
    if ! kill -0 "$PID" 2>/dev/null; then
      echo "Process $PID is not running or not accessible." >&2
      exit 1
    fi
    if [[ "$(uname -s)" != "Darwin" ]]; then
      echo "=== Linux /proc/${PID}/status ==="
      grep -E 'VmRSS|VmHWM|VmSize|VmData|Threads' "/proc/${PID}/status" || true
      if [[ -r "/proc/${PID}/smaps_rollup" ]]; then
        echo
        echo "=== Linux /proc/${PID}/smaps_rollup ==="
        head -n 20 "/proc/${PID}/smaps_rollup" || true
      fi
      if command -v pmap >/dev/null 2>&1; then
        echo
        echo "=== pmap -x ${PID} (tail) ==="
        pmap -x "$PID" 2>/dev/null | tail -n 15 || true
      fi
      exit 0
    fi
    echo "=== footprint ($PID) ==="
    if command -v footprint >/dev/null 2>&1; then
      footprint "$PID" | head -n 45 || true
    fi
    echo
    echo "=== vmmap --summary ($PID) ==="
    vmmap --summary "$PID" | head -n 55 || true
    echo
    echo "=== leaks ($PID) ==="
    leaks "$PID" || true
    ;;
  --test)
    if [[ $# -lt 1 ]]; then
      echo "Missing <binary> after --test" >&2
      exit 1
    fi
    BIN="$1"
    shift
    if [[ "$(uname -s)" != "Darwin" ]]; then
      if command -v valgrind >/dev/null 2>&1; then
        exec valgrind --leak-check=full --show-leak-kinds=definite,possible --errors-for-leak-kinds=definite "$BIN" "$@"
      fi
      echo "valgrind not found. For Linux leak checks, either install valgrind or run an ASan build:" >&2
      echo "  ./scripts/check-memory-leaks.sh --asan-build build-asan" >&2
      echo "  QT_QPA_PLATFORM=offscreen ASAN_OPTIONS=detect_leaks=1 ./build-asan/$(basename "$BIN") $*" >&2
      exit 1
    fi
    export MallocStackLogging=1
    exec leaks --atExit -- "$BIN" "$@"
    ;;
  --asan-build)
    BUILD_DIR="${1:-build-asan}"
    echo "Configuring ASan + UBSan build in ${BUILD_DIR}..."
    cmake -S . -B "$BUILD_DIR" -G Ninja \
      -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
      -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
    cmake --build "$BUILD_DIR" --parallel
    echo
    echo "ASan build ready. Run tests with:"
    echo "  QT_QPA_PLATFORM=offscreen ASAN_OPTIONS=halt_on_error=0:detect_leaks=1 ctest --test-dir ${BUILD_DIR} --output-on-failure"
    ;;
  -h|--help)
    usage
    ;;
  *)
    echo "Unknown mode: $MODE" >&2
    usage >&2
    exit 1
    ;;
esac
