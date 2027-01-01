# Quesail 架构审视与演进蓝图（Architecture Evolution Blueprint）

- **快照日期**：2026-12-31
- **适用范围**：`src/sql/`、`src/core/`、`src/drivers/`、`apps/desktop/`、`apps/web/`、`services/web-api/`、`apps/tools/`
- **关联决策记录**：[ADR 索引](adr/README.md) · [目标依赖图](architecture-deps.mmd) · [行数棘轮基线](../scripts/file-line-limits-baseline.json)

> 本文沉淀了从**工程模块层**与**更高阶系统范式层**对 Quesail 百万行级代码库的全景架构审视，明确当前的核心护城河、结构性痛点、可落地的架构设计方法，以及未来 3–5 年的渐进式演进路线图。

---

## 一、现状全景与量化画像

基于当前代码库实测统计，Quesail 已成长为一个**约 185 万行+ 代码、覆盖 245 种 `DatabaseKind` 枚举值**的多端数据库工程平台：

| 模块 | 文件数 | 代码行数（LOC） | 核心职责 |
| --- | ---: | ---: | --- |
| `src/sql/` | 686 | ~356,218 | 独立 SQL 编译器（词法 / 增量 CST / 语义 / IR / 优化器 / Lint / LSP / C API） |
| `src/core/` | 634 | ~432,400 | 连接、Catalog、DDL 设计、迁移、DBA 运维、Worker 协议、本地存储 |
| `apps/desktop/` | 919 | ~432,694 | Qt 6/5 桌面工作台（编辑器、结果网格、导航树、工具面板） |
| `src/drivers/` | 78 | ~25,964 | 原生与桥接数据库驱动 |
| `apps/web/` | 251 | ~109,871 | React / TypeScript Web 工作台前端 |
| `services/web-api/` | 271 | ~90,633 | Go API 网关、工单流转、治理与对象 Diff 后端 |
| `include/quesail/` | 584 | ~73,743 | 公共 C++ 头文件契约 |
| `apps/tools/` | 29 | ~11,119 | Go / C++ / Java 独立 Worker 工具 |
| `tests/` | 530 | ~323,645 | 单元、集成、模糊回归与离屏桌面 GUI 测试 |
| **合计** | **~3,982** | **~1,856,272** | **Desktop + Web + CLI + MCP 四端并行** |

关键耦合与规模指标：

- `DatabaseKind` 枚举值：**245 个**
- `src/core/` 与 `apps/desktop/` 中 `DatabaseKind::` 引用：**6,679 处**
- `src/core/` 与 `apps/desktop/` 中按 `driver/kind` 的 `switch` 分支：**354 处**
- `include/quesail/database.hpp` 单一基类虚函数数量：**32 个**
- 自动化工程质量棘轮门禁：**18 项**（`scripts/check-ui-standards.sh`）

---

## 二、核心架构优势（护城河）

1. **SQL 语言平台分层极为干净（最具复利的核心资产）**
   - `syntax -> sema -> ir -> optimizer / ide -> lint -> lsp -> c_api` 形成严格单向 DAG（见 [architecture-deps.mmd](architecture-deps.mmd) 与 [ADR-0001](adr/0001-sql-tooling-qt-independence.md)）。
   - 完全独立于 Qt 与 UI，具备增量 CST、语义类型推导、SQL 等价性验证、LSP 与 C API，具备像 `rust-analyzer` / `sqlglot` 一样作为独立底座引擎对外复用的潜力。
2. **“棘轮式”工程治理体系成熟（百万行不崩的关键）**
   - 由 [ADR-0004](adr/0004-ratchet-based-quality-gates.md) 驱动的 18 项自动门禁覆盖：行数棘轮、Qt 5.15 / C++17 兼容、原生子窗口与 macOS `IOSurface` 卫生、架构边界、头文件扇出、目标 DAG、`QueryLimits` 上界、8 语言 100% i18n、扁平 UI 规范。
3. **运行时资源有界与隔离意识强**
   - Driver session 严格归属 worker 线程（[ADR-0002](adr/0002-worker-thread-driver-isolation.md)），严格约束结果行数、单元格字节与缓存上限，拒绝 widget-per-cell（[ADR-0003](adr/0003-qt-native-child-window-and-iosurface-hygiene.md)）。
   - JDBC、Mongo、Kafka、Cassandra、DuckDB 等重依赖已拆分至外部 Worker 进程，隔离崩溃与依赖冲突。
4. **声明式能力模型已破冰**
   - [ADR-0005](adr/0005-capability-driven-query-surface.md) 的 `QuerySurfaceSpec` 与 `NodeAction` 策略表已经开启了从“散落 `if (isXxx)`”向“声明式能力矩阵”迁徙的第一步。

---

## 三、工程与模块层 6 大结构性瓶颈

