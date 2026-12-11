#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: scripts/profile-flamegraph.sh [options]

Options:
  --pid <pid>         Target process PID (defaults to running quesail process)
  --seconds <n>       Sampling duration in seconds (default: 10)
  --output <path>     Output HTML path (default: ./quesail-flamegraph-<pid>.html; also writes .folded)
  --open              Open the generated HTML flame graph in default browser on macOS
  -h, --help          Show this help
EOF
}

PID=""
SECONDS_DUR=10
OUTPUT=""
OPEN_AFTER=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --pid)
      PID="${2:-}"
      shift 2
      ;;
    --seconds)
      SECONDS_DUR="${2:-10}"
      shift 2
      ;;
    --output)
      OUTPUT="${2:-}"
      shift 2
      ;;
    --open)
      OPEN_AFTER=1
      shift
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

OS_NAME="$(uname -s)"
if [[ "$OS_NAME" != "Darwin" && "$OS_NAME" != "Linux" ]]; then
  echo "Unsupported OS: ${OS_NAME}. On Windows, use scripts/diagnostics-windows.ps1 or Visual Studio / wpr." >&2
  exit 1
fi

if [[ -z "$PID" ]]; then
  PID="$(pgrep -xo quesail || pgrep -xo Quesail || true)"
  if [[ -z "$PID" ]]; then
    echo "No running quesail process found. Pass --pid <pid> explicitly." >&2
    exit 1
  fi
fi

if ! kill -0 "$PID" 2>/dev/null; then
  echo "Process $PID is not running or not accessible." >&2
  exit 1
fi

if [[ -z "$OUTPUT" ]]; then
  OUTPUT="$(pwd)/quesail-flamegraph-${PID}.html"
fi

if [[ "$OUTPUT" == *.html ]]; then
  FOLDED="${OUTPUT%.html}.folded"
else
  FOLDED="${OUTPUT}.folded"
  OUTPUT="${OUTPUT}.html"
fi

RAW_SAMPLE="$(mktemp /tmp/quesail-sample.XXXXXX)"
PERF_DATA=""
cleanup() {
  rm -f "$RAW_SAMPLE"
  if [[ -n "$PERF_DATA" ]]; then
    rm -f "$PERF_DATA"
  fi
}
trap cleanup EXIT

INPUT_KIND="sample"
if [[ "$OS_NAME" == "Darwin" ]]; then
  echo "Sampling PID ${PID} for ${SECONDS_DUR}s using /usr/bin/sample..."
  /usr/bin/sample "$PID" "$SECONDS_DUR" 1 -mayDie -file "$RAW_SAMPLE"
else
  if ! command -v perf >/dev/null 2>&1; then
    echo "Linux perf not found. Install linux-tools / perf first." >&2
    exit 1
  fi
  INPUT_KIND="perf"
  PERF_DATA="$(mktemp /tmp/quesail-perf.XXXXXX)"
  echo "Sampling PID ${PID} for ${SECONDS_DUR}s using perf record..."
  perf record -F 99 -g -p "$PID" -o "$PERF_DATA" -- sleep "$SECONDS_DUR"
  perf script -i "$PERF_DATA" > "$RAW_SAMPLE"
fi

python3 - "$RAW_SAMPLE" "$FOLDED" "$OUTPUT" "$PID" "$SECONDS_DUR" "$INPUT_KIND" <<'PYEOF'
import collections
import html
import re
import sys

raw_path, folded_path, html_path, pid_str, dur_str, input_kind = sys.argv[1:7]
with open(raw_path, "r", encoding="utf-8", errors="replace") as f:
    lines = f.readlines()

in_graph = False
indent_unit = None
stack = []
counts = collections.Counter()
self_counts = collections.Counter()
frame_totals = collections.Counter()

frame_re = re.compile(r"^([+|!:\s]*)(\d+)\s+(.+)$")
perf_line_re = re.compile(r"^\s+[0-9a-fA-F]+\s+(.+)$")

def clean_frame(rest: str) -> str:
    rest = re.sub(r"\s*\((?:in\s+)?[^)]+\)\s*$", "", rest)
    rest = re.sub(r"\s*\(in [^)]+\)\s*", " ", rest)
    rest = re.sub(r"\+0x[0-9a-fA-F]+$", "", rest.strip())
    rest = re.sub(r"\+\s*\d+.*$", "", rest)
    rest = re.sub(r"\s*\[0x[0-9a-fA-F]+\]", "", rest)
    return " ".join(rest.split()).replace(";", ":") or "<unknown>"

folded = collections.Counter()

if input_kind == "perf":
    current = []
    def flush_perf():
        if not current:
            return
        ordered = list(reversed(current))
        folded[";".join(ordered)] += 1
        self_counts[ordered[-1]] += 1
        for frm in ordered:
            frame_totals[frm] += 1
        current.clear()

    for line in lines:
        raw = line.rstrip("\n")
        if not raw.strip():
            flush_perf()
            continue
        if raw.startswith("#") or raw.startswith("["):
            continue
        if not raw[0].isspace():
            flush_perf()
            continue
        m = perf_line_re.match(raw)
        if m:
            current.append(clean_frame(m.group(1)))
    flush_perf()
