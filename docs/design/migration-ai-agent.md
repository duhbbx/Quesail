# 全生命周期数据库迁移 AI Agent 与共享记忆架构设计

**状态**：已评审定稿（待按阶段实施）  
**适用范围**：Quesail 跨库迁移引擎（`S1`–`S8` 全流程）与桌面迁移工作台  
**相关模块**：[`migration_task.hpp`](../../include/quesail/migration_task.hpp)、[`migration_assessment.hpp`](../../include/quesail/migration_assessment.hpp)、[`migration_engine.hpp`](../../include/quesail/migration_engine.hpp)、[`migration_ir.hpp`](../../include/quesail/migration_ir.hpp)、[`ai_completion.hpp`](../../include/quesail/ai_completion.hpp)、[`ai_rag_advisor.hpp`](../../include/quesail/ai_rag_advisor.hpp)、[`pii_masking.hpp`](../../include/quesail/pii_masking.hpp)、[`data_transfer_pane.hpp`](../../apps/desktop/data_transfer_pane.hpp)

---

## 1. 背景与架构定位

当前 Quesail 的迁移面板（`DataTransferPane`）已具备多任务管理、`S1`–`S8` 步骤链、统一迁移 IR（含 `IndexIR` 与五级 `ConversionDisposition` 分级）、断点续迁与单点「获取 AI 建议」能力；通用的 [`AiAgent`](../../include/quesail/ai_agent.hpp) 则面向“单连接交互式 SQL 问答”，其上下文（`toolMemory_` / `executionMemory_`）仅保存在单次对话内存中，不跨步骤、不跨中断重启持久化，也无法感知双端异构数据库上下文。

因此，Quesail 采用**独立封装的内部迁移专用 Agent（`MigrationAgent`）+ 任务绑定持久化共享记忆（`MigrationMemoryStore`）**架构，在复用底层模型与检索基建的前提下，为单个迁移任务提供从 `S1` 源库画像到 `S8` 总结归档的全周期协同能力。

### 1.1 组件复用与隔离边界

- **复用底层能力**：
  - [`AiCompletion`](../../include/quesail/ai_completion.hpp) 与 [`ai_profiles.hpp`](../../include/quesail/ai_profiles.hpp)：复用用户已配置的多模型协议（OpenAI / Responses / Anthropic）、流式输出、指数退避重试与 Tool Calling。
  - [`SchemaRagIndex`](../../include/quesail/ai_rag_advisor.hpp)：复用千表级倒排索引，为对象改写与依赖排查按需召回上下游表/视图/序列上下文。
  - [`MigrationIR`](../../include/quesail/migration_ir.hpp) 与 SQL 编译器前端（`quesail_sql_frontend`）：提供结构语义、五级迁移可行性分级（`Equivalent / Compatible / Degradable / Skippable / ManualRequired`）及零成本本地目标方言语法预检。
  - [`pii_masking.hpp`](../../include/quesail/pii_masking.hpp)：在用户显式开启样本排障时，对抽样字段值执行脱敏过滤。
- **独立封装能力**：
  - `MigrationAgent`：绑定 `taskId`，同时持有源库/目标库类型、版本族（[`database_types.hpp`](../../include/quesail/database_types.hpp)）、字符集、大小写与 Schema 映射、步骤状态与错误聚类结果。
  - `MigrationMemoryStore`：将任务级事实、已验证方言改写规则、历次失败重试轨迹随任务原子落盘，并在全局沉淀脱敏后的跨任务方言知识库（`L4`）。

```mermaid
flowchart TB
    UI["DataTransferPane & 右侧迁移 AI 副驾驶抽屉"] -->|"用户指令 / 开关 / 记忆编辑"| Agent["MigrationAgent (任务绑定协调器)"]
    Engine["MigrationEngine (S1-S8 确定性引擎)"] <-->|"阶段回调 / 异常聚类 / 补丁重迁"| Agent
    Compiler["MigrationIR & SQL Compiler Frontend"] -->|"IR语义 / 5级Disposition / 本地语法预检"| Agent
    Agent <-->|"读取 / 装配 / 持久化记忆"| Mem["MigrationMemoryStore"]
    Agent -->|"按需召回关联对象"| RAG["SchemaRagIndex"]
    Agent -->|"受控工具调用"| Tools["MigrationAgentTools"]
    Agent -->|"LLM 调用"| LLM["AiCompletion (复用多模型配置)"]

    subgraph SharedMemory ["共享持久化记忆体系"]
        Mem --> L1["L1 任务事实与全局决策<br/>(画像 / 映射 / 策略 / 跳过决议)"]
        Mem --> L2["L2 已验证改写经验账本<br/>(本任务验证成功的规则与锚点)"]
        Mem --> L3["L3 失败与重试轨迹<br/>(报错历史 / 已排除方案)"]
        Mem <-->|"脱敏提取与跨任务复用"| L4["L4 跨任务方言知识库<br/>(workspace/migration_kb.json)"]
    end
```

