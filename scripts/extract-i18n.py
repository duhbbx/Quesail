#!/usr/bin/env python3
"""Extract all user-facing Simplified Chinese UI & core strings into 13 modular i18n JSON packs across 8 locales."""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
I18N_DIR = ROOT / "resources" / "i18n"
SCAN_DIRS = [
    ROOT / "apps" / "desktop",
    ROOT / "src" / "core",
    ROOT / "include" / "quesail",
    ROOT / "src" / "drivers",
    ROOT / "src" / "sql",
    ROOT / "apps" / "tools",
]
SKIP_REL_PATHS = {
    "src/core/i18n.cpp",
}
SKIP_REL_PREFIXES: tuple[str, ...] = ()

# Runtime dynamic / i18n-self / test-asserted keys that are not directly
# discovered by scanning production C++ sources outside src/core/i18n.cpp.
PINNED_KEYS: set[str] = {
    # Language display names & test-verified legacy labels
    "简体中文",
    "繁體中文",
    "插件管理",
    " 副本",
    " · MCP 权限",
    "数据文件 ",
    "无法读取候选项，可以直接输入：",
    "读取选项失败，可手动填写。",
    "未完成",
    "正则表达式无效：",
    "连接失败",
    "连接失败：",
    "连接成功",
    # Dynamic prefix/suffix/verb tables used by translateRecursive() in src/core/i18n.cpp
    "批量级联删除",
    "级联删除",
    "强制删除",
    "批量删除",
    "启用",
    "禁用",
    "重命名",
    "设计",
    "添加",
    "删除",
    "新建",
    "编辑",
    " 个分组字段",
    "估计扫描 ",
    " 的全部行。应结合选择率、现有索引及原生执行计划判断是否需要索引；小表或低选择率时全表扫描也可能合理。",
    "。这是本地逻辑模型的候选；没有执行或改写原 SQL。请确认这是否符合预期。",
}


def is_skipped_relpath(rel: str) -> bool:
    return rel in SKIP_REL_PATHS or any(rel.startswith(prefix) for prefix in SKIP_REL_PREFIXES)

LOCALES = [
    ("zh_CN", "简体中文"),
    ("zh_TW", "繁體中文"),
    ("en_US", "English"),
    ("fr_FR", "Français"),
    ("de_DE", "Deutsch"),
    ("ja_JP", "日本語"),
    ("ko_KR", "한국어"),
    ("es_ES", "Español"),
]

MODULES = [
    ("common", "通用按钮、状态提示、对话框操作、任务中心与外观/语言名称"),
    ("menu", "主窗口、顶部菜单栏、连接树导航、快速跳转、工作区标签与帮助"),
    ("connection", "数据库连接配置、SSH/SSL、账号权限、命名空间与云密钥库"),
    ("query", "SQL 编辑器、查询执行、结果网格、调试、片段、历史与分析视图"),
    ("preferences", "首选项、SQL 格式化、快捷键、驱动管理、更新与内存监控"),
    ("table_design", "表结构设计、对象管理、源码编辑、ER 建模与 OLAP 设计器"),
    ("migration", "跨库迁移、源/目标评估、向导、结构对比与数据比对界面"),
    ("ai_assistant", "AI 助手、模型配置与 MCP 智能体面板"),
    ("tools", "BI 看板、监控、文件分析、自动化、脱敏、Git、同步、插件与运维工具"),
    ("core_common", "核心层通用错误、连接存储、凭证、元数据与对象模型"),
    ("core_migration", "核心层迁移引擎、IR 转换、评估校验、对比与编排任务"),
    ("core_query", "核心层查询服务、SQL 安全分析、结果编辑与方言脚本辅助"),
    ("core_tools", "核心层企业工具、监控、脱敏、同步、自动化、插件与基础设施服务"),
]

CJK_RE = re.compile(r"[\u4e00-\u9fff]")
ALLOW_MARKER_RE = re.compile(r"(?://|/\*)\s*i18n-(?:allow|ignore)\s*:")
LOG_OR_PREPROC_RE = re.compile(
    r"(?:^\s*#(?:include|pragma|define|if|ifdef|ifndef|elif|else|endif)\b|\b(?:qDebug|qWarning|qCritical|qInfo|Q_ASSERT|static_assert)\b)"
)
SQL_SAMPLE_RE = re.compile(
    r"^\s*(?:SELECT|INSERT|UPDATE|DELETE|CREATE|ALTER|DROP|WITH|PRAGMA|EXPLAIN|BEGIN|DECLARE)\b.*"
    r"(?:\b(?:FROM|TABLE|INTO|WHERE|VALUES|JOIN|SET|INDEX|VIEW|PROCEDURE|TRIGGER|CASE\s+WHEN|COALESCE|ORDER\s+BY)\b|\bCAST\s*\()",
    re.DOTALL,
)