1. **“表达式问题（Expression Problem）”失控**
   - 245 种 `DatabaseKind` 导致 6,679 处硬编码引用与 354 个 `switch`。系统按功能纵向切分，新增或深化一个数据源往往横跨十几个超大文件做“霰弹式修改（Shotgun Surgery）”。
2. **`quesail_core` 成为巨石单体，核心接口过胖**
   - 43.2 万行、634 个文件全部打包进单一 `quesail_core` 目标，内部缺乏限界上下文边界（迁移引擎、SSH 隧道、AI Agent、表设计、DBA 运维、Web Worker 协议混杂）。
   - `Database` 单一基类塞入 32 个虚函数（SQL、Redis、Mongo、Search、MQ、Graph、KV 混合），违背接口隔离原则（ISP），放大编译扇出与耦合。
3. **上帝文件与 `MainWindow` 超级中介者（God Mediator）**
   - 遗留巨型文件集中在系统主干：`worker_protocol.cpp`（7,058 行）、`migration_agent.cpp`（5,063 行）、`table_design.cpp`（4,878 行）、`migration_engine_sql.cpp`（4,827 行）、`ai_assistant.cpp`（4,738 行）、`editor.cpp`（4,391 行）、`navigation_pane.cpp`（4,323 行）、`query_pane.cpp`（3,626 行）。
   - `MainWindow` 虽拆分为多个 `.cpp`，但仍持有 30+ 控制器指针并声明 15+ 个 `friend` 函数，把壳层与业务逻辑绑在一起。
4. **Desktop / Web / Go 后端存在手写胶水与双写漂移**
   - C++ `worker_protocol.cpp`（7,058 行）、Go `object_diff.go`（3,074 行）、TS `api.ts`（4,676 行）与 `client.ts`（3,291 行）三端各自手写 DTO 与校验，部分领域逻辑在 C++ 与 Go 间重复实现。
5. **异步并发模型碎片化 & UI/业务强耦合**
   - 各 `*Pane` 各自手写 `createGuardedThread + QPointer + requestSeq_ + Cancellation + 嵌套 lambda`，且把 UI 渲染、SQL 拼接、线程管理与本地 SQLite 读写耦合在一起，导致单测不得不拉起离屏 `MainWindow`（单套耗时 7–16 秒）。
   - `LocalStore` 缺少进程内变更事件总线，局部依赖摘要轮询（如 `connectionsDigest`）或 JSON 字符串透传。
6. **冷启动全量静态汇聚与依赖冲突**
   - 主程序一次性链接 52 个 Framework/dylib（含 32 MB `libicudata` 以及因上游 ABI 差异并存的 `libcrypto.3.dylib` 与 `libcrypto.4.dylib`），冷启动为全部长尾引擎支付符号绑定与页缺页成本。

---

## 四、工程级架构改进方法（7 大模式）

| # | 设计方法 / 模式 | 核心落地方式 | 直接收益 |
| --- | --- | --- | --- |
| 1 | **Microkernel + Capability/Trait Registry** | 将 `Database` 32 个虚函数按 `queryInterface<Trait>()` 拆为正交 Trait（`ISqlExecutor`、`ICatalogProvider`、`ITableDesigner`、`IStorageInspector`、`IRedisOps`、`IDocumentStore`）；引入全局 `EngineRegistry` 自注册能力与工厂 | 把 [ADR-0005](adr/0005-capability-driven-query-surface.md) 推广到全系统，逐步消除 354 处 `switch`，符合开闭原则（OCP） |
| 2 | **Domain-Driven Modular Monolith** | 将 `quesail_core` 按限界上下文拆分为 `quesail_foundation`、`quesail_connectivity`、`quesail_catalog_ddl`、`quesail_transfer_migration`、`quesail_dba_governance`、`quesail_ai_agent` 6 个编译期隔离的子库 | 缩短增量编译、降低头文件扇出、为后续插件化奠定边界 |
| 3 | **Command Bus + Contribution Points** | 引入统一 `CommandRegistry`（ID / 图标 / 标签 / 快捷键 / `WhenClause` / 执行器）与 `WorkbenchContribution`；菜单、工具栏、`Ctrl+K`、右键菜单与 MCP 工具共享同一注册表 | 剥离 `MainWindow` 的 `friend` 与业务胶水，让 `MainWindow` 收敛为 < 800 行的纯 Shell |
| 4 | **Schema-First / IDL 契约驱动** | 用单一 JSON Schema / OpenAPI / Protobuf 契约在构建期生成 C++ 编解码骨架、Go DTO/路由绑定与 TypeScript 强类型 Client | 消除三端手写样板代码与字段漂移，修改字段编译期报错 |
| 5 | **MVVM / Presentation Model + 单向数据流** | 复杂 `*Pane` 拆为无 QtWidgets 依赖的纯 C++ `ViewModel / Store`（输出不可变状态快照）+ 薄 Qt 视图层 | 80% 交互与状态机逻辑可用 0.05 秒纯单测覆盖，逻辑更易与 Web 端对齐 |
| 6 | **Structured Concurrency（`TaskScope`）** | 挂在每个 Pane/Controller 上的生命周期作用域：`scope.runLatest(key, workFn, onUiResult)` 自动取消旧任务、丢弃过期结果、析构统一回收，底层走隔离有界线程池 | 统一异步编程范式，根治“关页回调”与“慢响应覆盖快响应”竞态 |
| 7 | **Out-of-Process Driver Host / Dynamic Plugin ABI** | 重型/长尾/不同 OpenSSL ABI 的原生驱动收口到按需加载的动态插件或独立 Driver Host 进程 | 主进程极致瘦身、彻底消除 `libcrypto.3/4` 冲突、实现驱动真正热插拔 |

