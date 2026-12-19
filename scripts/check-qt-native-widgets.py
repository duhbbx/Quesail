#!/usr/bin/env python3
"""Check Qt desktop code for native child window and IOSurface anti-patterns."""

from __future__ import annotations

import argparse
import glob
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

ALLOW_MARKER = "native-widget-allow:"
TRANSLUCENT_ALLOWED_FILES = {"apps/desktop/popup_surface.hpp"}
WINID_ALLOWED_FILES = {
    "apps/desktop/context_menu_mac.mm",
    "apps/desktop/window_appearance.cpp",
}
RAW_COMBOBOX_ALLOWED_FILES = {"apps/desktop/select.cpp"}
RAW_POPUP_ALLOWED_FILES = {"apps/desktop/popup_surface.hpp"}

SET_VISIBLE_RE = re.compile(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*->\s*setVisible\s*\(([^;)]*)\)")
WA_ATTR_RE = re.compile(r"\bQt::(WA_TranslucentBackground|WA_NativeWindow)\b")
WINID_RE = re.compile(r"(?:->|\.)\s*(?:winId|effectiveWinId|createWinId)\s*\(|\b(?:winId|effectiveWinId|createWinId)\s*\(")
RAW_COMBOBOX_RE = re.compile(r"\bnew\s+QComboBox\b")
COMPLETER_RE = re.compile(r"\bnew\s+QCompleter\b|->\s*setCompleter\s*\(")
RAW_POPUP_RE = re.compile(r"\bnew\s+(?:QWidget|QFrame|QLabel)\s*\([^;]*\bQt::(?:Popup|ToolTip)\b")
ADD_LAYOUT_RE = re.compile(r"\baddLayout\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\b")
LAYOUT_CTOR_RE = re.compile(
    r"\b(?:auto|Q(?:HBox|VBox|Grid|Form)Layout)\s*\*\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*"
    r"(?:[A-Za-z_][A-Za-z0-9_]*\s*=\s*)?new\s+Q(?:HBox|VBox|Grid|Form)Layout\s*(?:;|\(\s*\))"
)
LAYOUT_ATTACH_RE_TEMPLATE = r"\b([A-Za-z_][A-Za-z0-9_]*)\s*->\s*(?:addWidget|insertWidget)\s*\([^;]*\b{var}\b"


def strip_comments_keep_strings(line: str) -> str:
    """Strip // and inline /* */ comments while preserving string literals."""
    out: list[str] = []
    i = 0
    n = len(line)
    in_str = False
    escape = False
    while i < n:
        ch = line[i]
        nxt = line[i + 1] if i + 1 < n else ""
        if in_str:
            out.append(ch)
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == '"':
                in_str = False
            i += 1
            continue
        if ch == "/" and nxt == "/":
            break
        if ch == "/" and nxt == "*":
            end = line.find("*/", i + 2)
            if end == -1:
                break
            i = end + 2
            continue
        if ch == '"':
            in_str = True
        out.append(ch)
        i += 1
    return "".join(out)


def split_top_level_args(arg_str: str) -> list[str]:
    args: list[str] = []
    depth = 0
    in_str = False
    escape = False
    cur: list[str] = []
    for ch in arg_str:
        if in_str:
            cur.append(ch)
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == '"':
                in_str = False
            continue
        if ch == '"':
            in_str = True
            cur.append(ch)
        elif ch in "([{<":
            depth += 1
            cur.append(ch)
        elif ch in ")]}>":
            depth = max(0, depth - 1)
            cur.append(ch)
        elif ch == "," and depth == 0:
            args.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    tail = "".join(cur).strip()
    if tail:
        args.append(tail)
    return args


def has_parent_argument(ctor_expr: str) -> bool:
    """Return True if a known Qt widget constructor or helper clearly includes a parent widget."""
    m = re.match(r"new\s+([A-Za-z0-9_:]+)\s*(?:\((.*)\))?$", ctor_expr.strip())
    if m:
        cls = m.group(1).split("::")[-1]
        raw_args = (m.group(2) or "").strip()
        if not raw_args:
            return False
        args = split_top_level_args(raw_args)
        # Qt containers/pickers whose 1st arg is parent
        if cls in {
            "QWidget", "QFrame", "QScrollArea", "QStackedWidget", "QTabWidget",
            "QTreeView", "QTableView", "QListView", "QTextEdit", "QPlainTextEdit",
            "Select", "ContextSelect", "TextInput", "MultiLineInput", "OverflowStrip",
            "SqlEditor", "ObjectGrid", "ObjectTree",
        }:
            return len(args) >= 1 and args[0] not in {"nullptr", "0"}
        # Qt controls whose 2nd arg is parent (text, parent), or 1st arg when called as (parent)
        if cls in {"QLabel", "QCheckBox", "CheckBox", "QPushButton", "PushButton", "QToolButton", "QRadioButton", "QGroupBox"}:
            if len(args) == 1 and args[0] in {"this", "parent"}:
                return True
            return len(args) >= 2 and args[1] not in {"nullptr", "0"}
        # Button(text, objectName, icon, parent)
        if cls == "Button":
            return len(args) >= 4 and args[3] not in {"nullptr", "0"}
        # QSplitter(orientation, parent)
        if cls == "QSplitter":
            return len(args) >= 2 and args[1] not in {"nullptr", "0"}
        # Unknown class: conservatively assume parented only if last arg is this/parent
        return args[-1] in {"this", "parent"}

    # Helper functions like button(...), makeButton(...), label(...), field(...)
    hm = re.match(r"([A-Za-z_][A-Za-z0-9_]*)\s*\((.*)\)$", ctor_expr.strip())
    if hm:
        fn = hm.group(1)
        args = split_top_level_args(hm.group(2))
        if fn in {"button", "makeButton", "label", "field", "iconButton", "makeBadgeLabel"}:
            return bool(args) and args[-1] in {"this", "parent"}
        if args and args[-1] in {"this", "parent"}:
            return True
        return False

    return True