---

## 2. 核心原则与安全护栏（已确认定稿）

### 2.1 确定性引擎为主，AI 为可控协同与自愈层

1. **批量读写与基础等价转换不走 LLM**：`S5` 多线程批次读写、断点记录、普通 `CREATE TABLE` 及 IR 中判定为 `Equivalent` / `Compatible` 的对象全部由确定性 C++ 引擎执行，保证高吞吐与可重复性。
2. **尊重物理能力边界**：对于 IR 已标记为 `Skippable` 的对象（例如 SQL Server 聚集列存储索引 `COLUMNSTORE` 迁移至无等价存储的 DM8），AI 只负责在评估/报告阶段解释性能影响并建议后续索引优化方向，**绝不强行生成伪等价 DDL 或计入失败重试**。
3. **非阻塞线程模型**：遵守桌面工程规范，所有模型网络请求与数据库验证执行均在后台 Worker 线程运行，严禁阻塞 GUI 主线程；所有持久化文件禁止包含数据库密码或明文凭据。

### 2.2 介入模式分级：默认 L2 受控自动修复

任务级支持三种介入档位（任务运行前或暂停期间可随时切换），**默认开启 L2 受控自动修复**：

| 模式等级 | 模式名称 | 适用边界与行为 |
| :--- | :--- | :--- |
| **L0** | 仅分析建议（Advisory） | AI 仅输出评估解读、策略建议、SQL 草案与差异归因，不自动向目标库提交任何修改或重试。 |
| **L1** | 半自动确认（Copilot） | AI 对高风险或失败对象生成结构化补丁与聚类批处理方案，展示前后 Diff 与风险说明，用户点击“确认并重迁”后执行。 |
| **L2（默认）** | **受控自动修复（Guarded Auto-Heal）** | 对**白名单范围内的错误**且通过**静态安全守卫 + 本地语法预检**的修复方案，在单对象有界轮次内自动执行重迁并将有效规则沉淀入记忆；超出白名单或达上限仍失败的，转入待处理清单并附完整诊断与历史轨迹。 |

**L2 受控自动修复白名单与有界控制**：
- **允许自动修复的错误类别**：
  - `SYNTAX`：目标方言关键字、标识符引号、分页/序列调用、表达式括号等纯语法差异；
  - `TYPE_MISMATCH`：列数据类型或长度映射不匹配（含安全扩展精度/降级到等价宽文本类型，但禁止有损截断主键类型）；
  - `DEFAULT` 约束表达式错误（如 `GETDATE()` → `SYSDATE` / `CURRENT_TIMESTAMP`、`NEXT VALUE FOR` → `.NEXTVAL`）；
  - `ROUTINE_COMPILE`：视图/函数/存储过程/触发器的方言编译错误（需单对象独立重编且不改动源库）。
- **禁止自动执行的红线（强转 L1/人工处理）**：
  - 源库上的任何写操作（严格禁止）；
  - `DROP DATABASE`、`DROP SCHEMA`、删除或 `TRUNCATE` 非本次修复对象的表；
  - `PERMISSION`（缺权限）、`SPACE` / 连接中断 / 超时类非语法故障；
  - 已被 IR 判定为 `Skippable` 的物理存储能力差异；
  - 纯注释或无可执行 Token 的 SQL（复用 `hasExecutableSqlTokens()` 校验）。
- **有界轮次控制**：单对象单轮任务中自动修复默认最多 **2 轮**（可配置上限 1–3 轮），触发相同错误码或相同 AST 候选时立即早停（Early Stop），避免无效循环与 Token 浪费。

### 2.3 源库数据隐私与样本脱敏策略（已确认定稿）

