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
  --exclude 'scripts/inventory-calcite.py' \
  --exclude 'scripts/sync-public-mirror.sh' \
  --exclude 'local-vms.md' \
  --exclude 'local-pro-architecture.md' \
  --exclude 'AGENTS.md' \
  --exclude 'ROADMAP.md' \
  --exclude '.github/workflows/release-pro-sdk.yml' \
  --exclude 'docs/enterprise-capabilities-and-commercial-positioning.md' \
  --exclude 'docs/open-core-architecture.md' \
  --exclude 'docs/feature-roadmap.md' \
  --exclude 'docs/local-audits/' \
  --exclude 'docs/design/' \
  --exclude 'docs/driver-candidate-audit.md' \
  --exclude 'docs/native-driver-validation.md' \
  --exclude 'docs/product-roadmap.md' \
  --exclude 'docs/workbench-roadmap.md' \
  --exclude 'docs/ssh-roadmap.md' \
  --exclude 'docs/redis-roadmap.md' \
  --exclude 'docs/sql-dialect-progress.md' \
  --exclude 'docs/table-design-progress.md' \
  --exclude 'docs/database-object-support-matrix.md' \
  --exclude 'docs/relational-system-namespaces.md' \
  --exclude 'docs/profiling-and-memory-diagnostics.md' \
  --exclude 'docs/release-*.md' \
  "$ROOT_DIR/" "$OUT_DIR/"

# Clean any excluded files that may already exist in a pre-populated mirror clone
# without using --delete-excluded (which could risk .git/).
rm -rf \
  "$OUT_DIR/pro" \
  "$OUT_DIR/local-vms.md" \
  "$OUT_DIR/local-pro-architecture.md" \
  "$OUT_DIR/AGENTS.md" \
  "$OUT_DIR/ROADMAP.md" \
  "$OUT_DIR/.github/workflows/release-pro-sdk.yml" \
  "$OUT_DIR/scripts/sync-public-mirror.sh" \
  "$OUT_DIR/scripts/inventory-calcite.py" \
  "$OUT_DIR/scripts/sql-grammar" \
  "$OUT_DIR/scripts/probe-sql-native.py" \
  "$OUT_DIR/scripts/audit-sqlite-operator-roundtrip.py" \
  "$OUT_DIR/docs/enterprise-capabilities-and-commercial-positioning.md" \
  "$OUT_DIR/docs/open-core-architecture.md" \
  "$OUT_DIR/docs/feature-roadmap.md" \
  "$OUT_DIR/docs/local-audits" \
  "$OUT_DIR/docs/design" \
  "$OUT_DIR/docs/driver-candidate-audit.md" \
  "$OUT_DIR/docs/native-driver-validation.md" \
  "$OUT_DIR/docs/product-roadmap.md" \
  "$OUT_DIR/docs/workbench-roadmap.md" \
  "$OUT_DIR/docs/ssh-roadmap.md" \
  "$OUT_DIR/docs/redis-roadmap.md" \
  "$OUT_DIR/docs/sql-dialect-progress.md" \
  "$OUT_DIR/docs/table-design-progress.md" \
  "$OUT_DIR/docs/database-object-support-matrix.md" \
  "$OUT_DIR/docs/relational-system-namespaces.md" \
  "$OUT_DIR/docs/profiling-and-memory-diagnostics.md"
rm -f "$OUT_DIR"/docs/release-*.md

for forbidden in \
  pro \
  local-vms.md \
  local-pro-architecture.md \
  AGENTS.md \
  ROADMAP.md \
  .github/workflows/release-pro-sdk.yml \
  scripts/sync-public-mirror.sh \
  docs/enterprise-capabilities-and-commercial-positioning.md \
  docs/open-core-architecture.md \
  docs/feature-roadmap.md \
  docs/local-audits \
  docs/design \
  docs/product-roadmap.md; do
  if [[ -e "$OUT_DIR/$forbidden" ]]; then
    echo "ERROR: Private path leaked into public mirror output: $forbidden" >&2
    exit 1
  fi
done

echo "Sanitized public mirror exported to: $OUT_DIR"
echo "Note: Populate cmake/pro_sdk_manifest.json with published SHA-256 hashes before tagging public release."
