#!/usr/bin/env bash
set -euo pipefail

# Exports a sanitized open-source snapshot of Quesail without the private `pro/` directory
# and without local environment files such as `local-vms.md`.
# Usage: scripts/sync-public-mirror.sh <output_dir>

if [[ $# -lt 1 ]]; then
  echo "Usage: $0 <output_dir>" >&2
  exit 2
fi

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
OUT_DIR="$1"

mkdir -p "$OUT_DIR"

rsync -a --delete \
  --exclude '.git/' \
  --exclude 'build*/' \
  --exclude '__pycache__/' \
  --exclude '*.pyc' \
  --exclude 'pro/' \
  --exclude 'scripts/sql-grammar/' \
  --exclude 'scripts/*sql-grammar*' \
  --exclude 'scripts/probe-sql-native.py' \
  --exclude 'scripts/audit-sqlite-operator-roundtrip.py' \
  --exclude 'local-vms.md' \
  --exclude 'local-pro-architecture.md' \
  --exclude '.github/workflows/release-pro-sdk.yml' \
  "$ROOT_DIR/" "$OUT_DIR/"

if [[ -d "$OUT_DIR/pro" ]]; then
  echo "ERROR: Private pro/ directory leaked into public mirror output!" >&2
  exit 1
fi

echo "Sanitized public mirror exported to: $OUT_DIR"
echo "Note: Populate cmake/pro_sdk_manifest.json with published SHA-256 hashes before tagging public release."