- **默认零业务数据外发**：`MigrationAgent` 默认仅接收**元数据、对象 DDL、IR 诊断信息与目标库报错文本**，绝不自动查询或发送业务表行数据。
- **可选开启样本排查**：仅当用户在排查 `S5` 字符集截断/类型转换异常或 `S7` 抽样比对差异时，在任务设置或副驾驶抽屉中**显式勾选授权**，才允许调用 `migration_inspect_source_sample`。
- **强制脱敏与行数上限**：授权开启后单次最多拉取 **3–5 行**样本，并在 Core 层通过 [`pii_masking.hpp`](../../include/quesail/pii_masking.hpp) 对敏感列（手机号、身份证、邮箱、密钥或用户配置列）自动脱敏后再拼入上下文。

---

## 3. 共享持久化记忆体系（`MigrationMemoryStore`）

为保证迁移过程中**用户暂停、异常中断、进程退出重启、断点续迁、单对象重迁及切页复核**始终共享同一份认知状态，共享记忆采用“任务内 `L1`–`L3` 原子落盘 + 工作区全局 `L4` 脱敏知识库”的四层结构。

### 3.1 四层记忆模型

1. **`L1` 任务事实与全局决策（Task Facts & Policy Decisions）**
   - **内容**：源/目标数据库类型与版本族、字符集/排序规则差异、大小写与 Schema 映射表（例如 `sales -> testaaa`）、字段长度策略（如 `1.2x`、超长转 `TEXT/CLOB`）、用户或 pre-check 阶段确认的全局取舍（例如“所有 `COLUMNSTORE` 索引统一跳过并入报告提示”）。
   - **作用**：任务暂停两小时或重开应用后，AI 第一时间恢复全局上下文，不再给出与既定映射或策略冲突的建议。
2. **`L2` 已验证改写经验账本（Verified Rewrite Ledger）**
   - **内容**：本次任务执行中已在目标库真实执行通过（或由用户人工改写确认并执行成功）的方言转换规则，包含错误模式指纹、源片段模式、目标替换模式、成功次数、适用对象范围（全局 / 指定 Schema / 对象类型）。
   - **作用**：第一张表或第一个存储过程验证成功的写法，同一任务中后续失败对象、断点恢复后新增重迁对象都会优先复用该规律，保持全库风格一致。
3. **`L3` 失败与重试轨迹（Episodic Failure & Attempt Trail）**
   - **内容**：按 `objectKey` 索引每一次失败步骤（`S4`/`S5`/`S6`）、错误分类、目标库错误码与原始报错、已经尝试过的候选 DDL（SHA-256 指纹 + 摘要）、失败原因结论及“明确排除的错误方向”。
   - **作用**：**中断重迁/二次重试时避免死循环**——Agent 知道上一轮哪种改法已经踩坑报错，下一轮自动基于最新报错向正确方向收敛。
4. **`L4` 跨任务脱敏方言知识库（Cross-Task Dialect Knowledge Base）**
   - **存储路径**：`<dataDir>/migration_kb.json`，按 `(sourceDriver, sourceVersionFamily, targetDriver, targetVersionFamily)` 分桶索引。
   - **脱敏沉淀规则**：从 `L2` 中提取有效条目时，必须将具体业务库名、Schema 名、表名、列名、字面量常量替换为规范占位符（如 `${SCHEMA}`、`${TABLE}`、`${COL}`、`${SEQ}`），**绝不写入任何连接信息或业务标识**；用户可在知识库管理中审核、启用或删除条目。

### 3.2 持久化文件格式与原子性

- 任务级记忆文件与任务元数据同目录并列存放：`<taskDir>/<taskId>.memory.json`；
- 均采用 `QSaveFile` 原子写盘（失败不损坏原文件），任务归档（`Archived`）后默认置为只读快照，随任务删除一并清理；
- 严格禁止写入连接主机、端口、用户名、密码及业务表真实数据行。