ESC_MAP = {
    "n": "\n",
    "r": "\r",
    "t": "\t",
    "\\": "\\",
    '"': '"',
    "'": "'",
    "a": "\a",
    "b": "\b",
    "f": "\f",
    "v": "\v",
    "0": "\0",
}


def unescape_cpp_string(inner: str) -> str:
    out: list[str] = []
    i = 0
    n = len(inner)
    while i < n:
        ch = inner[i]
        if ch == "\\" and i + 1 < n:
            nxt = inner[i + 1]
            if nxt in ESC_MAP:
                out.append(ESC_MAP[nxt])
                i += 2
            elif nxt == "u" and i + 5 < n:
                hex_part = inner[i + 2 : i + 6]
                try:
                    out.append(chr(int(hex_part, 16)))
                    i += 6
                    continue
                except ValueError:
                    out.append(nxt)
                    i += 2
            elif nxt == "x":
                j = i + 2
                while j < n and j < i + 6 and inner[j] in "0123456789abcdefABCDEF":
                    j += 1
                if j > i + 2:
                    try:
                        out.append(chr(int(inner[i + 2 : j], 16)))
                        i = j
                        continue
                    except ValueError:
                        pass
                out.append(nxt)
                i += 2
            else:
                out.append(nxt)
                i += 2
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def scan_cpp_string_literals(src: str) -> list[tuple[int, str]]:
    """Return list of (char_offset, unescaped_string) outside comments/raw-strings/chars."""
    results: list[tuple[int, str]] = []
    i = 0
    n = len(src)
    while i < n:
        c = src[i]
        if c == "/" and i + 1 < n and src[i + 1] == "/":
            i += 2
            while i < n and src[i] != "\n":
                i += 1
            continue
        if c == "/" and i + 1 < n and src[i + 1] == "*":
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                i += 1
            i = min(n, i + 2)
            continue
        if c == "'":
            i += 1
            while i < n:
                ch = src[i]
                i += 1
                if ch == "\\":
                    if i < n:
                        i += 1
                elif ch == "'":
                    break
            continue
        if c == "R" and i + 1 < n and src[i + 1] == '"':
            prev = src[i - 1] if i > 0 else " "
            ok_prefix = not (prev.isalnum() or prev == "_") or src[max(0, i - 2) : i] == "u8" or prev in ("u", "U", "L")
            if ok_prefix:
                j = i + 2
                while j < n and src[j] not in ("(", "\n", '"'):
                    j += 1
                if j < n and src[j] == "(":
                    delim = src[i + 2 : j]
                    close_seq = ")" + delim + '"'
                    end_pos = src.find(close_seq, j + 1)
                    if end_pos != -1:
                        i = end_pos + len(close_seq)
                        continue
        if c == '"':
            start = i
            i += 1
            buf: list[str] = []
            while i < n:
                ch = src[i]
                if ch == "\\":
                    if i + 1 < n:
                        buf.append(src[i : i + 2])
                        i += 2
                    else:
                        i += 1
                elif ch == '"':
                    i += 1
                    break
                else:
                    buf.append(ch)
                    i += 1
            results.append((start, "".join(buf)))
            continue
        i += 1

    return results


def scan_cpp_string_literals_merged(src: str) -> list[tuple[int, str]]:
    """Return list of (char_offset, raw_inner) merging adjacent C++ literals separated by whitespace."""
    raw = scan_cpp_string_literals(src)
    if len(raw) < 2:
        return raw

    # Walk with exact literal end spans by re-matching from each recorded start quote.
    merged: list[tuple[int, str]] = []
    cur_pos, cur_buf = raw[0]
    i = 0
    n = len(src)

    def end_quote_offset(start_idx: int) -> int:
        p = start_idx + 1
        while p < n:
            if src[p] == "\\":
                p += 2 if p + 1 < n else 1
            elif src[p] == '"':
                return p + 1
            else:
                p += 1
        return n

    prev_end = end_quote_offset(cur_pos)
    for pos, buf in raw[1:]:
        between = src[prev_end:pos]
        if between.strip() == "":
            cur_buf += buf
            prev_end = end_quote_offset(pos)
        else:
            merged.append((cur_pos, cur_buf))
            cur_pos, cur_buf = pos, buf
            prev_end = end_quote_offset(pos)
    merged.append((cur_pos, cur_buf))
    return merged