def find_construction(lines_clean: list[str], var: str, idx: int) -> str | None:
    assign_re = re.compile(
        rf"(?:^|[;\s{{])\s*(?:(?:auto|const\s+auto|[A-Za-z_][A-Za-z0-9_:]*)\s*\*?\s*)?"
        rf"{re.escape(var)}\s*=\s*(?:[A-Za-z_][A-Za-z0-9_]*\s*=\s*)?((?:new\s+[^;]+)|(?:[A-Za-z_][A-Za-z0-9_]*\s*\([^;]*\)))\s*;"
    )
    start = max(0, idx - 25)
    for k in range(idx, start - 1, -1):
        for m in assign_re.finditer(lines_clean[k]):
            return m.group(1).strip()
        # Handle multi-line assignments ending with ';' on a later line
        line = lines_clean[k]
        if re.search(rf"\b{re.escape(var)}\s*=", line) and "==" not in line:
            joined = line
            j = k
            while ";" not in joined and j + 1 < min(len(lines_clean), idx + 1):
                j += 1
                joined += " " + lines_clean[j].strip()
            for m in assign_re.finditer(joined):
                return m.group(1).strip()
    return None


def find_layout_for_widget(lines_clean: list[str], var: str, idx: int) -> tuple[str, int] | None:
    pat = re.compile(LAYOUT_ATTACH_RE_TEMPLATE.format(var=re.escape(var)))
    start = max(0, idx - 12)
    end = min(len(lines_clean), idx + 13)
    for k in range(start, end):
        m = pat.search(lines_clean[k])
        if m:
            return m.group(1), k
    return None


def is_layout_parentless_at(lines_clean: list[str], layout_var: str, idx: int) -> bool:
    """Return True if layout_var was constructed without a parent widget and not yet addLayout'd."""
    start = max(0, idx - 40)
    ctor_line = -1
    for k in range(idx, start - 1, -1):
        if re.search(
            rf"\b{re.escape(layout_var)}\s*=\s*(?:[A-Za-z_][A-Za-z0-9_]*\s*=\s*)?"
            rf"new\s+Q(?:HBox|VBox|Grid|Form)Layout\s*(?:;|\(\s*\))",
            lines_clean[k],
        ):
            ctor_line = k
            break
    if ctor_line == -1:
        return False
    for k in range(ctor_line, idx + 1):
        if re.search(rf"\baddLayout\s*\(\s*{re.escape(layout_var)}\b", lines_clean[k]):
            return False
    return True


