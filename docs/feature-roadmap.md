# Quesail 高价值缺失功能评估与演进路线图

本文基于 Quesail `0.59.37` 代码库与文档基线的实际核查结果，梳理项目当前**尚未具备但对用户价值最高、最能形成产品竞争力的缺失功能**，按照 **P0 → P1 → P2 → P3** 四个优先级给出规划、技术落地依托与验收标准。

> 本文聚焦“**尚未具备或仅停留在原型/局部入口的新增高价值能力**”，与现有专项文档互补：
> - 既有工作台清单与细节补充见 [工作台功能路线图](workbench-roadmap.md)
> - 102+ 入口驱动覆盖与协议矩阵见 [驱动接入路线图](product-roadmap.md) 与 [数据库驱动验收](native-driver-validation.md)
> - 30 款关系型库对象目录核查见 [数据库对象支持与代码核查矩阵](database-object-support-matrix.md)
> - SSH、Redis、表设计、方言进度见 [SSH 工作区路线图](ssh-roadmap.md)、[Redis 工作台路线图](redis-roadmap.md)、[表设计接入进度](table-design-progress.md) 与 [SQL 方言接入进度](sql-dialect-progress.md)
> - 现代数据库高阶能力、竞品付费逻辑、SSH 企业网络细节与 DevOps 边界调研见 [企业级能力与商业化定位调研](enterprise-capabilities-and-commercial-positioning.md)

---

## 一、现状基线（`0.59.37` 已具备能力，避免重复建设）

在评估“缺什么”之前，先明确 Quesail 当前已经具备的扎实底座：

- **广覆盖驱动与运行时**：已覆盖 102+ 可见连接入口 / 111 条配置目录（关系型、国产数据库、数仓分析、文档/缓存/向量/图/时序/消息队列/注册配置），支持独立进程 JDBC Bridge（含多实例共享 JRE 守护进程与连接级 JAR）。
- **独立 C++20 多方言 SQL 编译器与优化器**：覆盖 66+ 方言及兼容模式（词法、语法、AST、IR、方言转换、本地执行计划估算、SQL 格式化、对象注释感知补全与子序列模糊匹配、查询安全影响预检 `query_safety.hpp`）。
- **完备的数据库对象管理与调试**：30 款 MySQL/PostgreSQL/SQL Server 引擎的 P0–P2 全量对象目录与 DDL 管理（`src/core/extended_objects.cpp`）、Oracle/OceanBase/达梦/崖山等程序包与例程、例程调试器、对象依赖有向图、ER 逆向与模型导出（PNG/Markdown/Word/PDF）。
- **AI 与研发运维工作区**：内置 AI 助手（流式响应、上下文勾选、SQL 卡片审阅与受控执行）、MCP 服务与 Agent CLI、多跳 SSH/SFTP、S3 兼容对象存储管理、服务器与集群运维（Systemd/Docker/Nginx/FRP）、通信工具（TCP/Telnet/串口）、内置内存监控与 CPU 火焰图、多实例并发加固。

---

## 二、与开源项目 DBX (`t8y2/dbx`) 的横向功能对比