```json
{
  "schemaVersion": 1,
  "taskId": "d8549cd5-59d9-44cf-a6ef-a26287f36e2d",
  "updatedAt": "2026-12-13T12:30:00Z",
  "autonomyMode": "guarded_auto_heal",
  "allowSampleInspect": false,
  "l1Facts": {
    "sourceDialect": "sqlserver:16",
    "targetDialect": "dameng:8",
    "schemaMappings": { "sales": "testaaa" },
    "caseSensitivity": "target_default",
    "lengthPolicy": "1.2x_auto_clob",
    "confirmedDecisions": [
      {
        "id": "dec_skip_cci",
        "scope": "index:columnstore",
        "decision": "skip_with_warning",
        "rationale": "DM8 无等效聚集列存储索引语义，且基表包含 IDENTITY 列"
      }
    ]
  },
  "l2VerifiedRules": [
    {
      "ruleId": "rule_dm8_default_seq",
      "phase": "S4",
      "errorCode": "DM_INVALID_DEFAULT",
      "sourcePattern": "DEFAULT (NEXT VALUE FOR [sales].${SEQ})",
      "targetPattern": "DEFAULT \"testaaa\".${SEQ}.NEXTVAL",
      "verifiedObjectKeys": ["table:sales:shipments"],
      "hitCount": 2
    }
  ],
  "l3Attempts": {
    "table:sales:customers": [
      {
        "attempt": 1,
        "phase": "S4",
        "errorCategory": "SYNTAX",
        "errorMessage": "对象[CREATED_AT]DEFAULT约束表达式无效",
        "triedSqlHash": "a19f...",
        "outcome": "failed",
        "rejectedHypothesis": "保留 SQL Server getdate() 括号表达式作为 DM8 DEFAULT"
      }
    ]
  }
}
```

### 3.3 Token 预算受控的上下文装配器（Context Assembler）

为防止长耗时迁移导致提示词无限膨胀，`MigrationMemoryStore::buildPromptContext(stage, objectKey, tokenBudget)` 在每次调用前按优先级装配上下文（默认总上限 `4096` tokens）：

1. **固定头部（约 800 tokens）**：当前任务阶段、双库方言/版本、Schema 映射、大小写策略与 `L1` 全局已确认决策。
2. **结构精准召回（约 1500 tokens）**：通过 `SchemaRagIndex` 检索当前对象直接引用的父表、子表、序列、视图或例程签名，而非全库 DDL。
3. **规则与轨迹检索（约 1000 tokens）**：按 `(sourceDialect, targetDialect, phase, errorCategory)` 命中 `L2` + `L4` 高置信度规则，并注入 `L3` 中该对象历次尝试与排除假设。
4. **近期事件摘要（约 700 tokens）**：折叠早先已成功对象，仅保留最近关键决策与高频错误簇统计。

---

## 4. 全生命周期（`S1`–`S8`）AI 参与矩阵

| 步骤 | 确定性引擎职责 | `MigrationAgent` 参与内容 | 记忆读写联动 |
| :--- | :--- | :--- | :--- |
| **`S1` 源库画像** | 采集对象计数、表行数/体积、LOB/无主键/循环外键清单 | 解读复杂对象组合风险（如 `IDENTITY` + 列存储 + 触发器）、评估改造工作量、生成结构化风险综述 | 写入 `L1` 源库高风险摘要与关注清单 |
| **`S2` 目标库画像** | 检测目标库/Schema 存在性、可用空间、字符集/排序规则 | 评估字符集膨胀与参数兼容性，给出目标库初始化及**字段长度倍率 / 命名大小写策略**调整建议 | 写入 `L1` 目标约束与推荐长度策略 |
| **`S3` 迁移前预检** | 运行连接、权限、容量、版本、重名、循环依赖、类型兼容性检查 | 针对阻断项/警告项生成可执行前置脚本（缺失 `GRANT`、表空间扩容、字符集注意事项）与一键采纳配置补丁 | 读取 `L4`；用户确认的处理决定写入 `L1` |
| **`S4` 对象与定义迁移** | 拓扑排序、IR 解析转换、五级 `ConversionDisposition` 分级、结构拆分 | 1. 评审执行策略（并发度、触发器迁移期禁用、外键延后）<br/>2. 对 `ManualRequired` / `Degradable` / 复杂例程生成目标 DDL、变更说明与风险提示<br/>3. 对失败对象按 L2 受控自动修复规则或模型诊断重迁 | 优先匹配 `L2`/`L4`；成功写入 `L2`，失败写入 `L3` |
| **`S5` 数据迁移** | 多线程分片读写、断点记录、限速控制 | 实时监控高频批量错误（如字段超长截断、`IDENTITY_INSERT`、`NULL`/日期精度边界），聚类归因并给出调大长度倍率/调整批次/开启列映射等恢复建议 | 写入 `L3` 数据阶段报错归因；若用户同意重配置，更新 `L1` |
| **`S6` 索引/约束/外键补全** | 按主键 → 唯一索引 → 普通索引 → 约束 → 外键顺序补建 | 诊断外键孤儿数据、索引键超长、函数索引/筛选索引方言差异，提供孤儿数据排查 SQL 或安全降级方案（用户确认或白名单内处理） | 复用 `L2`/`L4`，更新 `L2`/`L3` |
| **`S7` 迁移后校验** | 对象数核对、表 `COUNT(*)` 核对、例程编译状态、抽样比对 | 智能区分**格式级伪差异**（如 `datetime` 精度尾零 `.000000`、尾随空格）与**真实数据差异**，为真差异生成双端定位排查 SQL | 读取 `L1` 映射与规则，验证结论写入 `L1` |
| **`S8` 结果汇总与报告** | 汇总各类耗时（建构/写数/索引/外键）、空间对比、导出 PDF/Word/CSV | 生成迁移健康度总评、遗留风险清单、上线前检查项与后续索引优化建议，并直接写入报告摘要 | 冻结任务 `L1`–`L3` 快照；将高置信度通用规则脱敏沉淀入 `L4` |