---

## 五、更高阶的系统范式跃迁（6 大战略维度）

站到**系统范式、语义模型、人机协同（AI-Native）与复杂度经济学**的高度，决定 Quesail 未来 3–5 年天花板的是以下 6 个根本转变：

### 1. 控制面反转：从「重 GUI 客户端」跃迁到「Headless Control Plane」
- 摆脱 Navicat/DBeaver 的“重桌面进程作为大脑”范式，消除 Desktop / Go `web-api` / CLI-MCP “三个大脑”并存的割裂。
- 核心演化为 **Local-First / Remote-Capable 的无头控制面守护进程（Quesail Daemon）**，统一掌管连接池、元数据图谱、SQL 编译器、安全策略引擎、变更账本与任务调度。
- **Qt Desktop、Web React、CLI、VS Code 插件、MCP Agent 全部退化为地位平等的薄客户端（Thin Clients）**，通过强类型 RPC + Event Stream 通信；桌面重启不影响长任务/巡检，并可无缝演化为 Remote SSH / 团队中心化工作台。

### 2. 信息架构跃迁：从「功能孤岛缓存」到「Unified Semantic Graph（统一语义图谱）」
- 把 `CatalogNode`、`MetadataSnapshot`、`ColumnLineage`、`ObjectDependencies`、`SchemaCompare`、`DatabaseStorageSnapshot`、`PiiCompliance` 收敛为**一张单一、带版本、增量更新的响应式语义图谱**（参考 Salsa / Unity Catalog）。
- 节点 = 实例 / 库 / Schema / 表 / 视图 / 列 / 索引 / 例程 / 表空间 / 本地 SQL 脚本；边 = 外键、视图溯源、调用依赖、血缘、安全分级、空间/热点统计。
- 所有上层功能（悬停溯源、`DROP COLUMN` 跨库与脚本影响分析、存储瘦身顾问、AI 精准上下文裁剪）都变成**图上的纯派生查询（Derived Views）**，一次采集、全站复用、产生乘法效应。

### 3. 执行与变更范式：从「命令式点按钮」到「可验证变更流水线」
- 充分释放 Quesail 独有的 **35.6 万行自研 SQL 编译器 + 语义推导 + SQL 等价性证明器 + 迁移 IR** 筹码，把一切写操作统一抽象为一等公民 **`ChangePlan`**，强制流经同一条流水线：
  1. **Intent / Diff**：生成结构化变更意图与状态差分；
  2. **Deterministic Verify**：过 SQL 编译器做语法/语义/破坏性变更与 Policy-as-Code 校验；
  3. **Simulate / Dry-Run**：影子库 / 等价性证明 / 影响行数与空间锁风险预估；
  4. **Approve & Audit**：本地确认或团队工单审批，写入不可变审计账本；
  5. **Apply & Compensate**：原子或分批执行 + 确定性回滚脚本。
- 将产品定位从“更好看的数据库客户端”升级为**“可证明安全（Provably Safe）的数据库工程平台”**。

### 4. AI-Native 架构：确定性编译器作为概率性 Agent 的护栏（Verify-in-the-Loop）
- 大模型天生概率性强、易幻觉方言与字段；Quesail 握有稀缺的确定性编译器、类型检查、Linter、等价性证明器与有界安全护栏。
- 从“侧边栏 Chat 副驾驶”升级为 **`Agent 规划 -> 编译器/语义图谱确定性自检 -> Explain/沙箱验证 -> 风险门禁 -> 人类审批 -> 执行`** 的闭环。
- 贯彻 **`Action = Tool` 同源原则**：每个原子能力只定义一次（输入 Schema、风险等级、Dry-Run 能力、撤销策略），GUI 按钮、`Ctrl+K`、CLI、MCP Agent 共用同一条执行与审计通道。