def should_include_string(s: str, src: str, pos: int) -> bool:
    if not s or not CJK_RE.search(s):
        return False
    if len(s) > 500:
        return False
    # Ignore pure whitespace + single punctuation, or preprocessor/log lines
    line_start = src.rfind("\n", 0, pos) + 1
    line_end = src.find("\n", pos)
    if line_end == -1:
        line_end = len(src)
    if ALLOW_MARKER_RE.search(src[line_start:line_end]):
        return False
    line_prefix = src[line_start:pos]
    if LOG_OR_PREPROC_RE.search(line_prefix):
        return False
    # Ignore regex patterns and non-UI SQL DDL sample scripts unless clearly sentence-like
    if s.startswith("(?") or s.startswith("^["):
        return False
    if SQL_SAMPLE_RE.match(s) and not any(s.rstrip().endswith(p) for p in ("。", "：", ":", "！", "？")):
        return False
    return True


def classify_module(rel_path: str) -> str:
    name = pathlib.Path(rel_path).name.lower()
    if rel_path.startswith("apps/desktop/"):
        if any(k in name for k in ("data_transfer", "migration_", "import_wizard", "third_party_import", "schema_compare", "data_compare", "quick_backup")):
            return "migration"
        if any(k in name for k in ("ai_assistant", "ai_model", "agent_mcp")):
            return "ai_assistant"
        if any(k in name for k in ("application_settings", "sql_formatting", "keymap_dialog", "driver_manager", "java_launch", "update_dialog", "memory_monitor")):
            return "preferences"
        if any(k in name for k in ("connection_", "mysql_accounts", "server_accounts", "namespace_dialog", "tablespace_dialog", "cloud_secret", "ssh_key_dialog", "kylin_actions")):
            return "connection"
        if any(k in name for k in ("table_", "object_", "objects_", "statement_controller", "source_", "bulk_table", "batch_object", "dependency_graph", "er_", "dictionary_", "olap_designer", "sequence_dialog", "cql_", "db2_mqt", "sqlserver_indexed")):
            return "table_design"
        if any(k in name for k in ("query_", "editor", "sql_text_view", "result_", "data_pane", "debug_", "cell_inspector", "sql_ast", "sql_outline", "estimated_plan", "lineage_plan", "federated_query", "visual_query", "chart_view", "neo4j_graph", "sql_file_dialog", "context_select")):
            return "query"
        if any(k in name for k in ("main_window", "navigation_", "quick_jump", "quick_entr", "workspace_", "application_help", "main.cpp")):
            return "menu"
        if any(k in name for k in ("components", "preferences_widgets", "message_dialog", "hover_details", "export_paths", "task_center", "operation_monitor", "select.", "ui_i18n")):
            return "common"
        return "tools"

    if rel_path.startswith("src/sql/"):
        return "core_query"
    if rel_path.startswith("src/drivers/") or rel_path.startswith("apps/tools/"):
        return "core_common"

    # src/core/ and include/quesail/
    if any(k in name for k in ("migration", "data_transfer", "schema_compare", "data_compare", "third_party_import", "xlsx_codec")):
        return "core_migration"
    if any(k in name for k in ("query", "sql_", "fk_navigation", "data_edit", "statement", "result", "lineage", "federated", "visual_query", "chart", "cql_", "redis_", "document_", "vector_", "object_management", "object_dependencies", "table_actions", "table_design", "source_design", "sequence_design", "package_", "routine", "view", "trigger")):
        return "core_query"
    if any(k in name for k in ("bi_dashboard", "automation", "team_sync", "pii_masking", "git_workspace", "plugin", "k8s", "infra", "mq_ssh", "object_storage", "comm_tools", "server_tools", "db_monitor", "local_file_analytics", "olap", "er_", "keymap", "cloud_auth", "auto_updater", "memory_diagnostics", "ai_", "agent_", "scheduled_jobs", "ssh_")):
        return "core_tools"
    return "core_common"