---

## 5. 失败聚类诊断与有界闭环自愈流程

为了防止出现“同一种报错建 30 张表就连续调 30 次大模型”或“反复尝试同一种无效改法”，系统引入**错误签名聚类 + 本地编译器预检 + L2 有界闭环**：

```mermaid
flowchart LR
    Fail["对象失败 (S4/S5/S6)"] --> Cluster["计算错误签名并按报错特征聚类"]
    Cluster --> Eligible{"在自动修复白名单<br/>且未超上限?"}
    Eligible -->|"否: 权限/网络/空间/超轮次/<br/>Skippable 物理特性"| Queue["进入待处理清单<br/>附根因分类与人工处理建议"]
    Eligible -->|"是"| Recall["检索 L2 / L4 已验证规则<br/>并过滤 L3 已排除方案"]
    Recall -->|"命中有效规则"| Patch["直接套用规则生成候选 DDL"]
    Recall -->|"未命中"| CallLLM["MigrationAgent 诊断并生成<br/>目标 DDL + 变更说明 + 风险"]
    Patch --> Guard
    CallLLM --> Guard["静态安全守卫 + 本地 SQL 编译器预检"]
    Guard -->|"存在语法错或违背红线"| WriteL3Reject["追加到 L3 排除记录"]
    WriteL3Reject --> CheckRound1{"仍可在本轮内部修正?"}
    CheckRound1 -->|"是"| CallLLM
    CheckRound1 -->|"否"| Queue
    Guard -->|"本地预检通过"| ModeCheck{"当前任务模式?"}
    ModeCheck -->|"L0 / L1 需确认"| ConfirmUI["展示 Diff 与置信度<br/>等待用户点击确认"]
    ModeCheck -->|"L2 受控自动修复(默认)"| ExecDst["在目标库执行单对象重迁"]
    ConfirmUI --> ExecDst
    ExecDst -->|"执行成功"| PromoteL2["记录至 L2 成功经验账本<br/>提示/自动批量应用至同错误簇对象"]
    ExecDst -->|"执行失败"| WriteL3Fail["携带目标库新报错写入 L3"]
    WriteL3Fail --> CheckRound2{"重试轮次 < maxAutoRetryRounds?"}
    CheckRound2 -->|"是"| Recall
    CheckRound2 -->|"否"| Queue
```

**核心降本与防呆机制**：
1. **错误特征聚类（Error Clustering）**：对目标库错误码 + 归一化的报错模板（剔除具体对象名和行号）进行哈希分组。同一错误簇仅对“代表性样本对象”触发一次 Agent 诊断；一旦验证成功并写入 `L2`，可对同簇其余失败对象**离线规则批量改写与重试**。
2. **零成本本地前置预检**：AI 生成候选 SQL 后，先由本地 `quesail_sql_frontend` 按目标方言解析诊断，如果存在词法/语法错误直接在内存打回给 AI 自修正，不消耗真实目标库连接与一次失败提交。
3. **断点/重启记忆继承**：每次状态转换后立即原子刷盘 `L1`–`L3`；即使在第 1 轮修复后应用崩溃或用户手动暂停，下次点击“恢复迁移”或“重新迁移”时，`MigrationAgent` 直接读取已尝试历史接力执行，绝不从零重猜。

---

## 6. `MigrationAgentTools` 专用工具集

Agent 通过结构化 Tool Calling 按需取证，不一次性拉全量上下文：

