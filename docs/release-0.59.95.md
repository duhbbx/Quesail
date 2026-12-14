# Quesail 0.59.95

## 修复与改进

- **全局组合文案智能翻译引擎**（[i18n.cpp](file:///Users/a9/Projects/Quesail/src/core/i18n.cpp)）：
  - 在 `quesail::trModuleText()` 未命中精确词条且文本包含中文字符时，新增多层级组合拆解翻译规则（不改动未匹配的用户对象名与数据内容）：
    - 按换行 `\n` 逐行拆解翻译并容错匹配带/不带末尾换行的字典条目（修复 `读取选项失败，可手动填写。\n选项过多，请直接输入名称` 等多行提示/错误）；
    - 按 `·` 分隔符逐段拆解翻译（修复 `编辑数据库 · QuesailDemo`、`QuesailDemo · 属性` 等动态拼接标题）；
    - 按中英文冒号前缀拆解（修复 `无法读取候选项，可以直接输入：选项过多，请直接输入名称` 等“提示：原因”拼接文本）；
    - 支持动作动词前缀 + 对象名词后缀组合拆解（如 `级联删除数据库`、`删除表` 等）。
- **全局 `UiAutoTranslator` 实时拦截增强**（[ui_i18n_filter.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/ui_i18n_filter.cpp)）：
  - 新增 `QEvent::WindowTitleChange` 拦截，实时翻译异步/动态修改的窗口标题；
  - 新增 `QEvent::LayoutRequest` 拦截，对异步更新的 `QLabel` 与按钮文本在绘制前自动完成翻译（遵守 `i18nSkip` 数据跳过标记）；
  - 将 `Show` 整树重译扩展至 `w->isWindow()` 顶层窗口与自定义弹出浮层（覆盖 `ContextSelect` 弹出树）。
- **上下文下拉、属性页与右键菜单翻译补全**（[query_context_controller.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/query_context_controller.cpp)、[object_dialogs.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/object_dialogs.cpp)、[objects_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/objects_pane.cpp)、[navigation_actions.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/navigation_actions.cpp)）：
  - 补全 `ContextSelect` 默认项（「默认数据库」「同数据库」「默认 Schema」）与提示的 `trText`；
  - 为 `Database Properties` 等属性对话框与对象检视器表格的属性键名、对象类型值补齐 `trText` 并跳过用户数据列；
  - 为导航树右键菜单「级联删除…」「删除…」动作应用 `trText`。
- **提交前秘密防护与忽略清单**：
  - 完善 `.gitignore`，屏蔽私钥、`.env`、`*.dmp` / `*.crash`、本地凭据 JSON 与 JUnit 测试 XML。
  - 新增 [check-staged-secrets.py](file:///Users/a9/Projects/Quesail/scripts/check-staged-secrets.py)（支持 `--staged` 与 `--all`），并接入 `.githooks/pre-commit` 与 CI `ui-standards` / `secret-scan` 任务，拦截私钥头、云端 Token 前缀以及含密码的数据库连接串误提交。
- **分级轮转脱敏日志与原生崩溃转储**：
  - 新增 [app_logger.hpp](file:///Users/a9/Projects/Quesail/include/quesail/app_logger.hpp) 与 [app_logger.cpp](file:///Users/a9/Projects/Quesail/src/core/app_logger.cpp)（兼容 C++17 / Qt 5.15 及 C++20 / Qt 6），提供 `DEBUG` / `INFO` / `WARN` / `ERROR` 分级（支持 `QUESAIL_LOG_LEVEL` 环境变量及运行期动态调整）、按大小轮转（`quesail.log.1`..`quesail.log.5`）、目录与日志文件仅当前用户可读写（POSIX `0700`/`0600`）以及连接串密码 / `password=` / `Bearer` 自动脱敏为 `[redacted]`。
  - 在 [main.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main.cpp) 启动流程接入 `<data-dir>/logs/quesail.log` 与原生崩溃报告处理器（POSIX `SIGSEGV`/`SIGABRT`/`SIGFPE`/`SIGILL`/`SIGBUS` 栈回溯 + Windows `SetUnhandledExceptionFilter`，统一写入 `<data-dir>/logs/crash-report.log`）。
- **安全、参数化查询与集成测试**：
  - 新增 [security_logging_test.cpp](file:///Users/a9/Projects/Quesail/tests/security_logging_test.cpp)（`quesail-security-logging`），覆盖错误/日志密码脱敏、`0600` 权限检查、运行期日志级别与轮转、`:username` 参数化查询防 SQL 注入、SQLite `SELECT 1` / `COMMIT` / `ROLLBACK`、清单解析，以及基于 `QUESAIL_CI_PG_*` / `QUESAIL_CI_MYSQL_*` 的 PostgreSQL / MySQL 实时容器集成测试。
- **CI 静态分析、ASan/UBSan、JUnit XML 与 Tag 自动发布**：
  - 新增 [quality-security.yml](file:///Users/a9/Projects/Quesail/.github/workflows/quality-security.yml)（密钥扫描、`cppcheck` 静态分析、Linux ASan+UBSan 构建测试、PostgreSQL 16 + MySQL 8.0 服务容器 + `unixODBC`/`odbc-postgresql` 实时集成测试与 JUnit XML 产物）。
  - 新增 [release.yml](file:///Users/a9/Projects/Quesail/.github/workflows/release.yml) 与 [generate-release-manifest.py](file:///Users/a9/Projects/Quesail/scripts/generate-release-manifest.py)：推送 `vX.Y.Z` tag 时先校验版本与发布说明并通过 [build.yml](file:///Users/a9/Projects/Quesail/.github/workflows/build.yml) 全平台构建与测试门禁，再生成全产物 `.sha256`、`SHA256SUMS.txt` 与 `quesail-release-manifest.json` 并创建 Release。
- **Qt LGPL v3 合规声明与发布文档**：
  - 更新 [NOTICE](file:///Users/a9/Projects/Quesail/NOTICE) 增加 Qt 动态链接 LGPL v3 合规声明与官方源码获取说明；新增 [release-checklist.md](file:///Users/a9/Projects/Quesail/docs/release-checklist.md)，并在 [README.md](file:///Users/a9/Projects/Quesail/README.md)、[README.zh-CN.md](file:///Users/a9/Projects/Quesail/README.zh-CN.md) 与 [BUILDING.md](file:///Users/a9/Projects/Quesail/BUILDING.md) 补充前置依赖与已知限制。
- **版本**：升级至 **0.59.95**。

## 验证说明

- 通过 `python3 scripts/check-staged-secrets.py --staged` 与 `bash scripts/check-ui-standards.sh`（8 语种 19,481 键 100.0% 覆盖、4 套主题对比度通过、0 违规）。
- 本地 CTest 验证通过 `quesail-i18n-fk`、`quesail-theme-system`、`quesail-menu-indicator`、`quesail-script-p0-p1`、`quesail-migration-agent`、`quesail-mysql-auth` 与 `quesail-security-logging`（7/7 通过并产出 `build/test-results.xml`）。

## 未测试边界 / Known Untested Boundaries

- **未在本地实连运行的外部服务**：`liveDatabaseIntegrationFromEnv` 中真实 PostgreSQL / MySQL 容器用例与 `odbcinst -q -d` / ASan+UBSan / `cppcheck` 留待 GitHub Actions Linux Runner（`.github/workflows/quality-security.yml`）上执行验证，本地已完成全部离线用例与构建验证。
- **未在本地实机验收的操作系统目标**：Windows 7/8/10/11、Linux DEB/RPM/Arch 包与统信/麒麟/HarmonyOS 产物依赖各自平台 Runner / 目标机完成验收；本地实际打包、替换安装并验证运行的目标为 macOS Arm64。
- **不适用说明**：Quesail 采用原生 C/C++ 客户端库及 JDBC 桥接连接数据库，不使用 Qt `QSqlDatabase` / `sqldrivers`（如 `qsqlmysql.dll`）插件机制。
