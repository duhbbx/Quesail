#!/usr/bin/env bash
# Remove app bundles left behind by local packaging/verification runs and
# unregister them from LaunchServices.
#
# Spotlight and Finder list one application for every staged Quesail/Navidog
# copy under /private/tmp, $TMPDIR, ~/Library/Caches/quesail-builds and the
# Trash, so repeated verification runs make the same app appear many times.
#
# Usage: scripts/prune-app-copies.sh [--apply] [--age-days N]
#
# The default is a dry run. --age-days skips entries modified more recently
# than N days (default 1). Nothing under /Applications is touched.

set -euo pipefail

lsregister="/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister"
age_days=1
apply=0

usage() {
  sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --apply) apply=1 ;;
    --dry-run) apply=0 ;;
    --age-days)
      shift
      age_days="${1:?missing value for --age-days}"
      [[ "$age_days" =~ ^[0-9]+$ ]] || { echo "invalid --age-days: $age_days" >&2; exit 2; }
      ;;
    -h|--help) usage; exit 0 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
  shift
done

tmp_root="${TMPDIR:-/tmp}"
tmp_root="${tmp_root%/}"
cache_root="$HOME/Library/Caches/quesail-builds"
staging_roots=("/private/tmp" "$tmp_root" "$cache_root")
trash_root="$HOME/.Trash"

staging_dirs=()
app_bundles=()

for root in "${staging_roots[@]}"; do
  [[ -d "$root" ]] || continue
  while IFS= read -r -d '' dir; do
    staging_dirs+=("$dir")
  done < <(find "$root" -maxdepth 1 -type d \
    \( -iname 'navidog-*' -o -iname 'quesail-*' -o -iname 'verify.*' \) \
    -mtime +"$age_days" -print0 2>/dev/null)
done

for root in "${staging_roots[@]}" "$trash_root"; do
  [[ -d "$root" ]] || continue
  while IFS= read -r -d '' app; do
    app_bundles+=("$app")
  done < <(find "$root" -maxdepth 4 -type d \
    \( -iname 'navidog.app' -o -iname 'quesail.app' \
       -o -iname 'previous-navidog.app' -o -iname 'previous.app' \) \
    -mtime +"$age_days" -prune -print0 2>/dev/null)
done

if [[ ${#staging_dirs[@]} -eq 0 && ${#app_bundles[@]} -eq 0 ]]; then
  echo "No staged app copies older than ${age_days} day(s) found."
  exit 0
fi

say() { [[ "$apply" -eq 1 ]] || printf '[dry-run] '; printf '%s\n' "$*"; }

removed=0
freed_kb=0
for app in ${app_bundles[@]+"${app_bundles[@]}"}; do
  [[ -d "$app" ]] || continue
  size_kb="$(du -sk "$app" 2>/dev/null | awk '{print $1}')"
  say "unregister + remove $app"
  if [[ "$apply" -eq 1 ]]; then
    "$lsregister" -u "$app" >/dev/null 2>&1 || true
    rm -rf -- "$app"
    removed=$((removed + 1))
    freed_kb=$((freed_kb + ${size_kb:-0}))
  fi
done

for dir in ${staging_dirs[@]+"${staging_dirs[@]}"}; do
  [[ -d "$dir" ]] || continue
  size_kb="$(du -sk "$dir" 2>/dev/null | awk '{print $1}')"
  say "remove staging directory $dir"
  if [[ "$apply" -eq 1 ]]; then
    rm -rf -- "$dir"
    removed=$((removed + 1))
    freed_kb=$((freed_kb + ${size_kb:-0}))
  fi
done

if [[ "$apply" -eq 1 ]]; then
  echo "Removed ${removed} item(s), about $((freed_kb / 1024)) MiB reclaimed."
else
  echo "Would remove $((${#app_bundles[@]} + ${#staging_dirs[@]})) item(s). Re-run with --apply."
fi