### 5. 复杂度经济学：打破 $O(M \times N)$ 组合爆炸
- 245 种引擎 × N 种功能若继续全用 C++ `if/switch` 硬写，维护成本呈二次方增长 $O(M \times N)$。
- 降维到 **$O(M + N)$** 的两层结构 + 沙箱生态：
  - **内核层（~8–10 个核心协议内核）**：PG-Wire、MySQL-Wire、Oracle/OCI、TDS、SQLite/DuckDB、RESP、Mongo、HTTP/OLAP，用 C++/Go 深度打磨。
  - **数据驱动声明层（230+ 衍生/国产/云数据库变体）**：抽象为 **Engine Manifest Pack（JSON/YAML/DSL）**，声明继承内核、Catalog SQL、空间/内存探测 SQL、方言关键字差异、类型映射与图标。
  - **沙箱扩展边界（WASM / Out-of-Process JSON-RPC 插件）**：支持企业与社区不改主仓 C++ 代码即可接入私有数据源、定制 Lint/脱敏规则与审批回调。

### 6. 概念完整性与减法治理（Conceptual Integrity）
- 现有 18 项门禁擅长防止**微观腐化**，但还需防范**宏观概念熵增**（避免无限新增孤立的 Pane 与 Dialog）。
- **正交原语原则**：收敛为约 5 类核心工作台原语（`Resource Tree`、`Document/Code Surface`、`Data Grid Surface`、`Metric/Graph Surface`、`Change Plan Surface`），新需求优先组合原语而非新建专用窗体。
- **两个北极星架构指标**：
  - **复用杠杆率**：新功能在 Desktop / Web / CLI / MCP 四端共享核心逻辑的比例（目标 > 80%）；
  - **零代码扩展率**：新增一个衍生数据库或巡检规则所需修改的 C++ 行数（目标趋近于 0）。

---

## 六、演进架构蓝图

```mermaid
flowchart TB
    subgraph Today["当前形态：多端并行的重客户端架构"]
        direction LR
        D1["Qt Desktop (MainWindow + 30+ 控制器)"] --> C1["巨石 quesail_core (43万行 / 354处 switch)"]
        W1["Web React (11万行)"] --> G1["Go web-api (9万行 / 部分双写)"] --> C1
        M1["CLI / MCP"] -.->|"Local Socket"| D1
        C1 --> S1["独立 SQL 编译器 (35万行)"]
    end

    subgraph Next["目标形态：协议优先的数据库控制面 + 确定性 AI 协同平台"]
        direction TB
        Clients["薄客户端层：Qt Desktop / Web / CLI / VS Code / AI Agent (MCP)"]
        Proto["统一强类型协议层 (Schema-First RPC + Event Stream + Action=Tool 同源)"]
        subgraph Core["Quesail Headless Control Plane"]
            direction LR
            SG["统一语义图谱 (Catalog / 血缘 / 统计 / 合规)"]
            SQL["确定性 SQL 编译器 (CST / Sema / LSP / 等价证明)"]
            CP["统一变更流水线 (Plan -> Verify -> Approve -> Apply)"]
        end
        subgraph Engines["分层引擎层 O(M+N)"]
            direction LR
            K["8~10 核心协议内核 (Out-of-Process Driver Host)"]
            P["230+ 声明式方言/能力包 (Manifest + 沙箱插件)"]
        end
        Clients --> Proto --> Core --> Engines
    end
```

---

## 七、渐进式演进路线图（绞杀者模式 / Strangler Fig）

鉴于代码库已达 185 万行且处于高频交付阶段，**严禁停机大重写**；坚持“**新功能强制走新架构 + 老模块按热点逐个迁移**”：

| 阶段 | 周期参考 | 核心目标 | 关键交付与护栏 |
| --- | --- | --- | --- |
| **Phase 1：止血与收口** | 1–2 个月 | 冻结 `MainWindow` 与并发碎片膨胀 | 1) 引入 `TaskScope` 结构化并发（新 Pane 禁用手写 `QThread + requestSeq_`）；2) 引入 `CommandRegistry` + `PanelFactory`，棘轮禁止新增 `MainWindow` `friend`；3) 从 `quesail_core` 首批剥离 `quesail_migration` 与 `quesail_dba` 验证模块化单体 |
| **Phase 2：能力与契约统一** | 3–6 个月 | 消除 $O(M \times N)$ 热区与三端双写 | 1) 拆分 `Database` 胖接口为正交 Trait，将 `EngineRegistry` 推广到 Catalog / DDL / DBA；2) 引入 Schema-First IDL 生成 C++/Go/TS 协议胶水，逐步替代 `worker_protocol.cpp` 与 `api.ts` 手写段；3) 落地 Unified Semantic Graph v1（打通 Catalog、注释溯源、依赖与空间/内存指标） |
| **Phase 3：平台化与范式跃迁** | 6–12 个月 | 完成控制面反转与 AI 确定性闭环 | 1) 抽离 Headless Control Plane Daemon（Desktop/Web/CLI/MCP 统一接入）；2) 推广 Declarative Engine Manifest Pack + Out-of-Process Driver Host 插件化；3) 打通 `ChangePlan` 全链路与 Verify-in-the-Loop AI 闭环；4) 推进 `quesail-sql`（LSP + C API）独立版本化发布 |