| 工具类别 | 工具名称 | 能力与安全边界 |
| :--- | :--- | :--- |
| **只读感知** | `migration_get_task_summary` | 获取 `S1`/`S2` 画像摘要、双端版本、Schema 映射、`L1` 策略与当前 `S1`–`S8` 进度 |
| **只读感知** | `migration_get_object_detail` | 获取单对象的源 DDL、当前目标 DDL、`MigrationIR`、`ConversionDisposition` 及所属父对象 |
| **只读感知** | `migration_search_schema` | 通过 `SchemaRagIndex` 搜索关联表、列、主键与外键引用关系 |
| **只读感知** | `migration_query_memory` | 按层级（`L1`/`L2`/`L3`/`L4`）与错误关键词检索历史决策与已验证规则 |
| **受控采样** | `migration_inspect_source_sample` | **默认关闭**；仅用户授权开启时，查询最多 3–5 行经 PII 脱敏的样本数据 |
| **本地/目标校验** | `migration_validate_ddl_syntax` | 调用本地 `quesail_sql_frontend` 检查目标方言语法与保留字冲突（零网络/零写库开销） |
| **本地/目标校验** | `migration_dry_run_target_sql` | 在目标库执行只读探针/计划检查或受控单对象语法预检 |
| **草案与记忆输出** | `migration_propose_object_fix` | 提交结构化对象修复（`convertedCode`、`changes`、`risks`、`confidence`、可选 `reusableRule`） |
| **草案与记忆输出** | `migration_propose_strategy_patch` | 输出可一键应用的配置调整草案（长度倍率、线程数、批次大小、冲突策略、跳过指定 `Skippable` 对象） |
| **草案与记忆输出** | `migration_record_memory` | 显式记录已确认结论（`L1`）或已排除错误假设（`L3`） |

---

## 7. 桌面端 UI 交互融入（遵循 `docs/ui-conventions.md`）

在不改变现有 5 步向导主干的前提下，于 `DataTransferPane` 右侧新增可折叠的 **「迁移 AI 副驾驶」抽屉（`MigrationCopilotPanel`）**，所有按钮复用 `apps/desktop/components.hpp`，标签不使用 `…` / `...`：

1. **顶部控制与记忆透明栏**：
   - 模式切换下拉框：`受控自动修复（默认）` / `半自动确认` / `仅分析建议`；
   - 记忆胶囊指示器（如「任务记忆 14 条 · 知识库 6 条」），点击可弹出**记忆检查器**：查看、编辑、置顶或删除 `L1`–`L3` 记忆与 `L4` 规则，一切完全对用户透明可控；
   - 「允许采样排障」复选框（默认不勾选，显式提示脱敏规则与最多 5 行上限）。
2. **随 5 个页面上下文联动**：
   - **第 1 页（连接与评估）**：显示「AI 画像与预检解读」卡片，支持「应用建议配置」直接调整字段长度策略或跳过建议。
   - **第 2 页（对象与策略）**：提供「AI 策略评审」按钮，高亮循环依赖、大表拆分批次与无主键表续迁风险。
   - **第 3 页（SQL 预览与 AI）**：将原有 `requestAiSuggestion()` 统一接入 `MigrationAgent`，在建议面板中标注「已参考的记忆条款」及当前物体的 `L3` 既往尝试次数。
   - **第 4 页（执行监控）**：展示实时「AI 错误聚类与自动自愈动态」（例如“已聚类 8 项 DEFAULT 语法错误，L2 自动修复并验证成功 7 项，1 项转待处理”）。
   - **第 5 页（结果与待处理）**：增加「AI 批量修复聚类错误」与「AI 差异归因分析」（针对抽样对比差异），并在生成 PDF/Word 报告时附带 AI 健康总结章节。
3. **跨中断对话入口**：下方保留任务内追问输入框，支持随时结合共享记忆回答问题（如“断点恢复后哪些对象已自动修复”“为什么某张表建议维持跳过 CCI”）。

---

## 8. 工程落点与 Phase 1 → Phase 2 → Phase 3 分期计划

### 8.1 代码模块落点