else:
    # Second pass with explicit child-sum subtraction so folded stack weights match self time
    stacks_children = collections.defaultdict(int)
    node_stack = []

    def flush_node(node):
        ind, path, cnt = node
        child_sum = stacks_children.pop((ind, path), 0)
        self_cnt = max(0, cnt - child_sum)
        if self_cnt > 0:
            folded[";".join(path)] += self_cnt
            self_counts[path[-1]] += self_cnt

    for line in lines:
        stripped = line.rstrip("\n")
        if not in_graph:
            if stripped.startswith("Call graph:"):
                in_graph = True
            continue
        if stripped.startswith("Total number in stack") or stripped.startswith("Sort by top"):
            break
        m = frame_re.match(stripped)
        if not m:
            continue
        prefix, count_str, rest = m.groups()
        cnt = int(count_str)
        indent = len(prefix)
        name = clean_frame(rest)
        while node_stack and node_stack[-1][0] >= indent:
            flush_node(node_stack.pop())
        path = (node_stack[-1][1] if node_stack else ()) + (name,)
        if node_stack:
            p_ind, p_path, _ = node_stack[-1]
            stacks_children[(p_ind, p_path)] += cnt
        node_stack.append((indent, path, cnt))
        frame_totals[name] += cnt

    while node_stack:
        flush_node(node_stack.pop())

with open(folded_path, "w", encoding="utf-8") as f:
    for key, val in folded.most_common():
        f.write(f"{key} {val}\n")

total_samples = sum(folded.values())
# Build merged tree for SVG flame graph
root = {"name": f"all (PID {pid_str})", "value": 0, "children": {}}
for stack_str, val in folded.items():
    root["value"] += val
    cur = root
    for frame in stack_str.split(";"):
        if frame not in cur["children"]:
            cur["children"][frame] = {"name": frame, "value": 0, "children": {}}
        cur = cur["children"][frame]
        cur["value"] += val

def max_depth(node, d=0):
    if not node["children"]:
        return d
    return max(max_depth(ch, d + 1) for ch in node["children"].values())

depth = max_depth(root) + 1
width = 1280
row_h = 20
height = max(240, depth * row_h + 60)

def frame_color(name: str) -> str:
    h = sum(ord(c) * 131 for c in name) & 0xFFFF
    r = 205 + (h % 45)
    g = 90 + ((h >> 5) % 105)
    b = 55 + ((h >> 10) % 50)
    return f"rgb({r},{g},{b})"

rects = []
def emit(node, x, level, w_scale):
    w = node["value"] * w_scale
    if w < 1.2:
        return
    y = height - 40 - (level + 1) * row_h
    pct = (100.0 * node["value"] / total_samples) if total_samples else 0.0
    label = node["name"]
    title = html.escape(f"{label} ({node['value']} samples, {pct:.2f}%)")
    short = html.escape(label[:max(1, int(w / 7))] if w > 28 else "")
    color = "#6b7280" if level == 0 else frame_color(label)
    rects.append(
        f'<g class="f"><title>{title}</title>'
        f'<rect x="{x:.2f}" y="{y}" width="{w:.2f}" height="{row_h - 1}" fill="{color}" rx="2"/>'
        + (f'<text x="{x + 3:.2f}" y="{y + 14}" font-size="11" fill="#111">{short}</text>' if short else "")
        + "</g>"
    )
    cx = x
    for ch in sorted(node["children"].values(), key=lambda c: -c["value"]):
        emit(ch, cx, level + 1, w_scale)
        cx += ch["value"] * w_scale

if total_samples > 0:
    emit(root, 0.0, 0, width / float(total_samples))

svg = f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}">' + "".join(rects) + "</svg>"
doc = f"""<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8"/>
<title>Quesail CPU Flame Graph (PID {html.escape(pid_str)})</title>
<style>
body {{ font-family: -apple-system, BlinkMacSystemFont, sans-serif; margin: 20px; background: #111827; color: #f3f4f6; }}
.meta {{ margin-bottom: 12px; color: #d1d5db; }}
.wrap {{ overflow-x: auto; background: #1f2937; padding: 12px; border-radius: 8px; }}
.f:hover rect {{ stroke: #fff; stroke-width: 1; }}
</style>
</head>
<body>
<h2>Quesail CPU Flame Graph</h2>
<div class="meta">PID: {html.escape(pid_str)} | Duration: {html.escape(dur_str)}s | Leaf samples: {total_samples}</div>
<div class="wrap">{svg}</div>
</body>
</html>
"""
with open(html_path, "w", encoding="utf-8") as f:
    f.write(doc)

print(f"Wrote folded stacks: {folded_path}")
print(f"Wrote HTML flame graph: {html_path}")
print(f"Total leaf samples: {total_samples}")
print("\nTop 15 self-time hotspots:")
for i, (name, cnt) in enumerate(self_counts.most_common(15), 1):
    pct = (100.0 * cnt / total_samples) if total_samples else 0.0
    print(f"  {i:2d}. {cnt:6d} ({pct:5.2f}%)  {name}")
PYEOF

if [[ "$OPEN_AFTER" -eq 1 ]]; then
  if command -v open >/dev/null 2>&1; then
    open "$OUTPUT"
  elif command -v xdg-open >/dev/null 2>&1; then
    xdg-open "$OUTPUT" >/dev/null 2>&1 || true
  fi
fi