### 建议后续沉淀的 ADR 清单

| 拟定编号 | 建议标题 | 解决的核心问题 |
| --- | --- | --- |
| `ADR-0006` | `EngineRegistry` & `Database` Trait Segregation | 终结 354 处 `switch (DatabaseKind)` 与 32 虚函数胖接口 |
| `ADR-0007` | `CommandRegistry` & Thin `MainWindow` Shell | 冻结 `MainWindow` 膨胀，统一菜单 / 快捷键 / `Ctrl+K` / MCP 入口 |
| `ADR-0008` | `TaskScope` Structured Concurrency for Desktop | 统一取消、防竞态与有界线程池，替代散落手写线程代码 |
| `ADR-0009` | Schema-First Protocol & Headless Control Plane | 消除 C++ / Go / TS 三端协议双写与“三个大脑”割裂 |

---

## 八、四大高阶支柱可执行演进计划（M1–M4，9 个月路线）

绝不停产重写，而是顺着代码库里已存在的 **4 颗种子** 做增量绞杀（Strangler Fig），并用棘轮门禁锁定每一步成果：

1. **复杂度经济学种子**：[query_surface_spec.hpp](../apps/desktop/query_surface_spec.hpp)（ADR-0005 声明式能力表 + 穷举不变式测试）
2. **语义模型种子**：[metadata_cache.hpp](../include/quesail/metadata_cache.hpp)（已有表/列/空值/注释/PK/FK/例程定义与 `MetadataLookupSlot`）
3. **AI-Native 种子**：[agent_access.hpp](../include/quesail/agent_access.hpp)（已有 `AgentPermission`、`AgentSqlWriteRisk`、`assessAgentSqlWriteRisk`、`AgentToolResult`）
4. **控制面范式种子**：`apps/tools/quesail_worker.cpp` + `apps/tools/agent_mcp.cpp` + `src/core/worker_protocol.cpp`

演进因果顺序：**复杂度经济学（Trait + Engine Manifest） + 语义模型（Semantic Graph）夯实底座 -> AI-Native（Verify-in-the-Loop + Action=Tool）释放复利 -> Headless Control Plane（统一控制面 + Schema-First 协议）完成收口**。

### 支柱一：复杂度经济学（$O(M \times N) \to O(M + N)$）

- **M1-A（零破坏 Trait 拆分）**：在 [database.hpp](../include/quesail/database.hpp) 增加 `template<typename T> T* queryInterface()`（旧虚函数全部保留兼容）。首批抽出 `IStorageInspector`、`ICatalogProvider`、`ITableDesigner`，严禁再往 `Database` 基类新增虚函数。
- **M1-B（`EngineRegistry` + 数据驱动 Manifest）**：新建 `include/quesail/engine_registry.hpp` 与 `resources/engines/*.json`（复用 `resources/i18n` / `resources/themes` 外置包模式）。以 **PG 衍生家族**（openGauss / Kingbase / Vastbase / HighGo / PolarDB PG / IvorySQL / Cloudberry / MogDB 等 ~15 个变体）为首个试点，将默认端口、能力位图、Catalog 覆盖 SQL、空间/内存探测 SQL、图标键从 C++ `switch` 迁到继承自 `postgres-wire` 的 JSON Manifest。
- **M1-C（棘轮门禁锁定）**：新增 `scripts/check-engine-switch-ratchet.py`（纳入 `scripts/check-ui-standards.sh`），记录 `354` 处 `switch (driver/kind)` 基线，只准降不准增。
- **M2-A（`quesail_core` 模块化切分）**：先拆出边界最干净的两个独立 CMake 目标：`quesail_dba`（监控/健康报告/空间与内存/存储瘦身）与 `quesail_migration`（迁移评估/IR/执行/校验）。
- **M4-A（Driver Host 插件化）**：长尾及 OpenSSL ABI 冲突（如 `libcrypto.3` vs `libcrypto.4`）的原生驱动按需走动态插件或独立 Worker Host 进程，主进程冷启动依赖降至 20 个 dylib 以内。
- **验收指标**：新增 1 个 PG/MySQL 衍生库修改 C++ 文件数从 ~12 个降至 ≤ 1 个（理想 0 个）；`switch` 基线降至 < 150。

### 支柱二：语义模型（Unified Semantic Graph）