| 模块 | 新增 / 改造文件 | 主要职责 |
| :--- | :--- | :--- |
| 记忆底座 | `include/quesail/migration_memory.hpp`、`src/core/migration_memory.cpp` | `L1`–`L4` 数据结构、`QSaveFile` 原子存取、脱敏规则抽象、Token 预算 `buildPromptContext()` |
| Agent 编排 | `include/quesail/migration_agent.hpp`、`src/core/migration_agent.cpp` | `MigrationAgent` 状态机、`MigrationAgentTools`、错误聚类器、静态守卫与有界自愈循环 |
| 引擎集成 | `include/quesail/migration_engine.hpp`、`src/core/migration_engine.cpp` | 暴露 `S4`–`S6` 聚类回调、安全单对象重迁接口与 `L2` 自动修复钩子 |
| 桌面端 UI | `apps/desktop/migration_copilot_panel.hpp/.cpp`、`apps/desktop/data_transfer_pane.cpp` | 副驾驶抽屉、记忆浏览器、`L0`/`L1`/`L2` 开关、授权样本开关、第 1–5 页联动 |
| 回归测试 | `tests/migration_v2_test.cpp`（或新增 `tests/migration_agent_test.cpp`） | 记忆持久化与中断恢复测试、安全红线拦截测试、Mock `AiCompletion` 闭环自愈测试 |

### 8.2 分期实施与验收标准

#### Phase 1：共享记忆底座 + `MigrationAgent` 核心框架 + `S4`/`S5` 失败闭环（优先落地）
- **交付内容**：
  1. 实现 `MigrationMemoryStore`（`L1`–`L3` 持久化 `<taskDir>/<taskId>.memory.json` + Context Assembler）。
  2. 实现 `MigrationAgent` 核心调度、静态守卫（红线阻断 + 本地编译器语法预检）、错误聚类去重及默认 **L2 受控自动修复**闭环（`maxAutoRetryRounds = 2`）。
  3. 在 `DataTransferPane` 新增右侧「迁移 AI 副驾驶」抽屉及记忆查看器，把第 3 页既有 `requestAiSuggestion()` 升级迁移至 `MigrationAgent`，解决单点建议孤立无记忆问题。
- **验收标准**：
  - 模拟任务在 `S4` 失败两轮后暂停、销毁任务对象并重新加载 `<taskId>.memory.json`，Agent 再次启动时能准确继承 `L1` 决策、`L2` 规则与 `L3` 已排除错误方案，不重复生成已验证失败的 SQL；
  - 静态守卫测试覆盖 100% 红线用例（纯注释、源库写入、`DROP DATABASE`、`Skippable` 对象不会被自动重迁）；
  - 通过 Mock LLM 响应验证 10 个同类错误对象只触发 1 次模型请求并通过 `L2` 规则批量修复其余对象。

#### Phase 2：全流程 `S1`–`S3` 智能评估策略 + `S7` 校验归因 + `S8` 报告增强
- **交付内容**：
  1. 接入 `S1` 源库画像风险研判、`S2` 目标库长度倍率/参数建议、`S3` 预检修复指令与「一键应用配置补丁」。
  2. 接入 `S7` 抽样比对与行数/编译核对智能归因，区分伪差异（如时间精度、尾空格）与真实差异，生成双端定位查询。
  3. `S8` 迁移健康总结与上线后索引优化建议纳入现有 PDF / Word 报告导出（无页数与水印限制）。
  4. 按默认关闭、显式勾选 + PII 脱敏策略支持 `migration_inspect_source_sample`（上限 3–5 行）。
- **验收标准**：
  - 评估建议可直接修改 `ColumnLengthPolicy` 与 `MigrationExecutionOptions` 并写入 `L1` 记忆；
  - `S7` 归因可正确识别时间微秒格式差异且支持将 AI 总结段落完整写入 PDF 与 `.docx` 报告文件。

#### Phase 3：跨任务 `L4` 方言知识库与深度自进化沉淀
- **交付内容**：
  1. 实现工作区级 `<dataDir>/migration_kb.json`（`L4`）：将高置信度的 `L2` 成功规则自动抽象占位符（完全剥离业务表名/Schema/值）后提交用户审核沉淀。
  2. 新建同方言组合迁移任务（如再次做 `SQL Server -> DM8`）时自动检索挂载 `L4` 先验知识，直接提升首次转写命中率。
  3. 增加知识库导入/导出与启用/禁用管理面板。
- **验收标准**：
  - 单元测试验证注入业务表名、敏感字面量的 `L2` 规则在写入 `L4` 后已彻底占位符脱敏；
  - 新任务在未执行任何失败重试前即可命中 `L4` 规则给出准确目标 DDL。