def check_file(path: Path) -> list[str]:
    rel = path.relative_to(ROOT).as_posix()
    raw_lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    clean_lines = [strip_comments_keep_strings(l) for l in raw_lines]
    file_has_style_popup_list = any("stylePopupList" in cl for cl in clean_lines)
    violations: list[str] = []

    for i, (raw, clean) in enumerate(zip(raw_lines, clean_lines)):
        if ALLOW_MARKER in raw:
            continue

        # Check 4: Popup double-border prevention
        if rel not in RAW_COMBOBOX_ALLOWED_FILES and RAW_COMBOBOX_RE.search(clean):
            violations.append(
                f"{rel}:{i + 1}: raw 'new QComboBox' outside select.cpp "
                f"(use quesail::ui::Select so dropdown popup gets unified single border)"
            )
        if not file_has_style_popup_list and COMPLETER_RE.search(clean):
            violations.append(
                f"{rel}:{i + 1}: QCompleter used without stylePopupList in file "
                f"(call quesail::ui::stylePopupList(*completer->popup()) or add '// {ALLOW_MARKER} <reason>')"
            )
        if rel not in RAW_POPUP_ALLOWED_FILES and RAW_POPUP_RE.search(clean):
            violations.append(
                f"{rel}:{i + 1}: raw top-level Qt::Popup/Qt::ToolTip widget "
                f"(inherit quesail::ui::PopupSurface instead or add '// {ALLOW_MARKER} <reason>')"
            )

        # Check 2: Disallowed WA_TranslucentBackground / WA_NativeWindow
        if rel not in TRANSLUCENT_ALLOWED_FILES:
            m = WA_ATTR_RE.search(clean)
            if m:
                violations.append(
                    f"{rel}:{i + 1}: Qt::{m.group(1)} outside popup_surface.hpp "
                    f"(use Qt::WA_NoSystemBackground for child overlays or add '// {ALLOW_MARKER} <reason>')"
                )

        # Check 3: Direct winId() / effectiveWinId() / createWinId() calls
        if rel not in WINID_ALLOWED_FILES:
            m = WINID_RE.search(clean)
            if m:
                violations.append(
                    f"{rel}:{i + 1}: direct native window handle call '{m.group(0).strip()}' "
                    f"(route via context_menu_mac.mm / window_appearance.cpp or add '// {ALLOW_MARKER} <reason>')"
                )

        # Check 1: Parentless setVisible(non-false) before addWidget / addLayout
        for m in SET_VISIBLE_RE.finditer(clean):
            var = m.group(1)
            arg = m.group(2).strip()
            if arg in {"false", "0"}:
                continue
            ctor = find_construction(clean_lines, var, i)
            if ctor is None:
                continue
            if has_parent_argument(ctor):
                continue

            # Check if var is added to a layout AFTER this setVisible() call
            same_after = clean[m.end() :]
            after_add = bool(re.search(rf"\b(?:addWidget|insertWidget)\s*\([^;]*\b{re.escape(var)}\b", same_after))
            add_line = i if after_add else -1
            layout_name = None
            if after_add:
                lm = re.search(rf"\b([A-Za-z_][A-Za-z0-9_]*)\s*->\s*(?:addWidget|insertWidget)\s*\([^;]*\b{re.escape(var)}\b", same_after)
                layout_name = lm.group(1) if lm else None
            else:
                for k in range(i + 1, min(len(clean_lines), i + 13)):
                    if re.search(rf"\b{re.escape(var)}\s*=(?!=)", clean_lines[k]):
                        break
                    lm = re.search(rf"\b([A-Za-z_][A-Za-z0-9_]*)\s*->\s*(?:addWidget|insertWidget)\s*\([^;]*\b{re.escape(var)}\b", clean_lines[k])
                    if lm:
                        add_line = k
                        layout_name = lm.group(1)
                        break

            if add_line != -1:
                violations.append(
                    f"{rel}:{i + 1}: parentless '{var}->setVisible({arg})' called before "
                    f"addWidget at line {add_line + 1} (reparent or attach layout first)"
                )
                continue

            # Also flag if already added to a local layout that has not been attached to a widget yet
            prev_add = find_layout_for_widget(clean_lines, var, i)
            if prev_add is not None:
                lay_var, lay_add_line = prev_add
                if lay_add_line <= i and is_layout_parentless_at(clean_lines, lay_var, i):
                    violations.append(
                        f"{rel}:{i + 1}: '{var}->setVisible({arg})' called while layout '{lay_var}' "
                        f"is not yet attached to a parent widget"
                    )

    return violations


def collect_target_files(args: argparse.Namespace) -> list[Path]:
    if args.all:
        paths: list[Path] = []
        for pattern in ("apps/desktop/*.hpp", "apps/desktop/*.cpp", "apps/desktop/*.mm"):
            paths.extend(Path(f) for f in glob.glob(str(ROOT / pattern)))
        return sorted(set(paths))

    cmd = ["git", "-C", str(ROOT), "diff", "--name-only"]
    if args.staged:
        cmd.append("--cached")
    elif args.diff:
        cmd.append(args.diff)
    res = subprocess.run(cmd, capture_output=True, text=True, check=False)
    paths = []
    for raw in res.stdout.splitlines():
        raw = raw.strip()
        if raw.startswith("apps/desktop/") and raw.endswith((".hpp", ".cpp", ".mm")):
            p = ROOT / raw
            if p.is_file():
                paths.append(p)
    return sorted(set(paths))


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Check desktop Qt code for native child window and IOSurface anti-patterns."
    )
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--all", action="store_true", help="Scan all files in apps/desktop/")
    mode.add_argument("--staged", action="store_true", help="Scan staged files in apps/desktop/")
    mode.add_argument("--diff", nargs="?", const="HEAD", default=None, help="Scan git diff files in apps/desktop/")
    args = parser.parse_args()
    if not (args.all or args.staged or args.diff is not None):
        args.all = True

    files = collect_target_files(args)
    all_violations: list[str] = []
    for path in files:
        all_violations.extend(check_file(path))

    if all_violations:
        for item in all_violations:
            print(f"ERROR: {item}", file=sys.stderr)
        print(
            f"Qt native child window check failed ({len(all_violations)} violation(s)).",
            file=sys.stderr,
        )
        return 1

    print(f"Qt native child window check passed ({len(files)} file(s) inspected, 0 violations).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