- **M1-D（统一实体标识与 Layer 1 骨架）**：新建 `include/quesail/semantic_graph.hpp` 与 `src/core/semantic_graph.cpp`（纯 QtCore/C++，零 UI 依赖）。规范化 `EntityId = { profileId, database, schema, kind, name, column? }`，以现有 `MetadataSnapshot` 作为 Layer 1（结构层），增加统一索引与单调递增 `graphRevision`。
- **M2-B（惰性叠加 3 层语义边）**：
  - **Layer 2（静态语义边）**：接入 `column_lineage` 与 `object_dependencies`，建立 `View.Column -> BaseTable.Column`、`Routine -> Table`、`FK -> RefTable` 双向邻接表；
  - **Layer 3（运行时与治理切面）**：挂载 `DatabaseStorageSnapshot`（表大小/行数/索引占比）与 `PiiCompliance`（敏感分级）作为节点 Aspect；
  - **Layer 4（工作区脚本边）**：索引本地查询库与已打开 SQL Tab 引用的 `EntityId`。
- **M2-C（首批迁移 3 个高收益消费方）**：SQL 悬停提示与补全（视图多跳溯源 + 表大小/敏感标签）、`DROP / ALTER COLUMN` 反向影响预检（覆盖视图/FK/例程/本地脚本）、AI 1–2 跳子图检索（Graph RAG）。
- **验收指标**：同一连接元数据重复探测 SQL 次数下降 ≥ 60%；悬停溯源、DDL 预检与 AI 上下文 100% 共享同一图谱。

### 支柱三：人机协同 / AI-Native（Verify-in-the-Loop + Action=Tool）

- **M2-D（`CapabilityCatalog` 统一能力注册）**：融合 `agent_access.hpp` 与 `CommandRegistry`，每个原子操作只定义一次 `CapabilitySpec`（`id`、`inputSchema`、`riskTier`、`supportsDryRun`、`requiresApproval`），GUI 按钮、`Ctrl+K`、`quesail-cli`、MCP Server、内置 AI 助手共用同一注册表。
- **M3-A（`ChangePlan` 验证流水线与自动纠错闭环）**：新建 `include/quesail/change_plan.hpp` 与 `src/core/change_plan_pipeline.cpp`：
  - `SQL/DDL 提案 -> [1. SQL 编译器语法/语义/方言/Lint] -> [2. 语义图谱校验实体/影响面/PII/生产策略] -> [3. EXPLAIN/锁风险/等价性证明] -> [4. ChangePlan 制品（风险评级 + 确定性回滚 SQL）]`。
  - **Self-Correction Loop**：若第 1/2 步被编译器或图谱捕获错误，先将结构化诊断回喂 LLM 自动修正（最多 2 轮），避免低级幻觉直接暴露给用户。
- **M3-B（`ChangePlanCard` 交互升级）**：在 `ai_assistant.cpp` 中用结构化 `ChangePlanCard` 取代纯文本写操作建议，展示验证徽章、影响对象列表、回滚脚本及「模拟预演 / 审批执行 / 一键回滚」，执行结果写入不可变审计日志。
- **验收指标**：AI 目标方言 SQL 首次可执行成功率 > 95%；生产高危写操作 100% 经由 `ChangePlan` 校验，零绕过路径。

### 支柱四：系统范式（Headless Control Plane + Schema-First 协议）

- **M2-E（桌面壳层解耦）**：新增 `apps/desktop/task_scope.hpp`（结构化并发 `TaskScope`）与 `apps/desktop/command_registry.{hpp,cpp}`；棘轮冻结 `MainWindow` 的 `friend` 与成员数量；新面板强制采用纯 C++ `ViewModel` + 薄 Qt `Widget`。
- **M3-C（Schema-First 协议契约试点）**：新建 `schemas/rpc/`（以轻量 JSON Schema + Python 生成器起步，零重型构建依赖），构建期自动生成 C++ DTO/分发骨架、Go `web-api` DTO 与 TS `apps/web/src/types/generated.ts` + Typed Client；率先在 `database_storage_usage` 与 `change_plan` 两个新模块跑通，棘轮禁止继续手写扩充 `worker_protocol.cpp` 与 `api.ts`。
- **M4-B（`QuesailEngine` 双模部署）**：将 `QueryService`、`SemanticGraph`、`ChangePlanPipeline`、`CapabilityCatalog`、`LocalStore` 事件总线收口为 `QuesailEngine` Facade——桌面端默认进程内直连（零序列化开销），Web / CLI / MCP / Remote 通过同一套 RPC 连接常驻 Daemon；Go `web-api` 收敛为纯鉴权/多租户/工单薄网关，逐步退役重复的 `object_diff.go` 等领域实现。
- **验收指标**：Desktop / Web / CLI / MCP 四端新功能核心逻辑复用率 > 80%；协议变更收敛为改 1 份 Schema 自动生成三端代码。

### 四里程碑总表（6–8 周 / 里程碑，持续交付不中断）