def load_existing_data() -> tuple[dict[str, str], dict[str, dict[str, str]]]:
    """Return (existing_key -> module, locale -> {key: non_empty_translation})."""
    key_to_module: dict[str, str] = {}
    translations: dict[str, dict[str, str]] = {loc: {} for loc, _ in LOCALES}
    valid_modules = {m for m, _ in MODULES}

    if not I18N_DIR.is_dir():
        return key_to_module, translations

    for loc, _ in LOCALES:
        loc_dir = I18N_DIR / loc
        if not loc_dir.is_dir():
            continue
        for json_file in sorted(loc_dir.glob("*.json")):
            if json_file.name == "manifest.json":
                continue
            mod_name = json_file.stem
            try:
                doc = json.loads(json_file.read_text(encoding="utf-8"))
            except Exception:
                continue
            entries = doc.get("entries", {})
            if not isinstance(entries, dict):
                continue
            for k, v in entries.items():
                if loc == "zh_CN" and mod_name in valid_modules and k not in key_to_module:
                    key_to_module[k] = mod_name
                if isinstance(v, str) and v != "":
                    translations[loc][k] = v
    return key_to_module, translations


def append_report(report_path: str | None, title: str, lines: list[str]) -> None:
    if not report_path:
        return
    p = pathlib.Path(report_path)
    p.parent.mkdir(parents=True, exist_ok=True)
    with p.open("a", encoding="utf-8") as fh:
        fh.write(f"\n=== {title} ===\n")
        for line in lines:
            fh.write(line + "\n")


def theme_pack_names() -> list[tuple[str, str]]:
    """Return (rel_path, theme_name) entries with CJK names from resources/themes/*.json."""
    themes_dir = ROOT / "resources" / "themes"
    results: list[tuple[str, str]] = []
    if not themes_dir.is_dir():
        return results
    for path in sorted(themes_dir.glob("*.json")):
        if path.name == "theme-schema.json":
            continue
        try:
            doc = json.loads(path.read_text(encoding="utf-8"))
        except Exception:
            continue
        name = doc.get("name")
        if isinstance(name, str) and name and CJK_RE.search(name):
            results.append((path.relative_to(ROOT).as_posix(), name))
    return results


