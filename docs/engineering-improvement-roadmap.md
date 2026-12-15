# Quesail 工程架构与质量改进路线图

针对当前仓库规模（约 60.2 万行主代码 + 14.9 万行测试，覆盖 102+ 数据源、SSH 运维、对象存储、K8s 与 AI 工作区）及现阶段工程痛点，制定以下 5 个阶段的渐进式改进路线。每个阶段均带明确的代码落点与验证门禁，逐阶段推进并更新状态。

---

## Phase 1 · 仓库收敛、主干同步与本地防线

**目标**：消除本地/远端版本分叉与泄漏风险，严格对齐 [`docs/release-process.md`](release-process.md) 的 `Cadence A`（主干保持 `X.Y.0-dev`）。

- [x] 将本地未提交功能（结果集底部工具栏与内联连续编辑、macOS SSH 私钥发现与多语言修正、SSH 运维 13 个功能彻底拆分、深色主题标签栏底条修复）变基同步到 `origin/main`（`0.61.0-dev`），清理冗余的碎片 `release-*.md` 与版本碰撞。
- [x] 新增 [`scripts/check-qt5-compat.py`](../scripts/check-qt5-compat.py) 静态检查并接入 [`scripts/check-ui-standards.sh`](../scripts/check-ui-standards.sh) `[7/7]`，在本地拦截 `QByteArrayView`、`QAnyStringView`、`QVariant::typeId()`、`std::erase_if`、`QRegularExpression::AnchoredMatchOption`、`QTimeZone::utc()/UTC` 等未受 `#if QT_VERSION >= QT_VERSION_CHECK(6, ...)` 保护的回归写法，避免推上 CI 才在 `QUESAIL_WIN7`（Qt 5.15 / C++17 MinGW）报错。
- [x] 建立版本受控的本地提交门禁 [`.githooks/pre-commit`](../.githooks/pre-commit) 与安装脚本 [`scripts/install-git-hooks.sh`](../scripts/install-git-hooks.sh)：提交前自动拦截 `local-vms.md`、`*.pem`/`*.key`/`secrets.json`/`.env*`，运行 `check-staged-secrets.py` 与 `check-qt5-compat.py --staged`。
- [x] **仓库枝叶盘点与清理**：已完成两轮安全盘点与清理（累计归档备份后清理 `188` 个冗余/等价历史本地分支，剩余 `63` 个分支中 `54` 个未合并历史分支及 `8` 个含未提交改动的 worktree 均保留原文并记录在案），并已于 `/Users/a9/Library/Caches/quesail-builds/branch-archive-20261215.bundle` 保存离线分支镜像备份。

**验证门槛**：`bash scripts/check-ui-standards.sh`（7/7 通过）、`python3 scripts/check-staged-secrets.py --all` 通过、`quesail-infra-connections-tests` / `quesail-theme-system-tests` / `quesail-ui-tests` / `quesail-workbench-regression-tests` 目标用例全绿。

---

## Phase 2 · 构建加速与模块化拆分基础

**目标**：显著缩短 C++ 增量编译与测试链接耗时，为后续大文件重构解除“改一个头文件全量重编”的阻力。

- [x] **启用预编译头（PCH）与按域拆库**（[`CMakeLists.txt`](../CMakeLists.txt)）：
  - 为 `quesail_core`、`quesail_desktop` 开启轻量、只含稳定 STL / Qt 高频头的 `target_precompile_headers`（显式兼容 `QUESAIL_WIN7` / MSVC）。
  - 将当前 267 个文件的单体 `quesail_desktop` 拆分为 `quesail_desktop_ui`（基础控件、主题、i18n）、`quesail_desktop_editor`（编辑器、结果模型、SQL 工具与图表）、`quesail_desktop_infra`（SSH/SFTP/端口转发/ServerOps/对象存储/K8s/Redis）、`quesail_desktop_transfer`（导入/迁移/比对/分析）、`quesail_desktop_design`（表设计/账号/作业/监控/ER 画布）与 `quesail_desktop`（外壳控制器、`MainWindow`、导航树与工作区集成）。
- [x] **拆分巨型测试套**：将 18,000+ 行的 [`tests/ui_test.cpp`](../tests/ui_test.cpp) 与 [`tests/workbench_regression_test.cpp`](../tests/workbench_regression_test.cpp) 各按 4 个并行 `.cpp` 翻译单元拆开并接入 PCH，并行编译且各自独立回归。

**验证门槛**：全量构建与 macOS/Linux/Win7 构建通过；改动单一 UI 模块后的增量重编时间显著下降且 CTest 数量与覆盖率不降。

---

## Phase 3 · 桌面响应性与 SSH 运维深度打磨

**目标**：消除 GUI 线程残留阻塞调用，把已拆分独立的 SSH 功能从“每次建连执行单条脚本”升级为低延迟、可操作的运维工作台。