| 里程碑 | 周期 | 核心交付（四大支柱联动） | 退出门禁（Definition of Done） |
| --- | --- | --- | --- |
| **M1：护栏与种子落地** | 第 1–2 月 | `TaskScope` + `CommandRegistry` 冻结 `MainWindow`；`Database::queryInterface<Trait>()` + 首批 3 Trait；`EngineRegistry` + PG 家族 JSON Manifest 试点；`SemanticGraph` Layer 1 骨架；`check-engine-switch-ratchet.py` | 现有测试全绿；`MainWindow` 不再增长；新增 1 个 PG 衍生库 ≤ 1 个文件 |
| **M2：模块化与图谱生效** | 第 3–4 月 | `quesail_core` 拆出 `quesail_dba` + `quesail_migration`；`SemanticGraph` 接入血缘/依赖/存储/脚本 4 层并切通悬停与删列影响面；`CapabilityCatalog (Action=Tool)` 上线；Schema-First 生成器在 2 个新模块跑通 | 增量编译耗时明显下降；元数据重复探测 −60%；三端 DTO 首次零手写同步 |
| **M3：AI-Native 确定性闭环** | 第 5–6 月 | `ChangePlan` 全链路（编译器验证 + 图谱影响面 + 等价性/Explain + 回滚脚本）；Agent 自动纠错闭环；`ChangePlanCard` UI；MySQL/Oracle 家族迁入 Declarative Manifest | AI 方言一次通过率 > 95%；高危写操作 100% 走 `ChangePlan`；`switch` 基线降至 < 200 |
| **M4：控制面与插件化成型** | 第 7–9 月 | `QuesailEngine` 统一控制面（In-Process / Daemon 双模）；Go `web-api` 瘦身为薄网关；重型/冲突依赖驱动迁入 Driver Host 插件；`quesail-sql` 独立版本化发布 | 冷启动 dylib 明显精简；四端共享核心 > 80%；外部插件可热插拔接入 |

### 2 周高性价比启动三件套

1. **基础设施护栏（< 800 行，零风险）**：落地 `apps/desktop/task_scope.hpp` + `include/quesail/engine_registry.hpp` + `scripts/check-engine-switch-ratchet.py`，立刻止住并发碎片与 `switch` 扩散。
2. **单个高感知闭环验证（1–2 周见效）**：串联已有 `quesail_sql` 编译器、`metadata_cache` 与 `agent_access` 风险评估，跑通 `verifyAndRepairSql()` 自动校验纠错闭环。
3. **持续按 M1 -> M4 滚动推进**：每个新增功能与衍生库优先走新底座，老模块结合需求迭代逐步迁移。

---

## 九、四大波次收官状态与实测指标（2026-12-31）

四个演进波次（Wave A–D）已在主分支逐波完成验证并合入，以下为实测前后对比：