[DBX (`t8y2/dbx`)](https://github.com/t8y2/dbx) 是架构非常鲜明的开源轻量级跨平台数据库工作台（Rust + Tauri 2 + Vue 3 / CodeMirror 6，核心安装包约 15–25 MB，提供桌面端、Docker 自托管 Web 端、独立 CLI / MCP 与 `.dbxp` 签名插件商店 `t8y2/dbx-store`）。而 Quesail 是纯原生 C++20 + Qt Widgets 架构（零 WebView/Electron），拥有独立的 66+ 方言 C++20 SQL 编译器/优化器与深度 RDBMS 对象管理及例程调试能力。

将 Quesail `0.59.37` 与 DBX 横向对齐，可以清晰区分**必须追平项**、**已持平项（避免误判重复建设）**与 **Quesail 现有领先优势**：

### 1. DBX 已具备但 Quesail 尚缺失 / 待追平的功能（16 个功能域，对应 17 项路线图条目）

| 能力域 | DBX 现况 | Quesail `0.59.37` 现状 | 对应路线图编号 |
| --- | --- | --- | --- |
| 结构与数据比对 | 内置 Schema Diff 与 Data Diff 同步比对 | 仅支持“ER 模型 ↔ 数据库”比对（`er::compare`），缺少库/Schema 直接比对与表数据级比对 | **P0-1**、**P0-2** |
| 跨库数据迁移 | 支持库间结构与数据迁移及批量导入导出 | 仅支持同构单表复制与单库导出，缺少异构跨库迁移向导 | **P0-3** |
| SQL 执行历史 | 自动持久化本地查询执行历史并支持检索复用 | 仅有手动“查询库/片段”与 AI 审计，缺少自动 SQL 执行历史 | **P0-4** |
| Excel (`.xlsx`) 导入导出 | 支持 `.xlsx` 结果导出与数据导入 | `result_export.hpp` 仅支持 CSV/JSON/SQL，`TableAction` 仅支持 `ImportCsv` | **P0-5** |
| 深色模式与多语言国际化 | 原生支持 Dark/Light 模式与中/英等多语言 UI | `components.hpp` 硬编码浅色配色与简体中文文案，无 `QTranslator` 管线 | **P1-1** |
| 三方客户端导入 | 支持从主流工具迁移连接配置 | 仅支持 Quesail 加密归档与 OpenSSH 配置导入 | **P1-2** |
| 连接环境色标与护栏 | 支持生产/测试环境色标区分与只读模式 | 仅 SSH 连接有 `SshEnvironment`，DB 连接缺少全局色标与默认只读解锁机制 | **P1-3** |
| ER 陈氏图与完整 SVG 导出 | 支持表结构 ER 图 + Chen 氏图表示法及画布 SVG 导出 | `er_pane.cpp` 导出 PNG/Markdown/Word/PDF，仅单表模型弹窗支持 SVG，缺完整 ER 画布 SVG 与 Chen 氏图 | **P1-4** |
| 拖拽本地文件 DuckDB 即时预览 | 支持拖入 Parquet/CSV/JSON 直接用内置 DuckDB 预览查询 | 已内置 DuckDB 1.5.4，但缺少拖入即查的零建连文件分析工作区 | **P1-6** |
| 字段级 SQL 血缘分析 | 内置字段/列级血缘（SQL Lineage）可视化 | 优化器已有列来源追踪能力，但缺少可视化血缘图与 UI | **P1-7** |
| SQL 编辑器代码折叠 | 基于 CodeMirror 6 提供语句/块级代码折叠 | `editor.cpp` 缺少基于 AST 的语句/CTE/`BEGIN...END` 代码折叠 | **P1-8** |
| 包管理器分发与极简核心包 | Homebrew Cask / Scoop / Flatpak / npm 一键安装，核心包 ~15–25 MB | 提供 GitHub Releases 安装包，尚未进入 Homebrew/Scoop/Winget/npm 分发，核心包体积偏大 | **P1-9（新增）** |
| 应用内自动更新 | 支持桌面端更新拉取与升级流程 | `application_help.cpp` 仅检查版本并跳转发布页，缺应用内下载校验安装回滚 | **P2-3** |
| Docker 自托管 Web 工作台 | 官方镜像 `t8y2/dbx` 一键起 Web 服务供内网/浏览器团队使用 | 仅提供原生桌面客户端与本地 CLI，缺少自托管浏览器工作台形态 | **P2-6（新增）** |
| K8s 与 LDAP 基础设施工作区 | 通过官方扩展支持 Kubernetes 资源浏览与 LDAP 目录查看 | 已有 S3 对象存储、SSH 服务器运维与通信工具，缺少 K8s 与 LDAP 专属面板 | **P2-7（新增）** |
| 插件 SDK 与签名扩展市场 | `.dbxp` 打包格式、Rust/Go/TS SDK、`@dbx-app/plugin-cli` 与 Ed25519 签名目录 `t8y2/dbx-store` | 规划中（见 `workbench-roadmap.md` P3），尚未落地进程外 IPC ABI 与扩展目录 | **P3-1** |

### 2. 双方已持平的功能（核查确认，不列入缺失清单）

| 能力 | DBX 现况 | Quesail `0.59.37` 已落地实现 |
| --- | --- | --- |
| 多库与中间件覆盖 | 100+ 驱动与消息/注册中间件 | 已覆盖 102+ 入口 / 111 条目录配置（`product-roadmap.md`） |
| AI SQL 助手与 MCP Server | 内置 AI 面板 + `@dbx-app/mcp-server`（分级策略） | 内置 AI 侧栏（流式响应、SQL 审阅卡片、受控执行）+ `quesail-cli mcp` / `serve` 与细粒度授权 |
| 命令行工具（CLI） | `dbx-cli` 终端查询与连接操作 | `quesail-cli`（`agent_cli.cpp`：`query`/`explain`/`execute`/`select`/`ask`/`doctor`/`open`）与独立 `quesail-sql` |
| 网格内联编辑与颜色标记/撤销 | 绿增/黄改/红删高亮 + 单格/单行撤销后批量保存 | `data_pane.cpp` 已实现同等绿（`#e7f4ec`）/黄（`#fff2ce`）/红（`#fbe8e6`）变更标记、还原单元格与撤销删除 |
| SSH 隧道与 SFTP | 内置多认证 SSH 隧道与文件管理 | 完整多跳 SSH 隧道、交互终端分屏与双栏 SFTP（`ssh-roadmap.md` P0–P1） |
| S3 对象存储浏览 | 通过插件提供 S3 浏览 | 已原生内置 OSS/S3/MinIO/七牛云工作区（`object_storage_pane.cpp`） |
| 危险操作保护与凭据存储 | 系统钥匙串存储 + 危险 SQL 二次确认 | OS 钥匙串加密 + `query_safety.hpp` 实时行影响预估与高危确认 |

### 3. Quesail 当前领先 DBX 的核心壁垒

- **纯原生零 WebView 性能与工程可观测性**：C++20 + Qt Widgets 原生渲染（含 Win7 兼容构建、多实例共享 JRE 守护进程），内置**内存监控与 CPU 火焰图**（`memory_monitor_dialog.cpp`）。
- **独立 C++20 多方言 SQL 编译器与优化器**：覆盖 66+ 方言/兼容模式的本地 AST/IR、跨方言转换、本地执行计划估算与基于实库元数据注释的模糊补全，无需连库即可做深度语义诊断。
- **重度 RDBMS 对象管理与程序包生态**：30 款 MySQL/PostgreSQL/SQL Server 引擎 P0–P2 全量对象目录（`extended_objects.cpp`）、Oracle/OceanBase/达梦/崖山程序包并排编辑与编译。
- **原生例程断点调试器**：支持 PostgreSQL、Oracle、openGauss、达梦、崖山、IRIS 的存储过程/函数断点、变量与调用栈调试（`database-debugger.md`）。
- **查询影响行数实时预检与衍生工具链**：执行前静默测算 `UPDATE/DELETE` 影响范围（`query_safety.hpp`）；自带服务器与集群运维（Systemd/Docker/Nginx/FRP）、TCP/Telnet/串口通信调试、Word/PDF 数据字典导出与规则化测试数据生成。

---

## 三、优先级评估模型与总览矩阵

### 评估维度

1. **使用频次与痛点强度**：日常研发、DBA 排障、上下线发版中是否高频卡点。
2. **竞品缺口与迁入门槛**：是否影响 Navicat / DBeaver / DataGrip / DBX 用户迁移到 Quesail。
3. **架构复用杠杆**：能否直接复用 Quesail 现有的 C++ 多方言 SQL 编译器、异步任务中心和有界结果模型形成降维优势。
4. **工程约束一致性**：严守工作线程隔离、有界内存/行数、不落盘明文密码、无占位符假按钮等核心架构原则。

### 25 项高价值缺失功能总览

| 编号 | 功能名称 | 优先级 | 对标 DBX | 核查到的代码基线与核心缺口 | 核心用户价值 | 可复用的现有模块 |
| --- | --- | --- | --- | --- | --- | --- |
| **P0-1** | 数据库结构比对与同步 | **P0** | DBX 已有（追平） | `er_pane.cpp` / `er_model.hpp` 仅支持“ER 模型 ↔ 数据库”比对，缺少直接“连接/Schema ↔ 连接/Schema”比对同步工作区 | 研发/测试/生产发版前结构差异审计与一键生成变更 SQL | `er::compare`、SQL 方言 DDL 生成器、`query_safety` |
| **P0-2** | 表数据比对与同步 | **P0** | DBX 已有（追平） | 完全缺失；仅能人工导出对照 | 核对上下游/主从/测试与线上数据差异并生成安全同步脚本 | `DataPageRequest`、有界分页流式读取、`result_export` |
| **P0-3** | 跨库数据传输与异构迁移向导 | **P0** | DBX 已有（追平并增强） | `table_actions.hpp` 仅支持同构单表 `CopyStructure`/`CopyData` 与单库 dump | MySQL ↔ PG ↔ Oracle ↔ 达梦 ↔ SQL Server ↔ DuckDB 等整库/多表批量迁库 | C++20 多方言类型映射与 SQL 转换器、后台任务中心 |
| **P0-4** | 本地 SQL 执行历史与全局操作审计 | **P0** | DBX 已有（追平） | 仅有手动“查询库”与 AI/MCP 审计（`agent_management.hpp`），缺少自动记录的本地执行历史 | 找回误关标签或数天前跑过的 SQL，记录耗时与影响行数，排障回溯 | `LocalStore`（SQLite）、`query_service`、敏感信息脱敏规则 |
| **P0-5** | Excel (`.xlsx`) 导入导出、完整导出矩阵与多格式 Copy-As | **P0** | DBX 已有 XLSX（追平并扩展） | `result_export.hpp` 仅有 `Csv, Json, Sql`；`TableAction` 仅有 `ImportCsv`；`result_grid.cpp` 仅支持 TSV 复制 | 非技术/业务交付刚需的 `.xlsx` 读写，以及开发常用的 Markdown / JSON / `IN (...)` 复制 | `result_export.cpp`、`table_actions.cpp`、流式有界导出框架 |
| **P0-6** | 数据库级实时监控、活动会话与锁排障面板 | **P0** | 超越 DBX（差异化） | `server_ops_pane.hpp` 偏 OS/SSH 运维，Redis 有监控/慢日志，RDBMS 缺少实时会话、锁等待树与 QPS 面板 | 生产卡死/慢查询/锁表时直接定位阻塞源头、查看执行中 SQL 并安全 Kill 会话 | `server_tools`、`query_service` 异步采集、`dependency_graph_view` |
| **P1-1** | 深色模式、多主题体系与界面国际化 | **P1** | DBX 已有（追平） | `components.hpp` 硬编码浅色样式（`#f8fafc`），全应用硬编码简体中文，无 `QTranslator`/`.ts` 体系 | 长时间开发护眼刚需与海外用户/英文团队使用门槛消除 | `components.hpp` 集中式主题、`editor` 语法高亮配色 |
| **P1-2** | 第三方客户端连接一键导入（Navicat / DBeaver / DataGrip / TablePlus） | **P1** | DBX 已有（追平） | `connection_transfer.cpp` 仅支持 Quesail 加密归档与 OpenSSH 配置导入 | 降低存量用户从主流工具一键迁移几十上百个连接的配置成本 | `connection_transfer.cpp`、`secret_store`、连接预览弹窗 |
| **P1-3** | 生产安全防线深化：连接环境色标、只读保护与敏感数据脱敏 | **P1** | DBX 部分具备（追平并增强） | `SshConnectionOptions` 有 `SshEnvironment`，但 DB `ConnectionProfile` 缺少环境色标、默认只读保护与结果脱敏 | 防止误连生产库执行破坏性操作，截屏/导出时自动保护手机号、身份证、密钥等 PII | `types.hpp`、`query_safety.hpp`、`result_model` |
| **P1-4** | 可视化查询构建器、交互式 BI 图表与 ER 补强 | **P1** | DBX 有 Chen 图与 SVG（追平并超越） | `table_report_dialog.cpp` 仅支持单表前 20 组静态横向柱状图；ER 画布缺少 Chen 氏图与完整 SVG 导出 | 拖拉拽拼装 SQL、结果集转交互式图表与多卡片看板、完整 ER 矢量导出 | `er_canvas` 图形连线能力、`result_model`、AI 助手 |
| **P1-5** | 数据网格与结果集高频效率增强（Power Grid） | **P1** | 超越 DBX（差异化） | `result_grid.cpp` 缺少行转列（Transpose）、外键一键跳转、状态栏数值汇总、多格式单元格渲染与右键快捷筛选 | 宽表查看、跨表顺藤摸瓜排障、无须重跑 `SUM/AVG` 即时看选中统计与富媒体预览 | `result_grid.cpp`、`data_pane.cpp`、表元数据外键关系 |
| **P1-6** | 本地大数据文件分析工作区（DuckDB 直查） | **P1** | DBX 已有（追平） | 已内置 DuckDB 1.5.4，但缺少拖拽即用的 `Parquet / CSV / JSON / Arrow` 只读工作区及 S3 对象直查 | 把 Quesail 变成轻量本地数仓工具，直接用 SQL 分析百兆级本地文件或 S3 日志 | DuckDB 驱动、`object_storage_pane.cpp`、有界结果模型 |
| **P1-7** | 字段级数据血缘图与执行计划对比 | **P1** | DBX 有列血缘（追平并扩展） | 优化器已有列来源分析能力，但缺少可视化血缘图与两次 `EXPLAIN` 的并排 Diff 视图 | 改表/改字段前评估下游视图与报表影响；SQL 调优前后量化对比耗时与扫描行变化 | SQL 优化器列来源接口、`estimated_plan_view`、`dependency_graph_view` |
| **P1-8** | SQL 编辑器进阶能力（含代码折叠）与联邦查询工作区 | **P1** | DBX 有代码折叠（追平并超越） | `federated_query.hpp` / `federate.cpp` 仅存在于核心库与 CLI，桌面端无入口；编辑器缺少代码折叠、Git 集成、多光标与键位自定义 | 跨库 `JOIN` 桌面直用；长 SQL 折叠、工程化版本管理与极致编码手感 | `federated_query`、`editor.cpp`、SQL AST 大纲与作用域 |
| **P1-9** | 主流包管理器一键分发、独立 CLI/MCP 发布与核心包体积治理 | **P1** | DBX 已有（追平） | 缺少 Homebrew Cask / Scoop / Winget / Flatpak / npm 分发通道；完整捆绑体积显著大于轻量竞品 | 开发者一行命令安装更新；可选按需下发驱动与 JRE 降低首次下载与磁盘占用 | `scripts/` 多平台打包、`driver_packages`、`quesail-cli` |
| **P2-1** | 现代云原生认证与企业密钥库集成 | **P2** | 超越 DBX（差异化） | 缺少 AWS IAM/SSO、Azure Entra ID、GCP OAuth2/ADC 真实云端闭环，以及 1Password / HashiCorp Vault 动态取密 | 打通企业生产与公有云托管库（RDS / BigQuery / Spanner / Snowflake）准入门槛 | `credentials.hpp`、`secret_store.hpp`、连接驱动参数层 |
| **P2-2** | 客户端自动化批处理编排与无头 CLI 流水线 | **P2** | 超越 DBX（差异化） | 仅有 `quick_backup.cpp` 中的简单备份调度，缺少通用任务流编排与 headless 批处理执行器 | 定时自动执行备份、结构比对巡检、数据同步、字典导出与报表投递 | `task_center`、独立 CLI 工具框架、`database_tools` |
| **P2-3** | 应用内签名自动更新与全平台交付闭环 | **P2** | DBX 已有（追平） | `application_help.cpp` 仅检查版本并跳转发布页，缺少应用内下载校验安装回滚及信创系统验证闭环 | 降低桌面端升级摩擦，确保 macOS / Windows / Linux / UOS / Kylin / 鸿蒙生产级稳定分发 | `application_help.cpp`、多平台打包脚本 |
| **P2-4** | 长尾引擎深度补全与真实实例验收闭环 | **P2** | 超越 DBX（差异化） | `table-design-progress.md` 中 OLAP 原生表设计、部分表网格写入及部分仅夹具验证的驱动待闭环 | 消除“能连但设计/编辑受限”的体验断层，夯实企业级可靠性口碑 | `table_design.cpp`、`data_pane.cpp`、实机测试矩阵 |
| **P2-5** | 团队工作区与 Git 驱动的非敏感配置同步 | **P2** | 超越 DBX（差异化） | 仅支持单机导入/导出加密连接包，缺少多人共享拓扑、片段、模型与脱敏规则的同步机制 | 团队统一连接目录、环境标记与公共 SQL 片段，同时严守凭据绝不出本机的安全底线 | `connection_archive`、连接分组与查询片段模型 |
| **P2-6** | Docker 自托管 Web 工作台模式（Self-Hosted Browser Mode） | **P2** | DBX 已有（追平） | 当前仅提供原生桌面 GUI 与 CLI，尚无容器化服务端 + 浏览器远程访问形态 | 满足堡垒机、内网隔离环境、受限终端与零客户端安装的团队共享使用场景 | `quesail_core`、`query_service`、会话隔离层 |
| **P2-7** | Kubernetes 资源浏览与 LDAP 目录管理工作区 | **P2** | DBX 已有插件（追平） | 已有 S3 对象存储、SSH 运维与通信工具，缺少 K8s 集群资源与 LDAP 目录工作区 | 统一运维人员在同一工作台内查看 Pod/ConfigMap/日志与企业目录账号树 | `server_ops_pane`、`navigation_pane`、只读凭证层 |
| **P3-1** | 独立进程插件 SDK 与安全扩展市场 | **P3** | DBX 已有（追平） | 尚未建立进程外插件 ABI/IPC、脚手架 CLI 与签名目录体系（参考 DBX `.dbxp` + `dbx-store`） | 开放自定义数据源、单元格渲染器、导入导出器与团队内部工具扩展生态 | `driver_packages`、独立进程 Bridge 通信经验 |
| **P3-2** | AI 工作台纵深演进（大库 Schema RAG、慢 SQL 闭环诊断、NL-to-BI） | **P3** | 超越 DBX（差异化） | AI 助手已能执行审阅 SQL，但面对千表大库缺乏语义检索，且未串联执行计划与历史执行上下文 | 从“问答写 SQL”升级为“大库精准检索 + 慢 SQL 自动压测对比优化 + 对话出图” | `ai_assistant`、`metadata_cache`、SQL 优化器与诊断 |
| **P3-3** | SSH 与消息队列 P2 深度排障 | **P3** | 超越 DBX（差异化） | 缺少 Zmodem、动态命令补全、服务器直传（`ssh-roadmap.md` P2），以及 MQ 死信/重放/Protobuf 解码/安全重置位点 | 补齐重度运维与分布式消息中间件线上故障应急闭环 | `ssh_pane`、`kafka/rocketmq/rabbitmq/pulsar` 驱动 |

---

## 四、P0 · 高频刚需与核心工作流闭环

> **阶段目标**：消除开发、DBA 与测试团队日常使用中最容易被迫切回 Navicat / DBeaver 的核心缺口。

### P0-1 数据库结构比对与同步（Schema Compare & Sync）
- **当前缺口**：`apps/desktop/er_pane.cpp` 与 `include/quesail/er_model.hpp` 中的 `er::compare` 仅支持“当前打开的 ER 模型 ↔ 目标数据库”比对，缺乏直接面向日常开发/发版的“**源连接（或 Schema）↔ 目标连接（或 Schema）**”独立工作区。
- **核心能力**：
  - 支持同构库（MySQL ↔ MySQL、PG ↔ PG、Oracle ↔ Oracle、SQL Server ↔ SQL Server、达梦 ↔ 达梦等）及跨兼容系结构对比。
  - 对象级细粒度树形差异视图（表、列、索引、外键、约束、视图、函数/存储过程、触发器、序列），支持按“新增 / 修改 / 仅源端存在 / 仅目标端存在 / 相同”过滤。
  - 字段/表重命名启发式识别与人工配对确认、忽略属性开关（如自增起点、注释、表空间、字符集差异）。
  - 基于 `object_dependencies` 自动拓扑排序生成正向/反向同步 DDL 预览，并接入 `query_safety` 进行高危变更拦截后受控执行或导出脚本。
- **验收标准**：在 200+ 表规模下完成比对、勾选部分对象生成按外键依赖排序的无报错同步脚本、执行后二次比对零差异。

### P0-2 表数据比对与同步（Data Compare & Sync）
- **当前缺口**：代码库尚无表数据级逐行比对与同步模块，发版校验或主从/环境核对只能手工导出 CSV 后用外部工具对比。
- **核心能力**：
  - 支持选择多张表，按主键或用户指定的唯一键（含复合键）进行流式分块/游标对比，严守内存有界预算。
  - 明确差异策略：NULL 与空串区分、浮点精度容差、时区/时间戳归一化、大小写与尾部空格策略、缺少唯一键时的安全提示与限制。
  - 差异结果分页浏览（仅显示不同/缺失/多出行，并高亮发生变化的单元格）。
  - 勾选行或整表生成结构化 `INSERT / UPDATE / DELETE` 同步 SQL 脚本，支持先预览导出或分批事务受控执行（单批失败可定位与回滚）。
- **验收标准**：十万行级测试表比对过程内存可控且支持随时取消；同步执行后两端数据校验一致。

### P0-3 跨库数据传输与异构迁移向导（Cross-DB Data Transfer & Migration）
- **当前缺口**：`include/quesail/table_actions.hpp` 当前仅提供单表 `CopyStructure` / `CopyData` 与单库 Schema/SQL Dump，缺少端到端“整库/多表跨引擎迁移向导”。
- **差异化优势**：Quesail 已拥有覆盖 66+ 方言的 C++20 SQL 编译器与类型转换基础设施，这是极少竞品具备的底层王牌。
- **核心能力**：
  - 源/目标向导式选择：支持任意已验证驱动组合（如 MySQL → PostgreSQL、Oracle → 达梦/OceanBase/PG、SQL Server → MySQL、任意库 → DuckDB/SQLite 离线归档）。
  - 可视化**字段类型映射与方言 DDL 预览**（支持手动覆写默认映射、处理标识符大小写、自增列转换、索引/外键分阶段后置创建）。
  - 后台工作线程流式分批读写（自适应 Batch Size、支持断点续传/重跑去重、支持结构先建/仅迁移数据/覆盖策略）。
  - 迁移后自动校验报告：逐表行数对比 + 抽样校验和/关键字段校验，详细错误明细可定位到表与批次。
- **验收标准**：完成 MySQL ↔ PG、Oracle → 达梦/PG、SQLite ↔ MySQL 的典型包含大字段/中文/小数/时间类型的多表端到端迁移与行数核验。

### P0-4 本地 SQL 执行历史与全局操作审计（Query Execution History & Global Audit Trail）
- **当前缺口**：当前仅支持手动“保存到查询库 / 片段”及 AI/MCP 的调用审计（`include/quesail/agent_management.hpp`），普通查询标签页运行过的 SQL 没有自动持久化历史。
- **核心能力**：
  - 在 `LocalStore` 中自动、有界地记录每次查询/DDL 执行元数据：执行时间、连接名/环境标签、数据库/Schema、耗时（ms）、影响行数/返回行数、执行状态（成功/失败/取消及截断摘要）、脱敏后的 SQL 文本。
  - 提供独立抽屉或面板，支持按关键字、连接、时间范围、状态过滤，支持一键复制、重新填入当前编辑器或新建标签打开。
  - 严格遵守安全红线：连接密码/令牌绝不入历史；支持一键“暂停记录 / 无痕标签”、配置保留天数与条数上限、清空指定连接或全部历史。
- **验收标准**：多实例并发写入历史无 SQLite 锁冲突；百万字符大脚本按上限截断保存，不拖慢主界面与磁盘膨胀。

### P0-5 Excel (`.xlsx`) 导入导出、完整导出矩阵与多格式 Copy-As
- **当前缺口**：`include/quesail/result_export.hpp` 仅支持 `Csv, Json, Sql`；`TableAction` 仅支持 `ImportCsv`；`apps/desktop/result_grid.cpp` 右键复制仅支持制表符文本与带列名复制。
- **核心能力**：
  - **原生流式 `.xlsx` 读写**（不依赖本机安装 Excel/Office，跨 macOS/Windows/Linux 统一可用）：导出支持多表分 Sheet、表头冻结与列宽/数据类型保留；导入支持工作表选择、前 N 行预览、智能列映射与类型推断、字符编码/日期格式/空值策略配置、严格模式回滚与逐行错误报告导出。
  - **导出范围与格式补齐**：导出时明确区分“当前选区 / 当前页 / 全部匹配行（后台流式拉取）”；新增 **Markdown 表格、HTML 报表、NDJSON/JSON Lines** 导出，并明确提示行数或字节截断状态。
  - **结果网格增强 Copy-As**：右键增加 `Copy as SQL INSERT`、`Copy as SQL UPDATE`、`Copy as IN (...) 列表`、`Copy as JSON`、`Copy as Markdown`。
- **验收标准**：10 万行 `.xlsx` 导出内存占用保持有界；包含中文、前导零字符串（如工号/手机号）、日期精度与 `NULL` 值的 `.xlsx` 导入导出可无损往返。

### P0-6 数据库级实时监控、活动会话与锁排障面板（Database Server Monitor, Sessions & Lock Tree）
- **当前缺口**：`apps/desktop/server_ops_pane.hpp` 面向操作系统级 SSH 运维（`ps`/`systemd`/`docker`），Redis 已具备 `Info`/`SlowLog`/`Monitor` 能力，但关系型数据库缺乏内置数据库引擎级实时监控与锁排障面板。
- **核心能力**：
  - **活动会话管理**：统一适配 MySQL/MariaDB/TiDB（`information_schema.processlist` / `performance_schema`）、PostgreSQL 系（`pg_stat_activity`）、SQL Server（`sys.dm_exec_requests` / `dm_exec_sessions`）、Oracle/达梦/OceanBase（`v$session` / `v$sql`），展示正在执行的 SQL、状态、持续时间、等待事件，支持多选并经显式确认后 `KILL QUERY / KILL SESSION`。
  - **锁等待树与死锁查看器**：树形可视化展示“谁阻塞了谁（Blocking Tree）”，高亮源头会话，支持提取最近死锁报告并由 AI 助手辅助分析原因。
  - **实时指标与慢查询分析**：低频采样展示连接数、活跃线程、QPS/TPS、缓存命中率、表空间/磁盘容量趋势；集成慢查询日志检索与按指纹聚合的 Top-N 耗时 SQL 排行。
- **验收标准**：高负载或锁等待模拟环境下，监控面板在独立工作线程低频采集且支持暂停，断连/取消不阻塞主界面。

---

## 五、P1 · 专业体验跃升与差异化护城河

> **阶段目标**：消除桌面体验短板，将现有底层能力转化为直观高粘性的日常交互优势。

### P1-1 深色模式、多主题体系与界面国际化（Dark Mode, Theme System & Full i18n）
- **当前缺口**：`apps/desktop/components.hpp` 中的 `applyTheme()` 全部使用浅色硬编码色值（如 `#f8fafc`、`#253548`）；全部 UI 文案直接硬编码为简体中文，尚未接入 Qt `QTranslator` / `.ts` 国际化管线。
- **核心能力**：
  - 将 `components.hpp`、编辑器高亮方案、ER 画布、FlameGraph 与自绘图标重构为基于语义化调色板 Token（Light / Dark / 跟随系统外观自动切换）。
  - 同步优化图标与对比度（确保 Linux 麒麟/UOS、macOS、Windows 高 DPI 与深色背景下文字、弹窗边框和表格选中态清晰可辨）。
  - 逐步迁移核心界面文案至 Qt 国际化目录与稳定翻译键，首批支持**简体中文 / 英语**切换（后续按规划扩展西班牙语等）。

### P1-2 第三方客户端连接一键导入（Navicat / DBeaver / DataGrip / TablePlus Importer）
- **当前缺口**：`apps/desktop/connection_transfer.cpp` 仅支持 Quesail 自有加密归档与 OpenSSH `~/.ssh/config` 导入。
- **核心能力**：
  - 支持读取并预览 **Navicat (`.ncx`)**、**DBeaver (`data-sources.json`)**、**JetBrains DataGrip (`dataSources.xml`)** 及 **TablePlus** 导出/配置文件。
  - 导入前展示完整预览清单：连接分组、数据库类型映射、主机/端口/库名、SSH 隧道配置以及重名冲突策略（跳过/重命名/覆盖）。
  - 对支持受规范加密的格式提供可选解密导入；其余情况安全剥离不可解码密文，仅导入结构并提示用户按需补录凭据。

### P1-3 生产安全防线深化：连接环境色标、只读保护与敏感数据脱敏
- **当前缺口**：`SshConnectionOptions` 已有 `SshEnvironment` 环境标识，但数据库 `ConnectionProfile`（`include/quesail/types.hpp`）缺少一等公民级的环境分级、全局视觉色带与输出脱敏层。
- **核心能力**：
  - **环境分级与全域色标**：为连接增加 `生产 (Prod) / 预发 (Staging) / 测试 (Test) / 开发 (Dev)` 标签与可自定义强调色，在导航树、查询标签顶部色条、编辑器状态栏、事务/确认弹窗中强提示。
  - **生产只读保护模式**：支持配置“生产连接默认以只读模式打开”，在需要临时写入时通过显式“临时解锁写入（限时/当前标签）”二次确认放行；并与 `query_safety` 联动强化高危 DDL/DML 校验。
  - **规则化敏感数据脱敏（PII Masking）**：支持按列名正则或内置规则（手机号、身份证、邮箱、银行卡、密码哈希等）在结果网格展示、复制、导出和发送给 AI 上下文时自动打码。

### P1-4 可视化查询构建器、交互式 BI 图表与 ER 建模补强
- **当前缺口**：`apps/desktop/table_report_dialog.cpp`（`TableAction::BuildBI`）当前仅为单表前 20 组静态横向柱状图；对标 DBX，`er_pane.cpp` 的 ER 建模尚缺 **Chen 氏实体-属性-联系（Entity-Attribute-Relationship）图表示法**以及**完整 ER 画布的矢量 SVG 导出**。
- **核心能力**：
  - **结果集即时图表**：在任意查询结果与表数据页增加“图表”视图，支持柱状图、折线图、面积图、饼图、散点图与基础透视汇总，交互式配置 X/Y 轴、分组维度与聚合函数，支持导出高分辨率 SVG/PNG。
  - **多卡片 BI 仪表盘工作区**：将多个保存的查询图表组合为可持久化、可定时/一键手动刷新的轻量本地 BI 看板。
  - **可视化查询构建器（Visual Query Builder）**：拖拽表节点到画布，自动基于外键或手动连线生成 `JOIN`，勾选输出字段、聚合、过滤条件与排序，实时双向同步生成标准 SQL 文本。
  - **ER 建模补强（对标 DBX）**：在现有表结构视图之外增加 **Chen 氏（Entity-Attribute-Relationship）表示法**切换，并为整张分组 ER 画布提供矢量 **SVG 导出**（补齐当前仅支持 PNG/Markdown/Word/PDF 的短板）。

### P1-5 数据网格与结果集高频效率增强（Power Grid）
- **当前缺口**：`result_grid.cpp` 与 `data_pane.cpp` 基础浏览和内联编辑完善，但缺少资深开发者高频依赖的网格级分析与跳转效率工具。
- **核心能力**：
  - **行转列（Transpose / 单行表单卡）**：选中单行或少数几行时一键切换为“字段名 | 值”纵向视图，彻底解决上百列宽表横向滚动难读的痛点。
  - **外键导航与反向引用**：单元格右键或 `Cmd/Ctrl+Click` 外键值直接跳转打开关联父表对应记录；查看被哪些子表记录引用。
  - **状态栏实时选中统计**：框选数值/文本区域时，状态栏实时计算并展示 `计数 / 非空 / 求和 / 均值 / 最小值 / 最大值 / 去重数`。
  - **富内容单元格查看器 & 右键快捷筛选**：树形 JSON 格式化编辑、XML/HTML 格式化、十六进制 Hex 视图、二进制图片/PDF 预览、常见 GIS/WKB 几何预览、Unix 时间戳悬停可读时间转换；右键选中值一键追加 `= / != / LIKE / IS NULL` 筛选条件。

### P1-6 本地大数据文件分析工作区（DuckDB 直查本地与 S3 文件）
- **当前缺口**：虽然项目已原生集成 DuckDB 1.5.4，但尚未在桌面端提供开箱即用的“零建连本地文件分析”工作区。
- **核心能力**：
  - 支持直接将本地 `.parquet`、`.csv`、`.tsv`、`.json`、`.ndjson`、`.arrow` 文件或通配路径拖入 Quesail，以只读 DuckDB 会话即时推断 Schema、预览数据并运行完整 SQL（含窗口函数、CTE、聚合导出）。
  - 与现有的 `object_storage_pane.cpp` 打通：在 S3 / OSS / MinIO 桶中右键 Parquet/CSV 对象直接发起有界 SQL 探查，避免盲目整包下载。
  - 严格限制单文件预览样本、内存上限与超时可取消。

### P1-7 字段级数据血缘图与执行计划对比（Column Lineage & Explain Diff）
- **当前缺口**：SQL 优化器已具备列来源追踪接口，且已有 `estimated_plan_view.hpp` 与 `dependency_graph_view.hpp`，但尚缺独立的用户可视化界面。
- **核心能力**：
  - **字段级血缘图**：解析 `SELECT` 投影、`JOIN`、`CTE`、视图定义及 `INSERT INTO ... SELECT` 写入链路，在图形画布中展示“表.字段 → 转换表达式 → 目标列”的端到端血缘与影响范围（无法静态解析处明确标注未知）。
  - **执行计划并排对比（Explain Plan Diff）**：保存某条 SQL 优化前的执行计划快照，加索引或改写 SQL 后再次执行计划，提供并排树形/节点耗时与扫描行数 Diff，直观标出变快或退化的算子节点。

### P1-8 SQL 编辑器进阶能力（含代码折叠）与联邦查询工作区
- **当前缺口**：`include/quesail/federated_query.hpp` 与 `apps/tools/federate.cpp` 已实现跨库联邦查询执行引擎，但桌面 GUI 尚未暴露入口；编辑器在工程化与重度编辑体验上仍有提升空间（对标 DBX 缺失语句/块级代码折叠）。
- **核心能力**：
  - **联邦查询工作区（Federated Query UI）**：允许在查询标签页绑定多个不同数据库连接作为数据源别名（如 `mysql_orders` 与 `pg_users`），直接编写跨源 `SELECT ... JOIN` 并在后台只读投影聚合返回结果。
  - **Git 脚本工作区集成**：针对本地 SQL 工程目录或迁移脚本目录，提供轻量状态标识、Diff 预览、提交历史查看与分支切换提示。
  - **重度编辑效率补齐**：基于 SQL AST 的**代码折叠**（语句块 / CTE / `BEGIN...END` / 子查询）、自定义快捷键映射表（支持导出/预设）、多光标列编辑（Multi-cursor）、编辑器行书签与可选 Vim 模式。

### P1-9 主流包管理器一键分发、独立 CLI/MCP 发布与核心包体积治理
- **当前缺口**：对标 DBX（约 15–25 MB 核心安装包，支持 `brew install --cask`、`scoop install`、Flatpak 与 `npm i -g @dbx-app/cli` / `@dbx-app/mcp-server`），Quesail 目前主要依赖 GitHub Releases 安装包，且默认携带较重运行时组件，开发者安装更新和极简部署成本偏高。
- **核心能力**：
  - **主流包管理器接入**：上架 **Homebrew Cask / Formula**（macOS/Linux）、**Scoop / Winget**（Windows）、**Flatpak / AUR**（Linux），以及提供轻量包装的独立 **`quesail-cli` / MCP Server** 便捷安装通道。
  - **核心包瘦身与运行时按需拉取**：在构建与发布矩阵中剥离非必需的离线大型运行时，让基础安装保持极简体积；JDBC 驱动、可选 Java 运行时及大型厂商 SDK 通过 `驱动与运行时` 目录按需校验下载与存储迁移。
- **验收标准**：在 macOS / Windows / Linux 主流包管理器完成一键安装与版本升级回归；主程序核心安装包体积与首次冷启动时间建立可量化基线。

---

## 六、P2 · 企业级集成、自动化与交付闭环

> **阶段目标**：消除中大型企业与云原生团队在认证合规、批量运维和全平台分发上的阻塞。

### P2-1 现代云原生认证与企业密钥库集成
- **当前缺口**：部分云数据库与数仓（BigQuery、Spanner、Redshift、Snowflake、Databricks 等）当前以开发/模拟环境或静态令牌为主，缺少真实企业生产级认证闭环；本地凭据仅依赖 OS 钥匙串或静态环境变量。
- **核心能力**：
  - 支持 **AWS IAM / SSO Profile（RDS / Redshift）**、**Azure Entra ID OAuth**、**Google Cloud ADC / OAuth2（BigQuery / Spanner）** 真实云端身份认证与令牌自动刷新。
  - 扩展 **Kerberos / GSSAPI** 统一支持范围至 PostgreSQL、SQL Server、Oracle 与 Trino。
  - 集成外部密码管理器（**HashiCorp Vault、1Password CLI、Bitwarden CLI**），按引用动态拉取临时凭据（如动态 DB 账号），内存使用后销毁且绝不落盘。

### P2-2 客户端自动化批处理编排与无头 CLI 流水线
- **当前缺口**：`apps/desktop/quick_backup.cpp` 仅包含简单的定时备份记录，尚无通用“自动运行（Automation）”任务编排引擎。
- **核心能力**：
  - 可视化任务流水线编辑器：串联“SQL 脚本执行 → 结构/数据比对 → 跨库传输 → 数据字典/BI 导出 → 数据库备份”，支持失败中止、重试与本地通知。
  - 提供配套的无头命令行执行入口（Headless CLI Runner），支持将导出的工作流配置直接纳入 CI/CD 或 `cron` / `launchd` / Task Scheduler 定时调度执行，并输出结构化运行报告与审计日志。

### P2-3 应用内签名自动更新与全平台交付闭环
- **当前缺口**：`apps/desktop/application_help.cpp` 当前仅检查新版本并打开浏览器发布页，缺少应用内静默/断点下载、校验、安装与回滚闭环。
- **核心能力**：
  - 支持多渠道更新检查（Stable / Beta）、断点续传下载、SHA-256 与代码签名强校验、更新前后台任务与未保存草稿保护检查、安装失败回滚。
  - 配合 `ROADMAP.md` 与 `BUILDING.md` 矩阵，完成 macOS 公证安装包、Windows（含 Win7 兼容包）、Linux（AppImage/deb/rpm）、统信 UOS、银河麒麟及鸿蒙（HarmonyOS）的端到端升级实测验证。

### P2-4 长尾引擎深度补全与真实实例验收闭环
- **当前缺口**：依据 `docs/table-design-progress.md` 与 `docs/native-driver-validation.md`，部分已接入引擎的设计、写入与实机验收尚未全部闭环。
- **核心能力**：
  - **OLAP 原生图形化表设计**：补齐 ClickHouse（`MergeTree` 系列表引擎、Order By、Partition By、TTL）、Apache Doris / StarRocks（Duplicate/Aggregate/Unique 模型、分桶 Distribution、副本数）及 BigQuery / Spanner / Access / Ignite 的图形化表设计。
  - **表数据网格写入扩展**：扩展达梦、SQL Server、H2、DuckDB、openGauss、Firebird、Db2 的表数据网格可编辑与主键/RowID 定位提交支持。
  - **真实服务端验收清零**：完成此前仅通过本地夹具或因授权/云环境挂起的真实实例回归（如 OceanBase Oracle 租户、Cloud BigQuery / Spanner、华为原生 GaussDB / UXDB / Vastbase、Elasticsearch / Milvus / TDengine WSS）。

### P2-5 团队工作区与 Git 驱动的非敏感配置同步
- **当前缺口**：当前团队间共享连接和片段只能依赖手工导出加密归档再转发导入。
- **核心能力**：
  - 建立严格“配置与凭据分离”的团队工作区格式：同步连接拓扑、分组、环境色标、查询片段、数据脱敏规则与 ER 模型，支持 Git 仓库或自建存储拉取推送，并提供条目级 Diff 预览与冲突解决。
  - **安全底线**：成员认证凭据（密码、私钥、Token）永远只保存在各成员本地安全存储中，同步仓库内明文凭据出现次数严格为 0。

### P2-6 Docker 自托管 Web 工作台模式（Self-Hosted Browser Mode）
- **当前缺口**：DBX 提供官方 Docker 镜像（`t8y2/dbx:latest`，映射端口即可通过浏览器访问完整工作台），适合内网堡垒机、受限终端与零客户端安装团队；Quesail 当前仅提供原生桌面客户端与 CLI。
- **核心能力**：
  - 复用 `quesail_core`、`query_service` 与现有异步任务模型，提供可选的容器化 Web 服务形态（内置访问口令/OIDC 鉴权、TLS 终止与每用户隔离会话）。
  - 浏览器端保留核心对象浏览、SQL 编辑与有界结果网格，不依赖在客户机安装本地客户端即可接入内网数据库。
- **验收标准**：单容器启动验证鉴权、错误密码拦截、断线取消、会话隔离与明文凭据零暴露。

### P2-7 Kubernetes 资源浏览与 LDAP 目录管理工作区
- **当前缺口**：Quesail 已在 `0.59.36` 交付 S3 对象存储、SSH 服务器/集群运维（Systemd/Docker/Nginx/FRP）与通信调试工具，但对标 DBX 的基础设施插件矩阵，尚缺 **Kubernetes** 与 **LDAP** 专属工作区。
- **核心能力**：
  - **Kubernetes 只读/受控资源工作区**：读取标准 `kubeconfig`（支持切换 Context 与 Namespace），浏览 Workload（Pod / Deployment / StatefulSet / Job）、Service/Ingress、ConfigMap/Secret（默认掩码脱敏），支持有界实时 Pod 日志查看与筛选。
  - **LDAP 目录浏览与检索**：支持 `ldap://` / `ldaps://` / StartTLS 连接，展示 DN 树形结构、属性键值、Schema 对象类与过滤条件查询（只读优先，修改属性需二次确认）。

---

## 七、P3 · 平台生态与长期壁垒

> **阶段目标**：打造可扩展的桌面平台生态与下一代智能化数据库工程体验。

### P3-1 独立进程插件 SDK 与安全扩展市场
- **核心能力**：
  - 遵循 `docs/workbench-roadmap.md` P3 架构设计并参考 DBX `.dbxp` + `t8y2/dbx-store` 生态工程实践：采用独立子进程 + 版本化 IPC（复用 JDBC Bridge / Worker 进程隔离经验），插件崩溃绝不拖垮主窗口。
  - 开放四类核心扩展点：自定义数据源驱动、自定义单元格渲染/解码器、自定义导入导出格式、自定义工具面板与 AI Tool。
  - 配套提供插件脚手架 CLI（支持 C++/Go/TypeScript Sidecar SDK）、签名包清单（Ed25519 校验 + Host API 版本匹配）、显式权限声明（文件/网络/剪贴板沙箱）与可吊销的扩展目录仓库。

### P3-2 AI 工作台纵深演进（大库 Schema RAG、慢 SQL 闭环诊断、NL-to-BI）
- **核心能力**：
  - **千表级 Schema 本地检索增强（RAG）**：在本地 `MetadataStore` 上建立表名、字段、注释与外键关系的向量/BM25 混合索引，根据自然语言提问按需精准召回相关表结构，避免上下文爆炸与Token浪费。
  - **慢 SQL 闭环调优**：自动关联“原始 SQL + 服务端 `EXPLAIN ANALYZE` + 表索引统计 + SQL 优化器建议”，生成改写 SQL 与建议索引并在只读/沙箱中对比计划代价。
  - **自然语言出表出图（NL-to-BI）**：用户描述业务问题后自动生成 SQL、执行有界查询并直接渲染最合适的交互图表。

### P3-3 SSH 与消息队列 P2 深度排障
- **核心能力**：
  - **SSH 进阶（承接 `docs/ssh-roadmap.md` P2）**：终端内识别 `rz` / `sz` 实现 Zmodem 传输；按远端 Shell 能力提供 Git 分支 / Docker 容器 / 服务名动态命令补全；基于受控授权的跨服务器 SFTP 直传与传输完整性校验。
  - **消息中间件深度排障**：为 Kafka / RocketMQ / RabbitMQ / Pulsar 补充死信队列（DLQ）专项排查、受控消息重放、Protobuf / Avro / MessagePack Payload 反序列化解码器，以及带二次确认的消费位点重置。

---

## 八、推荐实施节奏与依赖关系

建议按照四个迭代波次推进，既保证每一步都有独立可交付的桌面端价值，又能层层沉淀公共能力：

```mermaid
flowchart LR
    M1["M1 · 核心同步与效率闭环<br/>(P0-1 结构比对 · P0-4 执行历史 · P0-5 XLSX与CopyAs)"]
    M2["M2 · 迁移、监控与迁入体验<br/>(P0-2 数据比对 · P0-3 跨库迁移 · P0-6 实时监控<br/>P1-1 深色主题与i18n · P1-2 三方导入 · P1-3 环境安全 · P1-9 包管理分发)"]
    M3["M3 · 数据分析与工程深度<br/>(P1-4 BI/查询构建/ER增强 · P1-5 Power Grid · P1-6 DuckDB直查<br/>P1-7 血缘与计划对比 · P1-8 联邦查询UI与折叠/Git)"]
    M4["M4 · 企业集成、云托管与生态<br/>(P2-1~P2-7 云认证/自动化CLI/自动更新/长尾闭环/团队同步/Docker Web/K8s与LDAP<br/>P3-1~P3-3 插件SDK/AI纵深/SSH与MQ深度排障)"]

    M1 --> M2 --> M3 --> M4
```

### 各阶段落地策略建议
1. **M1（立竿见影的日常口碑突破）**：优先交付 **P0-4（执行历史）**、**P0-5（`.xlsx` 与 Copy-As）** 与 **P0-1（库间结构比对）**——三者工程边界清晰，可直接复用现有 `LocalStore`、`er::compare` 与异步导出通道，短期内即可大幅减少用户切出 Quesail 的次数。
2. **M2（发版/运维与用户迁入攻坚）**：交付 **P0-2（数据比对）**、**P0-3（跨库迁移）**、**P0-6（RDBMS 实时会话与锁监控）**，同步配合 **P1-1（深色模式 + 中英双语）**、**P1-2（Navicat/DBeaver 导入）**、**P1-3（生产红绿灯与脱敏）** 与 **P1-9（Homebrew/Scoop 包分发与瘦身）**，彻底消除用户从 DBX / Navicat / DBeaver 迁入的体验摩擦。
3. **M3（建立差异化护城河）**：全面激活 Quesail 独有的底层技术资产——将 C++ 优化器的列血缘、DuckDB 本地引擎和跨库联邦查询引擎转化为 **P1-4 ~ P1-8** 的高直观桌面生产力。
4. **M4（企业规模化、自托管与生态扩张）**：推进 **P2** 阶段云原生认证、自动化流水线、应用内自动更新、团队同步、Docker 自托管 Web 模式及 K8s/LDAP 工作区，并在安全沙箱验证通过后以 **P3** 插件 SDK（对标 `.dbxp` 生态）收官。

---

## 九、数据库高阶能力、企业级管控与商业化分层补充（对标调研增量）

> 基于 [现代数据库高阶能力、企业级管控与商业化定位调研](enterprise-capabilities-and-commercial-positioning.md) 的横纵向分析，梳理除既有 P0–P3 能力交付外，下一阶段演进需补齐的 **高阶数据库内核可视化、SSH 企业网络细节、轻量 DevOps 防呆恢复巡检、以及开源/商业版能力分层**。

### R-1 现代数据库高阶特性专属工作区（PG / Oracle / MySQL）
*衡量标准：帮用户用数据库原生能力替代外部中间件与循环脚本。*
- **物化视图增量刷新与查询重写可视化**：在现有物化视图管理基础上，针对 Oracle（主键/`ROWID` Fast Refresh、分区变更追踪 PCT、Query Rewrite 启用状态）与 PostgreSQL 补齐刷新策略配置、依赖表变更统计与查询重写命中诊断。
- **PostgreSQL 多模扩展与 Oracle 23ai 原生特性面板**：
  - PG：`pgvector` 向量索引与 Top-K 相似度检索预览、PostGIS 空间字段地理预览、TimescaleDB 超表分块/压缩策略、`JSONB` + GIN 与 `tsvector` 全文检索索引向导。
  - Oracle 23ai / 国产高版本兼容：原生 `VECTOR` 类型与索引、`JSON Relational Duality Views` 双视角切换预览、`SQL/PGQ` 属性图拓扑查看、优先级事务阻塞识别。
- **执行控制与无锁 DDL 提示**：MySQL 8.0 `ALGORITHM=INSTANT` 即时加列兼容性预判（修改前预警是否触发全表拷贝）；执行队列/并行 statement queuing 监控入口（补齐 P0-6）。

### R-2 SSH 隧道与企业级网络配置深化
*补充现有多跳跳板机、X11 转发与 `-L`/`-R`/`-D` 端口转发之外的竞品高频实用细节。*
- **可复用网络配置文件（Network Profiles）与隧道共享**：将 SSH/跳板机/代理抽离为独立模板一键复用，当多连接满足“SSH 主机、端口、用户名及认证方式完全一致”时自动复用底层隧道。
- **配置隔离、固定端口与特殊代理**：支持手动指定固定本地映射端口、`ProxyCommand` 堡垒机外挂程序、压缩开关、工作区局部配置共享 vs 全局存储隔离。
- **排障诊断与安全护栏**：建连失败时主动探测目标 `sshd_config` 是否禁用 `AllowTcpForwarding` 并给出精确修复提示；高风险“跳过主机指纹校验”加显著警示；HTTP/SSH 隧道互斥提示与企业管理员全局策略禁用入口。

### R-3 企业级 SQL 防呆、精准恢复与自动巡检（连接工具向轻量 DevOps 延伸）
*明确工具层“防错与高效排障”定位，补足团队级可控性。*
- **策略即代码（Policy-as-Code）SQL 防呆与 Dry-Run**：在 `query_safety.hpp` 行影响预估基础上，升级可版本化规则策略（按连接环境标签如 Prod/Staging/Dev 区分 `DROP`/`TRUNCATE` 强制阻断 vs 仅告警），并提供变更前自动生成单表备份与逆向回滚 SQL 模板、Dry-Run 模拟演练入口。
- **精确恢复与闪回（Flashback / PITR）**：为 Oracle / 兼容引擎补齐表级/行级/事务级 Flashback 向导（无需整库还原）；为 MySQL/PG 提供基于 Binlog/WAL 的单表时间点恢复（PITR）脚本生成向导。
- **定时自动化健康巡检与归因报告**：结合 P2-2 自动化调度与 PDF/Word/HTML 导出能力，新增每日/每周期实例配置、慢查询、安全合规（弱口令/敏感列扫描）与容量预测自动巡检报告，支持直连 AI 助手进行 CPU/锁等待根因追问。

### R-4 商业化功能分层与基础设施连接定位矩阵
结合目前 `.qreq` / `.qlic` / `.qdeact` 离线激活与动态库授权架构，明确**社区开源免费版**与**商业版/企业版**的清晰定位边界：

| 定位层级 | 包含能力与基础设施连接类型 | 商业逻辑定位 |
| --- | --- | --- |
| **社区版（个人开发者免费闭环）** | 全量基础驱动连接、基础 SQL 编辑/补全、网格编辑、一级 SSH 隧道、**Telnet / 串口 / TCP 网络排障探针**、**S3/OSS 对象存储基础浏览**、基础导出与受限规模跨库迁移/文档导出（100 表/500 MB/100 页/50 页评估内） | **零门槛获客与诊断基础设施**：Telnet 等纯连通性诊断工具天然免费，不设付费墙 |
| **商业版 / 团队版** | **不限页数/无水印 PDF & Word 导出**、**不限规模跨库迁移与评估**、**Schema/Data 比对**、**数据建模（Model）与 BI 多页看板**、**团队协作与 Git 非敏感工作区同步**、SQL 变更防呆规则与自动巡检调度 | **效率包 + 团队资产化**：对标 Navicat 建模/BI 与自动化能力，节省研发与 DBA 人力 |
| **企业集成安全（商业/企业版核心卖点）** | **Kubernetes 集群内部数据库接入与资源浏览**、**LDAP / AD / SSO / Kerberos 统一身份与权限治理**、**HashiCorp Vault / AWS Secrets Manager 企业密钥库**、**多级跳板机与 Network Profiles 复用**、管理员全局安全策略（如禁用隧道/强审计） | **合规与环境适配壁垒**：让 Quesail 融入企业现有 K8s/AD/密钥基础设施，满足不落明文密码与可审计刚需 |