- [x] **SSH 会话池化与持久化复用**：新增线程安全的 `SshSessionPool`（按主机配置键维护带心跳保活、空闲超时回收和取消隔离的工作线程 SSH 会话），避免 `ServerOpsPane`（[`apps/desktop/server_ops_pane.cpp`](../apps/desktop/server_ops_pane.cpp)）每次刷新或切换动作都重新握手连接。
- [x] **彻底清理 GUI 线程同步等待与嵌套事件循环**：
  - 消除 [`apps/desktop/infra_browser_pane.cpp`](../apps/desktop/infra_browser_pane.cpp)、[`apps/desktop/quick_backup.cpp`](../apps/desktop/quick_backup.cpp)、[`apps/desktop/driver_manager_pane.cpp`](../apps/desktop/driver_manager_pane.cpp)、[`apps/desktop/agent_mcp_settings.cpp`](../apps/desktop/agent_mcp_settings.cpp) 中在主线程调用 `QProcess::waitForFinished(...)` 的路径，改为信号异步驱动。
  - 将 [`apps/desktop/workspace_session_store.cpp`](../apps/desktop/workspace_session_store.cpp) 和 [`apps/desktop/connection_transfer.cpp`](../apps/desktop/connection_transfer.cpp) 中的阻塞式 `QEventLoop` 替换为显式异步状态或关窗收尾队列，消除重入风险。
- [x] **深化独立 SSH 子视图功能**：为「DNS 配置」「防火墙管理」「Python 环境」「系统更新」「进程监控」「文件搜索」补充结构化解析表格/筛选栏、常见发行版（Debian/Ubuntu、RHEL/Rocky/Fedora、Arch、macOS）自适应探测以及安全的显式权限/确认操作提示（不自动保存任何 sudo 密码）。

**验证门槛**：无新增或残留 `waitForFinished` 阻塞主线程；SSH 复用会话断线重连与取消测试通过；`UiTest`、`InfraConnectionsTest` 与主题测试全绿。

---

## Phase 4 · 核心巨石文件重构与驱动策略抽象

**目标**：降低高变更密度核心文件（5,000–12,000+ 行）的圈复杂度，用清晰的数据表/策略接口替代散落的长串 `if (driver == ...)` 特判。

- [x] **抽离数据编辑方言策略**：拆解 6,150 行的 [`src/core/data_edit.cpp`](../src/core/data_edit.cpp)，抽离统一的 `DataEditDialectPolicy`（描述行锁后缀、主键可更新性、默认值语法支持、CQL/Warehouse 特例与值等价比较规则），将方言分支收口到注册表。
- [x] **拆分桌面巨石控制器与传输向导**：
  - 按工作区协调（标签调度、后台作业、菜单分发、会话恢复）拆解 5,322 行的 [`apps/desktop/main_window.cpp`](../apps/desktop/main_window.cpp)。
  - 按“导入向导 / 导出管线 / 结构同步 / 数据比对”拆解 11,763 行的 [`apps/desktop/data_transfer_pane.cpp`](../apps/desktop/data_transfer_pane.cpp) 与 9,870 行的 [`src/core/migration_engine.cpp`](../src/core/migration_engine.cpp)。
- [x] **模块化 SQL 编译器超大单元**：逐步把 12,000+ 行的 [`src/sql/compiler/model.cpp`](../src/sql/compiler/model.cpp)、[`completion.cpp`](../src/sql/compiler/completion.cpp)、[`printer.cpp`](../src/sql/compiler/printer.cpp) 与 [`routine.cpp`](../src/sql/compiler/routine.cpp) 按子句/职责拆出内部实现文件，保持 `include/quesail/sql/` 独立于 UI。

**验证门槛**：重构前后行为零变化，62 项及以上 CTest（含 SQL compiler/completion/conversion/migration_agent/core）全绿。

---

## Phase 5 · 资源瘦身与重点数据源真实实例深化

**目标**：控制安装包体积与国际化维护成本，集中精力把高频核心数据库和专用 NoSQL 工作区做深做透。

- [x] **i18n 资源包治理与按需加载**：审计并无损裁剪 [`resources/i18n/`](../resources/i18n) 废弃词条（22,512 -> 21,462 key × 8 语言，源码 JSON 从 18.14 MiB 降至 17 MiB）；通过 [`scripts/compile-i18n-packs.py`](../scripts/compile-i18n-packs.py) 编译按序索引的 `zlib` 压缩包（`build/i18n/*.qi18n` 共 2.5 MiB），内嵌 QRC 资源目标 `qrc_i18n_meta.cpp.o` 由 4.5 MB 降至 5.6 KB；启动仅预热激活语言并在 [`src/core/i18n.cpp`](../src/core/i18n.cpp) 中实现切换语言后淘汰非激活语言包内存（`evictInactiveUiLanguages()`）。
- [x] **重点数据源深度回归闭环**：在保留现有 102+ 入口基础上，收敛研发重心，构建 [`tests/priority_datasources_regression_test.cpp`](../tests/priority_datasources_regression_test.cpp)（`quesail-priority-datasources`）、[`scripts/run-priority-live-regression.py`](../scripts/run-priority-live-regression.py) 与 [`docs/priority-datasources-regression.md`](priority-datasources-regression.md)，覆盖高使用率 11 类数据源（PostgreSQL / MySQL / Oracle / SQL Server / 达梦 / 金仓 / OceanBase / ClickHouse / Redis / Elasticsearch / Kafka）在异常中断与会话恢复、大结果集行上限、LOB 截断、64 位整数与 Unicode 编码、只读/权限边界上的确定性环回与环境变量受控真实容器回归测试；同时修正 [`tests/workbench_regression_test.cpp`](../tests/workbench_regression_test.cpp) 与 [`tests/ui_test_part4.cpp`](../tests/ui_test_part4.cpp) 以对齐 per-tab 结果页和空行格式化规则。

**验证门槛**：`check-ui-standards.sh` 全项通过、安装包体积明显回落、重点驱动真机/容器回归清单持续绿灯。
