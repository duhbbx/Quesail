# Quesail 多语言国际化开发指南 (i18n Guide)

Quesail 采用**全量源码覆盖的三层多语言架构**：运行时零侵入全局控件翻译 + 动态 `.arg()` 模板包装 + 按“语言 × 13 功能模块”拆分的 JSON 资源包。外部 AI 可以直接针对单个语种的单个模块 JSON 进行翻译，无需修改任何 C++ 代码。

## 1. 支持语言

内置支持 8 种语言（`quesail::supportedUiLanguages()`）：

| `locale` | 枚举值 | 显示名称 | 说明 |
|---|---|---|---|
| `zh_CN` | `UiLanguage::ZhCn` | 简体中文 | 基准语言（Source Key） |
| `zh_TW` | `UiLanguage::ZhTw` | 繁體中文 | 预置核心词条 + 全量待译键 |
| `en_US` | `UiLanguage::EnUs` | English | 预置 240+ 核心词条 + 全量待译键 |
| `fr_FR` | `UiLanguage::FrFr` | Français | 框架 + 核心菜单/按钮预置 + 全量待译键 |
| `de_DE` | `UiLanguage::DeDe` | Deutsch | 框架 + 核心菜单/按钮预置 + 全量待译键 |
| `ja_JP` | `UiLanguage::JaJp` | 日本語 | 框架 + 核心菜单/按钮预置 + 全量待译键 |
| `ko_KR` | `UiLanguage::KoKr` | 한국어 | 框架 + 核心菜单/按钮预置 + 全量待译键 |
| `es_ES` | `UiLanguage::EsEs` | Español | 框架 + 核心菜单/按钮预置 + 全量待译键 |

## 2. 13 个功能模块与目录结构

全量抽取后共包含约 2.1 万条唯一简体中文文案，按所属功能拆分为 13 个模块（源码使用 `resources/i18n/<locale>/<module>.json` 维护，构建时由 `scripts/compile-i18n-packs.py` 编译为按序索引的 `zlib` 压缩包 `resources -> build/i18n/<locale>.qi18n`）。

| 模块 ID | 适用范围 | 说明 |
|---|---|---|
| `common` | 桌面通用 | 通用按钮、状态提示、对话框操作、任务中心、外观/语言名 |
| `menu` | 桌面框架 | 主窗口、顶部菜单栏、连接树导航、快速跳转、工作区标签、帮助 |
| `connection` | 连接管理 | 连接配置、SSH/SSL、账号权限、命名空间、云密钥库 |
| `query` | 查询工作台 | SQL 编辑器、查询执行、结果网格、调试、片段、历史与分析视图 |
| `preferences` | 首选项与配置 | 设置、SQL 格式化、快捷键、驱动管理、更新与内存监控 |
| `table_design` | 表与对象设计 | 表设计器、对象管理、源码编辑、ER 建模与 OLAP 设计器 |
| `migration` | 跨库迁移界面 | 跨库迁移、评估向导、结构比对、数据比对界面 |
| `ai_assistant` | AI 助手界面 | AI 助手、模型配置与 MCP 智能体面板 |
| `tools` | 企业工具界面 | BI 看板、监控、文件分析、自动化、脱敏、Git、同步、插件、运维 |
| `core_common` | 核心通用 | 核心错误、连接存储、凭证、元数据与对象模型 |
| `core_migration` | 核心迁移 | 迁移引擎、IR 转换、评估校验、对比与编排任务 |
| `core_query` | 核心查询 | 查询服务、SQL 安全分析、结果编辑与方言脚本辅助 |
| `core_tools` | 核心工具 | BI、监控、脱敏、同步、自动化、插件与基础设施后端文案 |

目录组织（源码维护拆分 JSON，构建产物按语种编译为 `build/i18n/<locale>.qi18n` 并随桌面端分发；`i18n_meta.qrc` 仅内置极小的 `modules.json` / `schema.json` 元数据，同时支持外部 `<dataDir>/i18n/` 热覆盖）：

```text
resources/i18n/
├── modules.json
├── schema.json
├── i18n_meta.qrc
└── <locale>/
    ├── manifest.json
    ├── common.json
    ├── menu.json
    ├── ...
    └── core_tools.json
```

## 3. 三层运行时国际化机制

