#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(git rev-parse --show-toplevel)"
WT_ROOT="$(cd "$ROOT_DIR/.." && pwd)/Quesail-wt"

usage() {
  cat <<'EOF'
Usage: scripts/wt.sh <command> [args]

Commands:
  new <name> [base-ref]   Create an isolated worktree at ../Quesail-wt/<name> on branch wt/<name> (default base: main)
  list                    List all git worktrees
  clean <name> [--force]  Remove ../Quesail-wt/<name> and delete branch wt/<name>
EOF
}

validate_name() {
  local name="$1"
  if [[ ! "$name" =~ ^[a-zA-Z0-9._-]+$ ]]; then
    echo "ERROR: Invalid worktree name '$name' (allowed: letters, digits, '.', '_', '-')" >&2
    exit 2
  fi
}

cmd="${1:-help}"
case "$cmd" in
  new)
    name="${2:-}"
    base="${3:-main}"
    if [[ -z "$name" ]]; then
      usage >&2
      exit 2
    fi
    validate_name "$name"
    mkdir -p "$WT_ROOT"
    wt_dir="$WT_ROOT/$name"
    branch="wt/$name"
    if [[ -e "$wt_dir" ]]; then
      echo "ERROR: Worktree directory already exists: $wt_dir" >&2
      exit 1
    fi
    git -C "$ROOT_DIR" worktree add -b "$branch" "$wt_dir" "$base"
    echo ""
    echo "Worktree ready:"
    echo "  cd \"$wt_dir\""
    echo "  cmake -S . -B build -G Ninja && cmake --build build"
    echo "  ctest --test-dir build -j4 -R '^quesail-ui-shard-' --output-on-failure"
    ;;
  list)
    git -C "$ROOT_DIR" worktree list
    ;;
  clean)
    name="${2:-}"
    force_flag="${3:-}"
    if [[ -z "$name" ]]; then
      usage >&2
      exit 2
    fi
    validate_name "$name"
    wt_dir="$WT_ROOT/$name"
    branch="wt/$name"
    if [[ -d "$wt_dir" ]]; then
      if [[ "$force_flag" == "--force" ]]; then
        git -C "$ROOT_DIR" worktree remove --force "$wt_dir"
      else
        git -C "$ROOT_DIR" worktree remove "$wt_dir"
      fi
    fi
    git -C "$ROOT_DIR" worktree prune
    if git -C "$ROOT_DIR" show-ref --verify --quiet "refs/heads/$branch"; then
      if [[ "$force_flag" == "--force" ]]; then
        git -C "$ROOT_DIR" branch -D "$branch"
      else
        git -C "$ROOT_DIR" branch -d "$branch"
      fi
    fi
    echo "Cleaned worktree '$name'."
    ;;
  help|-h|--help)
    usage
    ;;
  *)
    echo "Unknown command: $cmd" >&2
    usage >&2
    exit 2
    ;;
esac