def run_check(report_path: str | None) -> int:
    existing_key_module, _ = load_existing_data()
    missing: list[tuple[str, int, str, str]] = []
    seen_missing: set[str] = set()

    for rel, text in theme_pack_names():
        if text not in existing_key_module and text not in seen_missing:
            seen_missing.add(text)
            missing.append((rel, 1, "common", text))

    for scan_dir in SCAN_DIRS:
        for path in sorted(scan_dir.rglob("*.[ch]pp")):
            rel = path.relative_to(ROOT).as_posix()
            if is_skipped_relpath(rel):
                continue
            src = path.read_text(encoding="utf-8", errors="ignore")
            raw_literals = scan_cpp_string_literals_merged(src)
            if not raw_literals:
                continue
            mod = classify_module(rel)
            for pos, raw_inner in raw_literals:
                text = unescape_cpp_string(raw_inner)
                if not should_include_string(text, src, pos):
                    continue
                if text not in existing_key_module and text not in seen_missing:
                    seen_missing.add(text)
                    line = src.count("\n", 0, pos) + 1
                    missing.append((rel, line, mod, text))

    if missing:
        lines = [f"Unextracted CJK strings not in zh_CN packs ({len(missing)}):"]
        for rel, line, mod, text in missing:
            lines.append(f"  {rel}:{line} [{mod}] {text!r}")
        for ln in lines:
            print(ln, file=sys.stderr)
        append_report(report_path, "extract-i18n --check (FAIL)", lines)
        return 1

    msg = f"All CJK UI/core literals are extracted into zh_CN packs ({len(existing_key_module)} keys indexed)."
    print(msg)
    append_report(report_path, "extract-i18n --check (PASS)", [msg])
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--check",
        action="store_true",
        help="Check for CJK literals in source files not yet present in resources/i18n/zh_CN/ without modifying files.",
    )
    parser.add_argument(
        "--prune",
        action="store_true",
        help="Remove orphan keys no longer referenced in scanned C++ sources (preserving PINNED_KEYS).",
    )
    parser.add_argument(
        "--report",
        metavar="PATH",
        help="Append full audit findings to PATH.",
    )
    args = parser.parse_args()

    if args.check:
        return run_check(args.report)

    existing_key_module, existing_translations = load_existing_data()
    module_keys: dict[str, set[str]] = {m: set() for m, _ in MODULES}
    assigned_keys: dict[str, str] = {}

    if args.prune:
        # Preserve only pinned keys that already exist in packs before rescanning source directories.
        for k in PINNED_KEYS:
            if k not in existing_key_module:
                continue
            mod = existing_key_module[k]
            if mod not in module_keys:
                mod = "common"
            module_keys[mod].add(k)
            assigned_keys[k] = mod
    else:
        # 1. Seed existing zh_CN keys in their existing module first (preserves legacy keys & layout)
        for k, mod in existing_key_module.items():
            if mod in module_keys:
                module_keys[mod].add(k)
                assigned_keys[k] = mod

    # 2. Extract from apps/desktop/ first (UI priority), then src/core/, then include/quesail/
    for scan_dir in SCAN_DIRS:
        for path in sorted(scan_dir.rglob("*.[ch]pp")):
            rel = path.relative_to(ROOT).as_posix()
            if is_skipped_relpath(rel):
                continue
            src = path.read_text(encoding="utf-8", errors="ignore")
            raw_literals = scan_cpp_string_literals_merged(src)
            if not raw_literals:
                continue

            mod = classify_module(rel)
            for pos, raw_inner in raw_literals:
                text = unescape_cpp_string(raw_inner)
                if not should_include_string(text, src, pos):
                    continue
                if text not in assigned_keys:
                    assigned_mod = existing_key_module.get(text, mod) if args.prune else mod
                    if assigned_mod not in module_keys:
                        assigned_mod = mod
                    assigned_keys[text] = assigned_mod
                    module_keys[assigned_mod].add(text)

    for _rel, text in theme_pack_names():
        if text not in assigned_keys:
            assigned_mod = existing_key_module.get(text, "common") if args.prune else "common"
            if assigned_mod not in module_keys:
                assigned_mod = "common"
            assigned_keys[text] = assigned_mod
            module_keys[assigned_mod].add(text)

    if args.prune:
        # Retain existing un-parameterized "<prefix>："/"<prefix>" keys whose "%1" counterpart
        # is in source so runtime translateRecursive() Rule C colon-splitting keeps working.
        for k, mod in existing_key_module.items():
            if k in assigned_keys:
                continue
            if (k + "%1") in assigned_keys or (k + " %1") in assigned_keys:
                target_mod = mod if mod in module_keys else "common"
                assigned_keys[k] = target_mod
                module_keys[target_mod].add(k)

    # 3. Write modules.json
    modules_doc = {
        "version": 1,
        "sourceLocale": "zh_CN",
        "modules": [{"id": mid, "description": desc} for mid, desc in MODULES],
    }
    (I18N_DIR / "modules.json").write_text(
        json.dumps(modules_doc, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )

    # 4. Write all 8 locales x 13 modules + manifests
    module_ids = [mid for mid, _ in MODULES]
    qrc_files: list[str] = ["modules.json", "schema.json"]

    for loc, lang_label in LOCALES:
        loc_dir = I18N_DIR / loc
        loc_dir.mkdir(parents=True, exist_ok=True)
        loc_translations = existing_translations.get(loc, {})

        manifest = {
            "locale": loc,
            "language": lang_label,
            "version": 1,
            "modules": module_ids,
        }
        (loc_dir / "manifest.json").write_text(
            json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )
        qrc_files.append(f"{loc}/manifest.json")

        for mid in module_ids:
            keys_sorted = sorted(module_keys[mid])
            entries: dict[str, str] = {}
            for k in keys_sorted:
                if loc == "zh_CN":
                    entries[k] = k
                else:
                    entries[k] = loc_translations.get(k, "")
            pack = {
                "locale": loc,
                "module": mid,
                "version": 1,
                "entries": entries,
            }
            (loc_dir / f"{mid}.json").write_text(
                json.dumps(pack, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            qrc_files.append(f"{loc}/{mid}.json")

    # 5. Regenerate minimal metadata-only i18n_meta.qrc (runtime packs compile to *.qi18n)
    meta_qrc_files = ["modules.json", "schema.json"]
    qrc_lines = ['<!DOCTYPE RCC>', '<RCC version="1.0">', '  <qresource prefix="/i18n">']
    for rel_file in meta_qrc_files:
        qrc_lines.append(f"    <file>{rel_file}</file>")
    qrc_lines.append("  </qresource>")
    qrc_lines.append("</RCC>")
    (I18N_DIR / "i18n_meta.qrc").write_text("\n".join(qrc_lines) + "\n", encoding="utf-8")
    legacy_qrc = I18N_DIR / "i18n.qrc"
    if legacy_qrc.exists():
        legacy_qrc.unlink()

    total = sum(len(v) for v in module_keys.values())
    print(f"Extracted {total} unique keys across {len(MODULES)} modules for {len(LOCALES)} locales:")
    for mid, _ in MODULES:
        print(f"  {mid:<16}: {len(module_keys[mid]):>5} keys")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