| 波次 | 对应支柱 | 核心交付 | 提交 | 关键实测指标 |
| --- | --- | --- | --- | --- |
| **Wave A** | 支柱三（AI-Native / Verify-in-the-Loop） | Live EXPLAIN/锁风险探测（Stage 2.5）、SHA-256 哈希链不可变审计账本（`LocalStore` 500 条滚动）、`ChangePlanCard` 修复回环 UI、`ChangePlanAuditDialog`、`CommandRegistry -> CapabilityCatalog` 实时同步 | `4df94c5b8` | 6/6 CTest + 26/26 门禁通过 |
| **Wave B** | 支柱一（复杂度经济学） | 扩展 `EngineManifest` 与 `EngineDialectProfile`（新增 `nosql_extended_family.json`），`data_transfer` / `catalog_filter` / `cluster_probe` / `cluster_broadcast` 等全面表驱动化 | `1bdf13d05` | `EngineManifest` **75 引擎 / 17 家族**；`switch(driver/kind)` **246 → 144**（−41.5%，突破 `< 150` 目标）；36 份遗留文件棘轮收紧 |
| **Wave C** | 支柱四（Headless Control Plane + Schema-First） | `schemas/rpc/sql_language.json` 新增 8 个 SQL/血缘契约（总计 **15 个生成 RPC**）；拆出 `worker_sql_rpc_handlers.{hpp,cpp}` 与 `worker_sql_analysis_handlers.cpp`；Go `web-api` 委托 `engine.column_lineage`；新增 `DesktopEngineHost`（零改动 `main_window.hpp`） | `76bd7cb0c` | `worker_protocol.cpp` **6,966 → 5,291**（−1,675 行 / −24.0%）；`api.ts` **4,676 → 4,634**；`MainWindow` 冻结 `601/610` |
| **Wave D** | 支柱一 M4-A（C ABI 插件 + 进程外隔离宿主） | C ABI v1 驱动插件协议（`driver_plugin_abi.hpp`）与惰性清单发现注册表（`DriverPluginRegistry`，启动零 `dlopen`）；真实进程外隔离宿主 `quesail-driver-host` + `OutOfProcessDriverHost`（`DriverIsolationMode::OutOfProcess`）；剥离 `libodbc` 与 `libhiredis` 为按需加载插件（`QUESAIL_DYNAMIC_NATIVE_DRIVERS`） | `fdd7dd4ae` | `libquesail_core.dylib` 急切动态依赖 **28 → 26**（彻底移除 `libodbc.2.dylib` 与 `libhiredis.1.5.0.dylib`）；`Database` 虚函数锁定 `33/33`；12/12 CTest 通过 |
| **P0 CI 加固** | 跨平台符号隔离 & TSan/Clang 修复 | 动态插件桥接改为 `static` + 插件 `-fvisibility=hidden` 消除 Linux ELF 抢占死锁；插件回调前解锁并 `qScopeGuard` 引用计数钉住；`DesktopEngineHost` 使用 `QPointer` 修复 TSan UAF；`check-status-label-usage.py` 支持 `--diff HEAD~1`；`parser_symbol_index.cpp` O(N) `constexpr` 修复 Clang 18 | `c55e2ac2d` | 插件仅导出 `_quesail_driver_plugin_entry_v1`；5/5 CTest + 26/26 门禁通过 |
| **P1 动态插件收口** | 支柱一 M4-A 深度剥离 | 强制 `RTLD_LOCAL` + `pluginId` 无锁分发；剥离 PostgreSQL（`libpq`）与 MySQL（`libmysqlclient` + `libssl`/`libcrypto`）为 C ABI v1 插件；新增 `database_plugin_dispatch.{hpp,cpp}` 消除 `database.cpp` 压行胶水 | `f88d1654f` | `libquesail_core.dylib` 急切动态依赖 **28 → 22**（**零 DB 原生库、零 OpenSSL**）；`src/core/database.cpp` **2,837 → 2,048**（−789 行） |
| **P2 评测与契约瘦身** | 支柱三 Eval & 支柱四 Schema-First | 新增 42 用例 / 8 方言 `ChangePlan` 离线评测基准（`change_plan_eval_benchmark_test.cpp`）；新增 `schemas/rpc/worker_ops.json`（总计 **18 个生成 RPC**）；将 `worker_protocol.cpp` 拆出 `worker_{ops,catalog,data}_rpc_handlers.cpp` | `111510b2b` | `worker_protocol.cpp` **6,966 → 1,956**（−71.9%，远低于 `< 2,500`） |
| **CI 打包加固** | 跨平台构建 & TSan 收口 | 修复 Win7/Win11 MariaDB 漏编 `mysql.cpp` 链接错误；修复 `EditorLspSession` 退出期 TSan 竞态；macOS/Linux 打包脚本接入 `plugins/drivers` 与 `quesail-driver-host` | `e521bebe4` | `Desktop builds` 全平台打包冒烟 + `TSan` 全绿 |
| **Wave 2** | 支柱四（RPC 模块化 & 去重） | `gen-rpc-contracts.py` 自动按 700 行分片生成 `include/quesail/rpc_contracts/*_generated.hpp`；新增 `schemas/rpc/query_catalog.json`（总计 **23 个生成 RPC**）；Web/Go 复用生成契约 | `e423a8b90` | `rpc_contracts_generated.hpp` **2,292 → 96 行**（移除 allowlist）；`api.ts` **4,634 → 4,621**；`types.go` **997 → 995** |
| **Wave 3** | 支柱一 M4-A（Oracle 插件化 & DBA 拆分） | 剥离 Oracle ODPI-C 为懒加载 C ABI 插件 `quesail_driver_oracle`（隐藏 `_dpi*` 符号）；迁出 4 个零入边叶节点 DBA 文件至 `quesail_dba`；桌面设置新增驱动子进程隔离切换开关 | `3b060a282` | **5/5 动态驱动插件**均仅导出 `_quesail_driver_plugin_entry_v1`；核心库零 `dpiConn`；8 语言 100.0%（`39,630 / 39,630`） |
| **Wave 4** | 支柱三 & 支柱四（`ChangePlan` 深化 & `quesail-sql` 打包） | 新增 `change_plan_rules.{hpp,cpp}`（11 方言静态锁风险 + 逆序确定性回滚 DDL）；将已有零 Qt `quesail-sql`（`apps/sql/main.cpp`）纳入安装与 RPATH 打包；评测基准扩至 65 用例 | 本提交 | `quesail-sql` 零 Qt/零 `quesail_core` 依赖；回滚与锁风险召回率 **100%** |

---

## 十、一句话总结

Quesail 的下一阶段升维，不在于“继续堆砌更多菜单和 Pane”，而在于完成三个根本转变：

1. **从 GUI-Centric 转向 Headless Control Plane（统一大脑，多端变薄）**；
2. **从命令式孤岛工具转向 Unified Semantic Graph + Verifiable Change Pipeline（语义联动，变更可证）**；
3. **从硬编码堆引擎转向 Data-Driven Dialect Packs + Deterministic-Verified AI（复杂度降维，AI 靠编译器兜底）**。
