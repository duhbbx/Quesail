#!/usr/bin/env bash
# Analyze a Quesail build directory or packaged bundle and report its disk footprint
# grouped by major component (Qt frameworks/plugins, JDBC bridge/JARs, VTerm/drivers,
# binaries/helpers, and resources/other), highlighting top size contributors.
#
# Usage: scripts/audit-package-footprint.sh [--top N] [--json] [TARGET_DIR]

set -euo pipefail

top_n=15
json_output=0
target_dir=""

usage() {
  sed -n '2,6p' "$0" | sed 's/^# \{0,1\}//'
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --top)
      shift
      top_n="${1:?missing value for --top}"
      [[ "$top_n" =~ ^[0-9]+$ ]] || { echo "Invalid --top count: $top_n" >&2; exit 2; }
      ;;
    --json)
      json_output=1
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    -*)
      echo "Unknown option: $1" >&2
      exit 2
      ;;
    *)
      if [[ -n "$target_dir" ]]; then
        echo "Unexpected extra argument: $1" >&2
        exit 2
      fi
      target_dir="$1"
      ;;
  esac
  shift
done

if [[ -z "$target_dir" ]]; then
  if [[ -d "dist/Quesail.app" ]]; then
    target_dir="dist/Quesail.app"
  elif [[ -d "build" ]]; then
    target_dir="build"
  else
    echo "Specify a build or bundle directory to audit." >&2
    usage >&2
    exit 2
  fi
fi

if [[ ! -d "$target_dir" ]]; then
  echo "Target directory does not exist: $target_dir" >&2
  exit 2
fi

target_dir="${target_dir%/}"
[[ -n "$target_dir" ]] || target_dir="/"

if stat -f '%z' "$0" >/dev/null 2>&1; then
  stat_flag='-f'
  stat_fmt='%z	%N'
else
  stat_flag='-c'
  stat_fmt='%s	%n'
fi

tmp_records="$(mktemp "${TMPDIR:-/tmp}/quesail-footprint.XXXXXX")"
trap 'rm -f -- "$tmp_records"' EXIT

# Collect regular files once so framework symlinks are not double-counted.
find "$target_dir" -type f -exec stat "$stat_flag" "$stat_fmt" {} + 2>/dev/null > "$tmp_records" || true

awk -v prefix="$target_dir/" -v top_n="$top_n" -v json_out="$json_output" '
function human(bytes) {
  if (bytes >= 1073741824) return sprintf("%.2f GiB", bytes / 1073741824)
  if (bytes >= 1048576) return sprintf("%.2f MiB", bytes / 1048576)
  if (bytes >= 1024) return sprintf("%.1f KiB", bytes / 1024)
  return sprintf("%d B", bytes)
}

function json_escape(str,    out) {
  out = str
  gsub(/\\/, "\\\\", out)
  gsub(/"/, "\\\"", out)
  gsub(/\t/, "\\t", out)
  gsub(/\r/, "\\r", out)
  gsub(/\n/, "\\n", out)
  return out
}

function classify(rel,    low) {
  low = tolower(rel)
  if (low ~ /(^|\/)(jdbc|jre)\// || low ~ /\.jar$/ || low ~ /\/libjvm\.(dylib|so|dll)$/ || low ~ /(^|\/)java(\.exe)?$/) {
    return "jdbc"
  }
  if (low ~ /qt[a-z0-9_]*\.framework\// || low ~ /(^|\/)(lib)?qt[56][a-z0-9_]*\.(dylib|so(\.[0-9]+)*|dll)$/ ||
      low ~ /(^|\/)(plugins|qt_plugins)\// || low ~ /(^|\/)qt\.conf$/ || low ~ /(^|\/)qtbase.*\.qm$/) {
    return "qt"
  }
  if (low ~ /vterm/ || low ~ /driver-runtime\// || low ~ /(^|\/)firebird\// ||
      low ~ /(libpq|libmysql|mysqlclient|libfbclient|duckdb|libmongoc|libbson|librdkafka|hiredis|obclient|odpi|oracle|cassandra|ignite|iotdb|zookeeper|clickhouse|sqlite3?|libssh|libssl|libcrypto|odbc)/) {
    return "vterm_drivers"
  }
  if (low ~ /(^|\/)(contents\/macos|contents\/helpers|bin)\// ||
      low ~ /(^|\/)(quesail|quesail-cli|quesail-sql|quesail-local-databases|quesail-federate|quesail-[a-z0-9_-]*worker)(\.exe)?$/) {
    return "binaries"
  }
  return "other"
}

