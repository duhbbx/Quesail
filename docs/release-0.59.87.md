# Quesail 0.59.87

## 亮点特性

- **全代码库三层模块化多语言国际化（8 种语言 × 13 模块）**：
  - 搭起 `zh_CN`（基准）、`zh_TW`、`en_US`、`fr_FR`、`de_DE`、`ja_JP`、`ko_KR`、`es_ES` 八语种框架，并通过自动化抽取脚本 `scripts/extract-i18n.py` 将 `apps/desktop/` 与 `src/core/` 中全部 **19,475 条**唯一简体中文文案按 `common`、`menu`、`connection`、`query`、`preferences`、`table_design`、`migration`、`ai_assistant`、`tools`、`core_common`、`core_migration`、`core_query`、`core_tools` 13 个模块拆分为独立 JSON 包（`resources/i18n/<locale>/<module>.json`）。
  - 新增全局 Qt 控件自动翻译器 `quesail::ui::UiAutoTranslator`（`apps/desktop/ui_i18n_filter.cpp`），在保留用户数据与编辑内容不变的前提下自动重译窗口标题、按钮、标签、分页头、表头、下拉框及 `placeholderText`；结合 `scripts/wrap-i18n-arg.py` 统一为 `apps/desktop/` 与 `src/core/` 中 1,705 处动态 `.arg(...)` 拼接接入 `quesail::trText(...)`。
  - 核心加载器改为按语种懒加载，空译文或缺失词条安全回退至 `zh_CN`；桌面端新增 **视图 → 界面语言** 子菜单（含导入语言包、导出翻译模板）与 **首选项 → 常规 → 外观与语言** 下拉设置，支持 `<dataDir>/i18n/` 外部包热覆盖与即时重译。
- **语义化主题架构与多套内置护眼主题**：
  - 将桌面端控件 QSS（`components.hpp`）、首选项（`preferences_widgets.hpp`）、SQL 编辑器/行号栏/语法高亮与诊断配色（`editor.{hpp,cpp}`、`sql_text_view.{hpp,cpp}`）统一抽离为 `quesail::ThemeSpec`（44 UI Token + 33 编辑器 Token），由 JSON 主题包驱动。
  - 新增 **经典深色（`dark`）**、**浅黄护眼（`light-yellow`）**、**浅绿护眼（`light-green`）** 三套完整内置配色（连同 **经典浅色（`light`）** 共四套），支持 **跟随系统（`system`）** 及运行时 **导入主题 JSON / 导出当前主题模板** 与 `<dataDir>/themes/` 外部目录加载。
  - 配套校验脚本 `scripts/check-i18n.py`、`scripts/check-themes.py` 及指南文档 `docs/i18n-guide.md`、`docs/theme-guide.md`。

## 验证说明

- 通过 `python3 scripts/wrap-i18n-arg.py --check`、`python3 scripts/check-i18n.py` 与 `python3 scripts/check-themes.py` 校验全部 8 语种 × 13 模块包（19,475 键）与 4 套内置主题（WCAG AA 对比度均 ≥ 11.9x）。
- 扩展 `quesail-i18n-fk-tests` 与新增 `quesail-theme-system-tests`，验证 8 语种/13 模块懒加载、动态 `.arg()` 翻译、全局控件自动重译及 4 套内置主题与 SQL 编辑器实时切换。
