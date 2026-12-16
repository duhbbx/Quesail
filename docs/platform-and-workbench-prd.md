# Quesail 桌面增强与企业级自托管 Web 平台需求规格书（PRD v2）

> 本文档整理并锁定 Quesail 下一阶段 **Track 1 – Track 5** 的完整产品范围、技术架构、已拍板选型、**潜在风险与坑点防护**，以及**多 Agent 并行研发分工规范**，作为后续契约冻结（Wave 0）与研发落地的单一事实来源。
>
> 中长期规划（统一堡垒机、协议级数据库代理、内网穿透 Edge Agent、特权账号托管、GitOps/无锁变更、桌面端登录企业平台与高可用集群等）见 [远期平台与企业级堡垒机演进规划（Phase 2+）](future-platform-roadmap.md)。

---

## 一、项目目标与总体架构（Monorepo + 构建解耦）

在延续 Quesail **C++20 + Qt Widgets 纯原生桌面客户端**（覆盖 102+ 数据源、66+ SQL 方言编译器/优化器、跨库迁移与 SSH 运维）优势的前提下，同时补齐：

1. **桌面端高频能力深化与分发闭环（Track 1 – Track 4）**：全格式结构化内容检视、网格效率增强、异构迁移规则与回滚报告、包管理器与运行时下载闭环；
2. **企业级自托管 Web 工作台与治理平台（Track 5）**：面向内网/团队的浏览器端多租户数据库、SSH 终端、SFTP 与服务器运维平台，具备完整用户、角色、RBAC、工单与可视化拖拽审批流；
3. **独立进程插件生态（Track 5.6）**：基于 [plugin_sdk.hpp](file:///Users/a9/Projects/Quesail/include/quesail/plugin_sdk.hpp) 落地可签名、可隔离、崩溃可回收的外部插件实战样例。

### 1.1 Monorepo 目录边界与构建解耦

全部模块保留在同一个 `Quesail` 仓库中以保证协议变更原子同步与版本对齐，但构建链与 CI 按目录彻底隔离——**桌面端（含 macOS / Linux / Win7 兼容构建）不依赖 Go 或 Node.js**：

```text
Quesail/
├── src/                        # 共享 C++20 核心（SQL 编译器、102+ 驱动、sql_policy_guard、server_tools、pii_masking）
├── apps/desktop/               # Qt Widgets 桌面端（Track 1–4 + 独立进程插件宿主）
├── apps/tools/                 # quesail-cli + 新增常驻执行引擎 quesail-worker
├── services/web-api/           # Go 控制面（独立 go.mod：认证、RBAC、审批流/工单、四库元数据库、WS SSH/SFTP、审计）
├── apps/web/                   # Web 前端 SPA（独立 package.json：React 19 + Ant Design 6 + Vite）
├── plugins/examples/           # 独立进程插件实战样例与脚手架（Track 5.6）
└── deploy/                     # 二进制直接部署（systemd / 配置模板）+ Docker / docker-compose（含 Caddy/Nginx 反代）
```

### 1.2 Web 平台总体架构拓扑

```mermaid
flowchart LR
  B["浏览器 Web SPA (React 19 / Ant Design 6)"] -->|HTTPS REST / SSE / WS| P["反向代理 (Caddy / Nginx)"]
  P -->|HTTP / WebSocket| G["Go 控制面 (quesail-web, CGO_ENABLED=0)"]
  G -->|SQL 持久化| M["业务元数据库 (MySQL / PostgreSQL / Oracle go-ora / SQLite)"]
  G -->|SSH PTY & SFTP 流| S["目标服务器 (Web xterm.js + asciinema .cast.gz)"]
  G -->|Unix Domain Socket 0600 JSON-RPC 2.0| W["C++ quesail-worker 常驻进程池"]
  W -->|连接池 / 有界执行| D["102+ 数据库驱动 & SSH/ServerOps"]
```

---

## 二、已确认关键技术选型矩阵

| 维度 | 最终选型 | 选型依据 |
| --- | --- | --- |
| **仓库与架构形态** | **Monorepo + Go 控制面 + C++ Worker** | 避免单进程 C++ 因第三方 ODBC/OCI/JNI 驱动崩溃连累全站；Go 快速承接 RBAC/审批/OIDC/WS SSH/SFTP |
| **Web 前端技术栈** | **React 19 + TypeScript + Vite + Ant Design 6** | AntD v6 原生支持 React 19、CSS Variables 与 Design Token，可 1:1 映射 Quesail 4 套主题与 8 语言 |
| **Web 专业组件库** | `@tanstack/react-table` + `@tanstack/react-virtual`、`CodeMirror 6`、`xterm.js`、`@xyflow/react` | 万行结果虚拟滚动、SQL/JSON 编辑器、SSH 终端、`@xyflow/react`（React Flow）可视化拖拽审批流程图 |
| **Go 控制面编译** | **Go 1.24+，纯 Go 静态编译（`CGO_ENABLED=0`）** | 单二进制跨架构分发极简，Docker 无需安装 glibc C 依赖或 Oracle Instant Client |
| **业务元数据库** | **MySQL 8.0+、PostgreSQL 13+、Oracle 19c+、SQLite** | 生产支持 MySQL/PG/Oracle；内置 SQLite（`modernc.org/sqlite`）实现 `docker run` 零外部库一键试用 |
| **Oracle 业务库驱动** | **`github.com/sijms/go-ora/v2`（纯 Go）** | 零 Instant Client / CGO 依赖，与 `CGO_ENABLED=0` 静态构建兼容 |
| **审批流配置交互** | **可视化拖拽流程图画布（`@xyflow/react`）+ 属性抽屉** | 直观编排串签/会签/或签、条件分支、抄送、策略预检与自动执行节点 |
| **Web SSH 终端录屏** | **asciinema v2 格式（`.cast.gz`），按数据源/环境开关控制** | 生产环境默认开启录屏+回放，开发/测试环境默认可按需关闭；仅录输出流防盲打密码泄漏 |
| **环境分级与防呆水印** | **生产 / 测试 / 开发三级分级策略 + 生产环境全局水印** | 三级各自绑定 SQL/SSH 安全策略；生产环境在查询页、网格与 SSH 终端渲染防误操作斜向水印 |
| **SSH 高危拦截与高亮** | **可配高危命令规则 + 8+ 配色主题 + 4+ 语义输出高亮方案** | 桌面 `SshTerminal` 与 Web `xterm.js` 对齐实现输入/粘贴高危命令拦截、日志自动着色 |
| **部署形态** | **原生二进制直接部署 + Docker / Docker Compose** | 直接部署用单二进制 + `quesail-worker` + `systemd`；Docker 提供 `slim`（默认）与 `full`（含 JDK/重量运行时）双变体 |

---

## 三、Track 1 – Track 4 桌面端与分发需求明细

### Track 1：多格式内容检视器家族 + NoSQL JSON 对齐

1. **统一结构化内容检视与编辑组件**（延续 [json_code_view.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/json_code_view.hpp) / [json_code_view.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/json_code_view.cpp) 架构）：
   - 扩展支持 **XML / YAML / TOML / Properties** 的主题感知词法高亮、缩进格式化与块级折叠（`<tag>...</tag>`、YAML 缩进层级、`[section]`）；
   - 接入 [result_grid.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/result_grid.cpp) 单元格弹窗、[cell_inspector_drawer.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/cell_inspector_drawer.cpp)、[nacos_editor.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/nacos_editor.cpp)（随 `json/xml/yaml/properties/toml` 类型自动切换）、[etcd_key_editor.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/etcd_key_editor.cpp) 和 [zookeeper_editor.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/zookeeper_editor.cpp)；
   - 新增 **Hex 三栏检视器**（`Offset | Hex Bytes | Printable ASCII`），用于 `BLOB` / `BYTEA` / `VARBINARY` / `RAW` 字段的分片预览、字节串检索与只读导出。
2. **MongoDB / Elasticsearch 编辑器对齐**：
   - 在 [mongo_workbench_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/mongo_workbench_pane.cpp) 与 [search_workbench_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/search_workbench_pane.cpp) 的 `SqlEditor` 中补齐 JSON `{...}`/`[...]` 括号折叠、一键格式化/压缩快捷键和括号配对高亮，同时保留原有搜索/Mongo 补全能力与回归测试对象名兼容。
3. **连接环境分级 + 分级安全策略 + 生产环境全局水印（桌面端对齐 Web 端）**：
   - 统一 [types.hpp](file:///Users/a9/Projects/Quesail/include/quesail/types.hpp) 与 [connection_options.hpp](file:///Users/a9/Projects/Quesail/include/quesail/connection_options.hpp) 中的环境等级展示与配置入口，新建/编辑连接（数据库、SSH、中间件等）时显式提供 **开发（Development）/ 测试（Testing）/ 生产（Production）** 三级选择器，并向下兼容现有 `Staging`/`Unspecified` 值；
   - 按环境自动应用差异化安全策略（见下表 4.7 策略矩阵）：如开发放行直接操作、测试高危操作二次确认与回滚预览、生产强制高危拦截/默认只读解锁机制与提交审批引导；
   - **生产环境透明防误操作水印**：桌面端在所有激活了“生产”级别连接的查询编辑器、表数据网格、对象设计器与 SSH 终端视图上，叠加 `WA_TransparentForMouseEvents` 无阻塞透明斜向水印（展示 `生产环境 · PRODUCTION`、连接名、用户名/时间，配色读取 `activeThemeSpec()`，零硬编码色值且不影响点击与选字）。
4. **桌面 SSH 终端高危命令拦截 + 多套终端高亮（[ssh_terminal.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/ssh_terminal.hpp)）**：
   - 输入回车或粘帖多行指令前实时匹配可配置高危命令规则集（如 `rm -rf /`、`mkfs`、`dd of=/dev/`、`shutdown`/`reboot`、`iptables -F`、`curl ... | bash`、`systemctl stop ...` 等），按环境执行 `告警 / 二次确认放行 / 阻断`；
   - 支持 **8+ 套终端配色主题**与 **4+ 套语义输出高亮方案**（通用运维日志、数据库日志、K8s/Docker 容器日志、网络诊断日志 + 用户自定义正则），无 ANSI 颜色的纯文本输出也能自动突出关键字段与级别。

### Track 2：高频 SQL 编辑器与结果网格手感（Power Grid）

1. **结果集 Diff 对比**：在多结果标签页中支持任意两个结果网格（如“结果 1” vs “结果 2”）按主键列或行号对齐对比，高亮新增行、缺失行及差异单元格，支持差异导出。
2. **外键一键跳转 & 悬停预览**：数据网格与查询结果识别外键元数据后，支持快捷打开外键引用记录卡片预览，或新开目标表数据页按外键值精准过滤定位。
3. **多光标编辑与全局命令面板**：
   - `SqlEditor` 支持 `Cmd+D`（逐次选中下一个相同词）多光标同步编辑与 `Esc` 退出多光标；
   - 升级 [quick_jump_dialog.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/quick_jump_dialog.cpp) 为全局命令面板（`Cmd+Shift+P`），统一检索菜单动作、对象目录、本地查询历史与代码片段。
4. **监控 → 执行计划 → AI 优化闭环**：在 [db_monitor_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/db_monitor_pane.cpp) 活动会话与慢查询视图选中 SQL 后，一键发送至 [lineage_plan_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/lineage_plan_pane.cpp) 查看计划并触发 AI 改写、索引建议与优化前后计划 Diff。

### Track 3：跨库迁移规则沉淀 & 比对回滚闭环

1. **高频异构迁移确定性 IR 补强**：
   - 围绕 **Oracle / SQL Server / MySQL → PostgreSQL / 达梦 DM8 / OceanBase / KingbaseES** 高频组合，补齐触发器 `NEW/OLD/inserted/deleted`、物化视图增量/全量降级、分区子句、大小写双引号识别、自增列/序列及列存索引跳过规则与回归测试，降低对 AI 多轮重试的依赖。
2. **结构/数据比对逆向回滚脚本与审查报告**：
   - [schema_compare_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/schema_compare_pane.cpp) 和 [data_compare_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/data_compare_pane.cpp) 生成同步 SQL 时，同步生成**逆向回滚脚本**（复用 [sql_policy_guard.hpp](file:///Users/a9/Projects/Quesail/include/quesail/sql_policy_guard.hpp)）与可分享的 **HTML / Markdown 变更审查报告**。

### Track 4：包管理器分发 & 应用内运行时下载闭环

1. **主流包管理器发版模板**：新增 **Homebrew Cask**（macOS）、**Winget + Scoop**（Windows）、**Flatpak**（Linux）清单模板与发布脚本并接入 CI。
2. **应用内 JRE 与模块化驱动下载闭环**：在驱动与运行时管理页支持选择平台对应 JRE 与厂商/开源驱动包，提供下载进度条、取消、SHA-256 校验、目录解压激活、镜像源切换与裸 Win7 SP1 缺少 KB2999226 (UCRT) 的明确诊断提示。

---

## 四、Track 5 企业级自托管 Web 平台与插件生态详规

### 4.1 四引擎业务元数据库规范（MySQL / PostgreSQL / Oracle / SQLite）

1. **驱动与编译约束**：
   - MySQL：`go-sql-driver/mysql`（8.0+，`utf8mb4`、`parseTime=true`）
   - PostgreSQL：`github.com/jackc/pgx/v5/stdlib`（13+）
   - Oracle：`github.com/sijms/go-ora/v2`（19c+，纯 Go 协议，免 Instant Client）
   - SQLite：`modernc.org/sqlite`（零 CGO 内嵌体验库，默认开启 WAL 模式）
2. **跨库 DDL 与 SQL 兼容硬规则**：
   - **主键**：全表统一使用应用层生成的 36 位有序 UUIDv7 字符串主键（`VARCHAR(36)`），禁用自增/序列依赖。
   - **命名**：表名、列名、索引名严格 **<= 30 个 ASCII 小写字母/数字/下划线**，避开 `user`、`order`、`comment`、`level`、`size`、`date`、`mode` 等三库保留字（例如使用 `sys_user`、`sql_ticket`、`remark`、`risk_level`）。
   - **字符串与空值**：业务层统一视“空字符串 `""` 与必填占位”显式区分（Oracle 会将 `""` 视为 `NULL`），非空短字段严禁以 `''` 默认值配合 `NOT NULL`；大文本字段（SQL 内容、审批流程图 JSON、审计详情）使用抽象文本类型（`TEXT` / `CLOB`），**禁止在 `WHERE`、`ORDER BY`、`GROUP BY` 或 `DISTINCT` 中直接出现大文本列**。
   - **迁移机制**：内置版本化 DDL 迁移器（`schema_migrations`），启动时校验连接与库版本，幂等执行建表与索引升级。
   - **凭据安全**：数据源密码、SSH 密码与私钥全部经 **AES-256-GCM** 加密落盘，主密钥由环境变量 `QUESAIL_MASTER_KEY` 或密钥文件注入；支持轮换密钥脚本。

### 4.2 组织、用户、角色与四层 RBAC 权限模型

1. **账号与认证**：
   - 支持**超级管理员初始化**、创建/编辑/停用/解锁用户、密码策略（复杂度、失败锁定次数、首次登录改密）、`Argon2id` 密码哈希与 `JWT Access + HttpOnly Refresh Token`。
   - 支持配置 **LDAP / AD** 与 **OIDC / OAuth2** 企业单点登录及外部组到内部角色的自动映射。
2. **项目/工作空间**：支持按项目/团队隔离数据源、服务器资产、审批流模板与工单列表。
3. **四层细粒度 RBAC 权限模型**：
   - **内置系统角色**：`SuperAdmin`（系统超管）、`DBA`（库管/执行者）、`Reviewer`（审批人）、`Developer`（研发提交/查询）、`Auditor`（只读审计）；支持**克隆或从零创建自定义角色**。
   - **四层权限校验**（每次 API/WS 请求在 Go 网关强制鉴权，**绝不信任前端裁剪**）：
     1. **菜单/管理权**：用户管理、角色管理、数据源管理、审批流管理、脱敏规则、系统设置、审计查看。
     2. **资产范围权**：项目 → 数据源/SSH 主机 → 数据库/Schema → 表（支持通配规则与临时授权有效期）。
     3. **操作能力权**：只读查询、结果导出（行数上限与审批阈值）、提交 SQL 工单、提交导出工单、执行工单、Web SSH 终端、SFTP 上传/下载/删除、服务器运维启停控制。
     4. **动态数据脱敏**：查询结果与导出文件按角色及敏感列规则实时脱敏（手机号、身份证、邮箱、银行卡、密钥等）。

### 4.3 工单系统与可视化拖拽审批流引擎

1. **三大工单类型**：
   - **SQL 变更工单**：DDL / DML 变更脚本，支持多语句拆解、影响表/语句统计与定时窗口。
   - **数据导出工单**：超限行数或含未脱敏敏感字段的 SQL 导出申请，审批通过后生成一次性加密下载链接（带有效期与下载次数限制）。
   - **权限申请工单**：申请指定数据源/数据库/表的查询、导出或指定主机 SSH 访问权限（支持 1 小时～30 天过期自动回收）。
2. **可视化拖拽审批流编排器（`@xyflow/react`）**：
   - 画布节点类型：
     - **触发起点**：工单发起人/来源信息
     - **SQL 策略预检节点**：自动调用 C++ Worker `sql_policy_guard` 判定风险等级与阻断项
     - **条件分支节点（排他网关）**：按环境（生产/预发/测试）、工单类型、SQL 风险等级（高/中/低）、影响行数、含 DDL 等条件分流（强制包含 `默认/兜底分支`）
     - **人工审批节点**：支持 **单签 / 会签（全部通过）/ 或签（任一通过）**；审批人可按角色（如项目 DBA）、指定用户集合或项目负责人动态解析
     - **抄送通知节点**：Webhook（飞书/钉钉/企业微信/Slack）/ 邮件通知
     - **执行节点**：支持审批通过后**人工触发**、**立即自动执行**或**预约定时窗口执行**
     - **结束节点**
   - **工程硬规则**：
     - 发布审批流时后台执行 **DAG 无环校验、全节点连通性校验、默认分支兜底校验**；
     - **版本不可变快照**：每张工单创建时绑定当时的审批流版本快照（JSON），后续修改或停用模板不影响任何在途工单；
     - **运行态流程图展示**：工单详情页复用同一画布只读高亮显示“已完成 / 当前停留 / 未到达 / 已驳回”节点。
3. **工单生命周期与回滚闭环**：
   - 提交前强制预览 `sql_policy_guard` 风险项、目标方言校验结果与 `PreChangeRollbackPlan`（逆向回滚脚本）；
   - 执行时通过 Go 独占任务协程 + C++ Worker **非共享短连接**顺序执行并通过 SSE/WS 实时输出每条语句耗时与影响行数；
   - 执行完成或中途失败后支持一键基于预先生成的回滚脚本发起**回滚工单**。

### 4.4 Web 工作台、SSH 终端、SFTP、服务器运维与审计

1. **Web SQL 工作台**：
   - 左侧对象树（严格按当前用户 RBAC 与动态可见性过滤库/表/视图）
   - 多标签 CodeMirror 6 SQL 编辑器（语法高亮、对象补全、SQL 格式化、括号与语句块折叠、选中执行、草稿本地恢复）
   - 虚拟化结果网格（`@tanstack/react-table` + `@tanstack/react-virtual`：分页、列宽拖拽、单元格 JSON/XML/YAML/Hex 弹窗、受权限控制导出 CSV/JSON/XLSX）
2. **Web SSH 终端（`xterm.js` + WebSocket）、高危拦截、多套高亮与 asciinema 录屏**：
   - 支持多主机终端标签、窗口尺寸实时同步（`PTY resize`）、心跳保活、空闲超时断开与管理员强制踢出在线会话；
   - **高危命令拦截提示**：输入回车与多行粘贴命令均触发前端预检 + Go 网关侧二次校验（支持“单次二次确认放行并记入高危审计”与强制阻断两种模式）；
   - **多套配色与语义高亮**：与桌面端共享同一套 8+ 种终端配色方案与 4+ 套语义输出高亮规则（利用 `xterm.js` 装饰与高亮扩展对日志级别、IP、SQL/Oracle 错误码、时间戳等自动着色）；
   - **asciinema v2 录屏（`.cast.gz`）默认按数据源/SSH 资产的环境开关控制**：
     - **生产环境资产**：默认开启录屏 + 命令行输入审计；
     - **开发/测试环境资产**：按资产开关配置（默认可关闭或仅记会话元信息）。
   - **只录 stdout/stderr 输出流**，绝不直接记录原始 stdin 按键（防止用户在 `sudo` 或 `mysql -p` 密码提示后盲打的密码明文进录像）。
   - 审计中心内置 `asciinema-player` 支持按时间轴在线回放、倍速播放与关键字定位。
3. **Web 数据库健康巡检与慢 SQL 诊断中心**：
   - **数据库健康巡检**（复用 C++ `quesail-worker` 的 [health_inspection.hpp](file:///Users/a9/Projects/Quesail/include/quesail/health_inspection.hpp)）：
     - 支持立即手动巡检与 Cron 定时巡检（如生产库每日凌晨自动全检）；
     - 生成 0–100 健康评分、五大维度明细（配置、性能、锁与会话、存储与膨胀、安全合规）、历史趋势对比图、异常项 Webhook/邮件告警，支持导出 Markdown/HTML 报告及一键触发 AI 根因建议。
   - **慢 SQL 与实时会话/锁排障**：
     - 慢 SQL 分析中心（按总耗时、平均耗时、执行次数、扫描行数排序 + SQL 指纹聚合，覆盖 MySQL/PostgreSQL/Oracle/SQL Server/达梦/OceanBase 等）；
     - 实时活动会话与阻塞锁等待树（具备权限的 DBA 二次确认后可安全 Kill 阻塞会话并记录审计）；
     - **一键闭环优化**：慢 SQL → 查看执行计划 → AI 索引/改写建议 → 一键预填创建“索引/SQL 变更工单”并进入审批流。
4. **在线 SFTP & 服务器管理面板**：
   - SFTP：目录浏览、流式分片上传/下载（大文件不经过内存全量缓冲）、新建目录/重命名/删除（按权限控制）、文本与 JSON/YAML 配置文件在线查看/保存。
   - 服务器管理：Go 转发指令至目标主机后调用 C++ `quesail-worker` 的 `server_tools` 解析能力，结构化展示 **进程、Systemd 服务、Docker 容器、Nginx 配置、FRP、防火墙、DNS、Python 环境**（复用同一份后端解析器，零重复维护）。
5. **全链路操作审计中心**：
   - 不可篡改追加写入用户登录、权限变更、SQL 查询文本与耗时/脱敏标识、工单审批流转、SSH 会话、高危拦截放行、录屏文件索引、SFTP 文件传输，支持时间/人员/IP/风险等级检索与合规导出。

### 4.7 连接环境三级策略与生产水印规范（跨桌面与 Web 统一）

| 环境级别 | 标识色与 UI 呈现 | SQL 执行与变更策略 | SSH 与运维策略 | 录屏与审计默认值 |
| --- | --- | --- | --- | --- |
| **开发（Development）** | 绿/青色低干扰标签 | 允许直接执行 DDL/DML，仅极端高危规则（如无 WHERE 整表 DELETE）轻量提示 | 仅对 `rm -rf /` 等极危命令警示，允许普通调试 | 默认关闭强制录屏，保留基础操作审计 |
| **测试（Testing）** | 琥珀/黄色提示条 | 高危写操作弹窗二次确认 + 预览回滚 SQL；Web 端可按项目配置免审或单人快审 | 对删除、重启服务、改防火墙/sysctl 弹二次确认框 | 按资产开关按需开启录屏，记录全部 SQL/工单历史 |
| **生产（Production）** | 红色醒目徽标 + **全局斜向防误操作水印** | 默认只读解锁机制、强制高危阻断/需回滚方案（对接 `sql_policy_guard`）；Web 端写入统一走审批流 | 高危命令默认**强制二次确认或阻断**（如禁止直接停关键服务/清空目录），放行须填原因 | **默认开启 asciinema 录屏** + 强制完整全链路审计与定时巡检建议 |

- **生产环境水印展示元素**：`生产环境 · PRODUCTION | <连接名> | <当前用户> · <日期时间>`（多行斜向平铺，低透明度不影响代码与表格内容阅读）。
- **可配置策略表（`env_policy`）**：管理员可在后台自定义每个环境级别下的 SQL 策略集、导出免审行数阈值、SSH 危险命令动作矩阵以及是否强制开启水印与录屏。

### 4.5 C++ `quesail-worker` 与双部署形态

1. **C++ `quesail-worker` 常驻进程设计**：
   - 启动参数：`--socket /run/quesail/worker.sock`（权限 `0600`）、`--pool-idle-timeout`、`--max-connections`；
   - **双向安全校验**：只接收 Go 控制面通过本机 Unix Domain Socket 传来的 **已解密、已鉴权** 单次任务上下文（支持长度前缀 JSON-RPC 2.0）；
   - **通道隔离（防慢查询拖垮元数据）**：拆分快速通道（`schema`、`policy_check`、`format_sql`、`server_tools_parse`）与查询通道（`query`、`ticket_exec`）；
   - **严格会话池隔离**：查询连接池键必须包含 `(tenantUserId, connectionId, database, readOnly)`，**绝不跨用户复用数据库会话**；**工单变更执行强制使用独立独占短连接**并在执行完关闭，避免事务状态/临时表/会话变量残留；
   - **自愈**：Go 控制面监测 Worker 心跳或崩溃退出（如 ODBC/OCI 异常），立即标记在途请求失败并自动拉起新 Worker。
2. **原生直接部署与 Docker 部署**：
   - **直接部署**：发布 `quesail-web`（Go 单二进制，支持 `-embed-ui` 内嵌静态资源或指定 `-web-dir`）+ `quesail-worker` + `config.yaml` / 环境变量 + `systemd` 单元文件（明确 `User=quesail`、`LimitNOFILE`、Socket 目录权限）。
   - **Docker 部署**：
     - `quesail-web:vX.Y.Z-slim`（默认：Go 控制面 + 前端静态产物 + `quesail-worker` + 原生 C/C++ 驱动，体积克制）；
     - `quesail-web:vX.Y.Z-full`（额外附带 Eclipse Temurin JRE + JDBC Bridge 支持，满足达梦/金仓/Db2/Hive/Spanner 等 JDBC 数据源开箱即用）；
     - `deploy/docker/docker-compose.yml`：提供“SQLite 一行启动开箱版”与“MySQL / PostgreSQL / Oracle 外部业务库 + Caddy 自动 HTTPS 反代 + 持久化卷（录屏/加密配置/驱动目录）”生产编排模板。

### 4.6 插件生态闭环（Track 5.6）

- 在 `plugins/examples/` 提供 2 个完整独立进程样例插件（如 `markdown-dictionary-export` 导出插件、`data-anonymize-tool` 脱敏工具插件）+ `plugin-template` 脚手架；
- 补充集成测试覆盖 Manifest 校验、Ed25519 签名防篡改、超权限拒绝与子进程崩溃自动回收。

---

## 五、潜在问题、技术坑点与应对策略（请重点审阅）

| 序号 | 风险与坑点 | 为什么容易踩坑 | 本文档设定的硬性规避策略 |
| --- | --- | --- | --- |
| **1** | **Oracle 空串 `'' == NULL`、`CLOB` 比较与 30 字符标识符限制** | Go 代码若在 MySQL/PG 上随手写 `WHERE col != ''`、`ORDER BY long_text` 或 40 字符列名，切到 **Oracle** 直接报错或全表扫描/判空失效 | ① 严守 <=30 字符小写标识符与禁用保留字 ② SQL 脚本/审批图/审计载荷等大字段严禁进入 `WHERE/ORDER BY/DISTINCT` ③ 空串/NULL 语义在 Repository 层显式规范并通过 CI 四库对照回归 |
| **2** | **SQLite 零外部库模式在并发审批/高审计吞吐下的 `SQLITE_BUSY` 写锁问题** | SQLite 同一时刻只允许一个写事务；如果多人同时跑查询写审计 + 审批工单，直接报 `database is locked` 且无法多副本部署 | ① SQLite 连接池**强制单写连接（`MaxOpenConns=1` 写通道或写序列化队列）+ WAL 模式 + `busy_timeout=5000`** ② 登录界面及系统监控显式提示“SQLite 仅限单实例体验，生产请使用 MySQL/PostgreSQL/Oracle” |
| **3** | **`go-ora` 纯 Go Oracle 驱动的能力边界** | `go-ora/v2` 免除 Instant Client 依赖，但它**不支持读取本机 `tnsnames.ora`、外部 OS 认证或部分老式 Oracle Wallet (cwallet.sso) 特性** | ① Oracle 元数据库配置明确使用标准 EasyConnect（`host:port/service_name`）+ TLS 证书配置 ② 明确写入文档说明，企业若必须走复杂 TNS/Oracle Wallet 则建议将**业务元数据库**部署在 MySQL/PG，而将 **Oracle 作为被管理数据源**走 C++ Worker 的 ODPI-C/OCI |
| **4** | **可视化拖拽审批流程图（React Flow）画出“死循环/无出口/改版破坏在途工单”** | 自由画布比固定表单多出拓扑环路、悬空节点、条件分支未覆盖所有枚举值、以及管理员改流程导致正在审批中的工单找不到下一节点 | ① 后端保存/发布时必跑 **DAG 环路与孤立节点检查**，条件网关强制要求连接一条`默认/兜底分支` ② 工单提交时固化**流程图版本不可变快照**，新修改只作用于新工单 ③ 不支持复杂任意循环回退节点，驳回统一回退到“已驳回（可重新编辑重提）”状态 |
| **5** | **Web SSH asciinema 录屏的敏感信息泄漏与磁盘爆炸风险** | ① 若录制 `stdin` 按键，用户输 `sudo`/数据库密码会明文入库 ② 容器里执行 `cat` 大文件或 `top/tail -f` 几分钟就能产生上百 MB 录像，打满宿主盘 | ① **只录经过终端状态机脱敏后的输出流（或暂停录制输入）**，并提示严禁在终端打印明文秘钥 ② 强制开启实时 `gzip` 流式压缩（`.cast.gz`）、单会话录制体积上限（默认 50 MB，超限自动截断记审计告警）与定时 TTL 自动清理策略 ③ **Docker 多副本警示**：多副本负载均衡时录屏必须写共享存储（NFS/S3 挂载），`docker-compose` 默认单实例网关避免本地盘分裂 |
| **6** | **C++ Worker 连接池“跨用户复用会话污染”与“慢查询饿死系统”** | 数据库会话带有临时表、事务、`SET` 变量、角色权限；且 `queries` 若与轻量元数据共享 16 个工作线程，16 个慢查询就会让所有人的对象树都刷不出来 | ① 连接池 Key 强制包含 `(userId, connectionId, database, readOnly)`，且**工单执行用独占短连接**，用完即销毁 ② Worker 拆出独立快慢通道（如 8 个元数据/策略快速线程 + 可配并发查询线程） ③ Unix Socket 严格 `0600` 权限，防同机未授权进程调用 |
| **7** | **Docker 镜像体积膨胀 & 7 个 Agent 并发改同一批文件产生合并冲突** | C++ + Qt6 + 所有云/ODBC/Java 运行时全打包进镜像很容易超过 2–3 GB；多 Agent 同时改 `CMakeLists.txt`、`tools.json`、`main_window` 会互相覆盖 | ① Docker 拆分 **`slim`（免 JDK，默认推荐）** 与 **`full`（带 JRE+JDBC）** 两个镜像变体 ② 按 **Wave 0 冻结契约 → Wave 1/2 文件独占边界修改 → Wave 3 主协调统一登记 `CMakeLists.txt` 与跑 `extract-i18n.py` + 8 语言翻译** 的波次顺序执行 |
| **8** | **SSH 高危命令拦截被绕过，或在 `vim`/`top` 等交互全屏模式误弹提示** | 用户用 `↑` 历史命令回调、Tab 补全、`alias` 别名、变量拼接/`base64` 解码执行时，纯前端字符拦截捕获不全；而在 `vim`/`less`/`htop` 里按方向键或字符可能被误当成普通命令 | ① 明确产品定位：**SSH 拦截是“防手抖误操作护栏”，不是提权安全沙箱**（真正的命令越权隔离仍须靠目标机 OS `sudoers` 与受控账号实现） ② 支持对完整命令行（含常见绕过如 `sh -c`/`base64 -d \| bash`）与**多行粘贴**做统一预检，同时识别终端 `alternate screen` 模式自动静默全屏 TUI ③ 在允许一次确认放行时将完整命令记录进高危审计日志 |
| **9** | **SSH 多套语义日志高亮在高频刷屏下卡顿，以及生产水印干扰交互/选字** | `cat` 万行无换行大日志或高频 `tail -f` 时，如果在全量缓冲区重跑多套正则会瞬间卡死 UI；桌面端手写水印处理不好容易遮挡鼠标事件或违反深浅色主题对比度 | ① SSH 语义高亮严格限制**仅扫描当前视口可见行 + 上下缓冲区、单行最长 4 KB、30–50ms 防抖合批**，高吞吐刷屏期间自动暂停逐行语义着色并在停流后补染 ② 桌面端水印使用独立透明顶层覆盖控件设置 `Qt::WA_TransparentForMouseEvents`，颜色强制读取 `activeThemeSpec()` 计算低对比安全 alpha；Web 端使用 AntD `<Watermark>` 附带防 DOM 移除校验 |

---

## 六、多 Agent 协作波次与验收门禁计划

### Wave 0 · 契约先行冻结（启动并发前必须完成）
由主协调产出并锁定以下 **3 份核心契约**，作为 Agent E / F / G 并行开发的唯一接口基准：
1. `docs/specs/worker-rpc-v1.md`：Go 控制面 ↔ C++ `quesail-worker` 的 Unix Socket 帧格式、方法（`query` / `schema` / `policy_check` / `rollback_plan` / `format_sql` / `health_inspect` / `slow_sql` / `db_monitor` / `kill_session` / `server_ops` / `cancel`）与错误码。
2. `docs/specs/web-db-schema-v1.md`：兼容 MySQL / PostgreSQL / Oracle / SQLite 的完整表结构 DDL 规范（`sys_user`、`sys_role`、`sys_project`、`data_asset`、`env_policy`、`ssh_cmd_rule`、`workflow_tpl`、`sql_ticket`、`ticket_approval`、`inspect_schedule`、`inspect_report`、`audit_log`、`ssh_recording`）。
3. `docs/specs/web-openapi-v1.yaml`：Web 前端 ↔ Go 控制面的全部 REST / SSE / WebSocket 接口规范（含认证、RBAC、环境策略/水印配置、React Flow 流程结构、工单、健康巡检、慢 SQL、Web SSH/SFTP 与高亮规则）。

### Wave 1 & Wave 2 · 七路 Agent 并行开发边界

| Agent | 负责范围 | 独占目录 / 文件边界 |
| --- | --- | --- |
| **Agent A** | **Track 1 + 桌面安全与 SSH 终端增强**：XML/YAML/TOML/Hex 统一检视器、NoSQL JSON 折叠、生产水印覆盖组件、SSH 高危拦截与多套终端高亮 | `apps/desktop/*_code_view*`、`cell_inspector_drawer.*`、`result_grid.cpp`、`mongo_workbench_pane.*`、`search_workbench_pane.*`、`nacos_editor.cpp`、`etcd_key_editor.cpp`、`zookeeper_editor.cpp`、`ssh_terminal.*`、`ssh_pane.*`、生产水印覆盖组件 |
| **Agent B** | **Track 2 + 环境分级接入**：结果集 Diff、外键跳转、多光标、命令面板、监控优化闭环、连接环境（开发/测试/生产）分级策略接线 | `apps/desktop/data_pane.*`、`query_pane.*`、`quick_jump_dialog.*`、`db_monitor_pane.*`、`lineage_plan_pane.*`、`connection_dialog.*` |
| **Agent C** | **Track 3**：异构迁移 IR 规则 + 比对回滚与审查报告 | `src/core/migration_*`、`apps/desktop/schema_compare_pane.*`、`apps/desktop/data_compare_pane.*`、`tests/*migration*` |
| **Agent D** | **Track 4 + 5.6**：包管理器分发 + JRE/驱动下载 + 插件样例 | `scripts/`、`.github/workflows/`、`apps/desktop/driver_manager_pane.*`、`plugins/examples/` |
| **Agent E** | **Track 5.5**：C++ 常驻 `quesail-worker` 引擎与会话池（含巡检、慢 SQL、活动会话、策略评估） | `apps/tools/quesail_worker*`、`src/core/worker_*`、`tests/worker_*` |
| **Agent F** | **Track 5.1–5.5**：Go 控制面（四库支持、RBAC、环境策略、工单、审批流、巡检/慢 SQL 调度、SSH/高危拦截/SFTP、审计） | `services/web-api/` |
| **Agent G** | **Track 5.4 & 部署**：React 19 + AntD 6 前端（含生产水印、React Flow、`xterm.js` 拦截与多套高亮、巡检/慢 SQL 面板）+ 部署与 Docker | `apps/web/`、`deploy/` |

> **冲突控制铁律**：Wave 1/2 期间各 Agent 不得私自批量修改根级 [CMakeLists.txt](file:///Users/a9/Projects/Quesail/CMakeLists.txt) 和 7 个非简体中文 `resources/i18n/*` 翻译文件；新文件和新增中文键先登记在各自模块，由 **Wave 3** 统一收口并执行翻译与门禁检查。

### Wave 3 · 全局收口与验收门禁
1. 桌面端收口：`extract-i18n.py` + 补齐 8 语言包 + `bash scripts/check-ui-standards.sh`（8/8 通过）+ `ctest --output-on-failure` + `QUESAIL_WIN7` Qt 5.15 兼容性检查；
2. Web 后端门禁：`go test ./...`（含 **SQLite 全量单测 + Docker 起的真实 MySQL & PostgreSQL 集成测试 + Oracle 方言 SQL 生成校验**）；
3. Web 前端门禁：`pnpm typecheck && pnpm build` + 关键交互 E2E（审批流拖拽与 DAG 校验、工单预检执行、Web SSH 终端连接与回放）；
4. Docker 一键验证：`docker compose up`（SQLite 开箱模式与外部库模式）健康检查与容器安全基线扫描。