BEGIN {
  FS = "\t"
  total_bytes = 0
  total_files = 0
  cats[1] = "qt"
  cats[2] = "jdbc"
  cats[3] = "vterm_drivers"
  cats[4] = "binaries"
  cats[5] = "other"

  labels["qt"] = "Qt Frameworks & Plugins"
  labels["jdbc"] = "JDBC Bridge & JARs"
  labels["vterm_drivers"] = "VTerm & Database Drivers"
  labels["binaries"] = "Binaries & Helpers"
  labels["other"] = "Resources & Other"

  for (i = 1; i <= 5; i++) {
    c_bytes[cats[i]] = 0
    c_files[cats[i]] = 0
  }
}

NF >= 2 {
  bytes = $1 + 0
  full = $2
  rel = full
  if (index(rel, prefix) == 1) {
    rel = substr(rel, length(prefix) + 1)
  }
  cat = classify(rel)
  c_bytes[cat] += bytes
  c_files[cat] += 1
  total_bytes += bytes
  total_files += 1
  file_bytes[total_files] = bytes
  file_cat[total_files] = cat
  file_rel[total_files] = rel
}

END {
  # Insertion-style selection of top_n largest files without relying on gawk-specific asort.
  limit = (top_n < total_files) ? top_n : total_files
  for (k = 1; k <= limit; k++) {
    best_idx = -1
    best_val = -1
    for (i = 1; i <= total_files; i++) {
      if (!used[i] && file_bytes[i] > best_val) {
        best_val = file_bytes[i]
        best_idx = i
      }
    }
    if (best_idx > 0) {
      used[best_idx] = 1
      top_idx[k] = best_idx
    }
  }

  if (json_out == 1) {
    display_target = (prefix == "//") ? "/" : substr(prefix, 1, length(prefix) - 1)
    printf "{\n"
    printf "  \"target\": \"%s\",\n", json_escape(display_target)
    printf "  \"totalBytes\": %.0f,\n", total_bytes
    printf "  \"totalFiles\": %d,\n", total_files
    printf "  \"components\": [\n"
    for (i = 1; i <= 5; i++) {
      cat = cats[i]
      pct = (total_bytes > 0) ? (c_bytes[cat] * 100.0 / total_bytes) : 0.0
      printf "    {\"id\": \"%s\", \"label\": \"%s\", \"bytes\": %.0f, \"files\": %d, \"percent\": %.2f}%s\n",
             cat, json_escape(labels[cat]), c_bytes[cat], c_files[cat], pct, (i < 5 ? "," : "")
    }
    printf "  ],\n"
    printf "  \"topContributors\": [\n"
    for (k = 1; k <= limit; k++) {
      idx = top_idx[k]
      pct = (total_bytes > 0) ? (file_bytes[idx] * 100.0 / total_bytes) : 0.0
      printf "    {\"path\": \"%s\", \"component\": \"%s\", \"bytes\": %.0f, \"percent\": %.2f}%s\n",
             json_escape(file_rel[idx]), file_cat[idx], file_bytes[idx], pct, (k < limit ? "," : "")
    }
    printf "  ]\n"
    printf "}\n"
    exit 0
  }

  printf "Quesail Package Footprint Audit\n"
  printf "Target: %s\n", substr(prefix, 1, length(prefix) - 1)
  printf "Total:  %s (%.0f bytes across %d files)\n\n", human(total_bytes), total_bytes, total_files

  printf "%-28s %12s %8s %8s\n", "Component", "Size", "Share", "Files"
  printf "%-28s %12s %8s %8s\n", "----------------------------", "------------", "--------", "--------"
  for (i = 1; i <= 5; i++) {
    cat = cats[i]
    pct = (total_bytes > 0) ? (c_bytes[cat] * 100.0 / total_bytes) : 0.0
    printf "%-28s %12s %7.1f%% %8d\n", labels[cat], human(c_bytes[cat]), pct, c_files[cat]
  }

  if (limit > 0) {
    printf "\nTop %d Size Contributors\n", limit
    printf "%12s %8s  %-14s %s\n", "Size", "Share", "Component", "Path"
    printf "%12s %8s  %-14s %s\n", "------------", "--------", "--------------", "----"
    for (k = 1; k <= limit; k++) {
      idx = top_idx[k]
      pct = (total_bytes > 0) ? (file_bytes[idx] * 100.0 / total_bytes) : 0.0
      printf "%12s %7.1f%%  %-14s %s\n", human(file_bytes[idx]), pct, file_cat[idx], file_rel[idx]
    }
  }
}
' "$tmp_records"