1. **全局控件自动翻译器 (`apps/desktop/ui_i18n_filter.cpp`)**：
   - 在 `QApplication` 层拦截 `Polish` 与 `Show` 事件，自动追踪并重译 `QLabel`、`QAbstractButton`、`QGroupBox`、`QMenu`/`QAction`、`QComboBox`、弹窗标题、`QTabWidget`（跳过用户标签页 `WorkspaceTabs`）、`QTableWidget`/`QTreeWidget` 表头，以及输入框的 `placeholderText`；绝不触碰用户输入内容和表格数据单元。
   - 当语言处于默认 `zh_CN` 且控件未经过重译时直接走零开销快速路径。
2. **动态 `.arg()` 模板封装 (`scripts/wrap-i18n-arg.py`)**：
   - 将源码中带占位符的 `QStringLiteral("... %1").arg(...)` 等动态拼接提前封装为 `quesail::trText(QStringLiteral("... %1")).arg(...)`，保证运行时传入控件前已完成模板本地化。
3. **按需加载、切换淘汰与安全回退 (`src/core/i18n.cpp`)**：
   - 启动阶段仅预热当前激活语种（默认 `zh_CN` 零开销不加载任何压缩包）；仅在切换到目标语种时按需解压对应 `<locale>.qi18n` 包，并在切换语种后调用 `evictInactiveUiLanguages(...)` 释放非激活语种内存；任何空字符串 `""` 或缺失词条自动安全回退到 `zh_CN` 原文。

## 4. 抽取与校验脚本（全量不中断 CI 门禁）

`scripts/check-ui-standards.sh` 采用**全量收集模式**：即使前置检查失败，仍会继续跑完所有 6 项检查，并将完整清单（可选写入 `$QUESAIL_I18N_REPORT`）汇总输出，方便一次性定位全部遗漏项：

```bash
# 1. 自动给新增的带中文 .arg(...) 模板包裹 trText（覆盖 apps/desktop、src/core、include/quesail、src/drivers）
python3 scripts/wrap-i18n-arg.py --apply

# 2. 全量抽取更新 13 模块 × 8 语种 JSON（同时覆盖 apps/desktop、src/core、include/quesail、src/drivers 及只读抽取 src/sql、apps/tools；无损保留已有译文；可加 --prune 清理源码已删除的废弃键）
python3 scripts/extract-i18n.py
python3 scripts/extract-i18n.py --prune

# 3. 校验源码是否存在未抽取到 zh_CN 的中文文案（--check 只读校验，列出全部遗漏）
python3 scripts/extract-i18n.py --check

# 4. 校验全部 8 个语言包的键集完整性、%1/%2 占位符、100% 非空覆盖率及非汉字语种中文残留
python3 scripts/check-i18n.py --require-complete --check-cjk-leaks

# 5. 全仓严格检查 drawText/setHtml、HTML 标签内文案、树/表条目、中文 '+' 字符串拼接及增量 diff
#    （确有特殊需要放行的代码行可添加 // i18n-allow: <原因>；严禁在 src/sql/ 或 include/quesail/sql/ 引入 Qt i18n.hpp）
python3 scripts/check-i18n-code.py --diff --all-strict

# 6. 运行完整的 UI / i18n / 主题门禁并生成完整报告
QUESAIL_I18N_REPORT=build/i18n-audit-report.txt bash scripts/check-ui-standards.sh
```

运行时还会通过 `quesail-theme-system-tests` 中的 `enUsRuntimeNoUntranslatedCjk` 用例（Linux CI 以 `QT_QPA_PLATFORM=offscreen` 执行），在切换到 `en_US` 后递归遍历主窗口及核心对话框的菜单、按钮、标签、选项卡、下拉框与表头，收集并报告所有未翻译的中文文本。

## 5. 给其他 AI 的翻译 Prompt 模板

```text
请根据 `resources/i18n/schema.json` 规范，将 `resources/i18n/<locale>/<module>.json` 中所有值为 `""` 的条目翻译为目标语言。
要求：
1. 严禁修改任何 JSON key（即简体中文原文），也不要增删 key。
2. 保留 `locale`、`module`、`version` 元数据不变。
3. 若 key 中包含 `%1`、`%2` 等占位符、`\n` 换行符或快捷键括号，必须在译文中原样保留。
4. 使用数据库/SQL 客户端（Navicat / DataGrip / DBeaver）地道术语，按钮与菜单标题简洁，不要额外添加省略号 `...`。
5. 完成后运行 `python3 scripts/check-i18n.py` 确认全部校验通过。
```
