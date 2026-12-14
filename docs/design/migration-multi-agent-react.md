# 跨库迁移 Multi-Agent 协作、有界 ReAct 与依赖感知架构设计文档

**版本**：V1.0  
**定位**：在 [migration-ai-agent.md](file:///Users/a9/Projects/Quesail/docs/design/migration-ai-agent.md) 的分层共享记忆（`L1`–`L4`）基础上，引入 **主从协同调度（Orchestrator + Parallel Worker）**、**拓扑依赖波次自愈**、**有界 Tool-Calling ReAct** 与 **转换-编译审查双 Agent 对抗精修（Converter + Critic）**，重点解决两类高复杂度场景：
1. **超大复杂 PL/SQL 包（`PACKAGE` / `PACKAGE BODY`）** 的语义保留改写、异常与包级共享状态对齐；
2. **几十个相互依赖或高并发存储过程/视图/表失败对象** 的并行深修与跨对象依赖自动回放。

---

## 1. 整体协同架构

```mermaid
flowchart TD
    FailQueue["未解决失败记录 (S4 / S6)"] --> Cluster["normalizeMigrationErrorSignature 报错聚类去重"]
    Cluster --> WavePlan["planDependencyAwareErrorWaves 拓扑分层波次"]
    WavePlan --> WaveLoop["按波次逐层推进 Wave 0 -> Wave N"]
    WaveLoop --> ReplayCheck{"Upstream 已愈合且本簇为 MissingDependency?"}
    ReplayCheck -- "是" --> ZeroLlmReplay["零 LLM 调用：按原 DDL 在目标库回放 (execMutex)"]
    ZeroLlmReplay -- "成功" --> MarkHealed["标记愈合并广播后续波次"]
    ZeroLlmReplay -- "触发新语法错" --> WorkerPool
    ReplayCheck -- "否" --> WorkerPool["Bounded Worker Threads (QThread, 8MB 栈, maxParallelAgents)"]
    WorkerPool --> Branch{"对象复杂度 / 类型判断"}
    Branch -- "Package / 复杂 Procedure / Function / Trigger" --> AdvLoop["Converter + Critic 双 Agent 对抗精修"]
    Branch -- "常规 Table / View / Sequence / Index" --> ReactLoop["Bounded Tool-Calling ReAct + 规则优先"]
    AdvLoop --> ExecLock["execMutex 串行目标库 DDL 执行与编译校验"]
    ReactLoop --> ExecLock
    ExecLock --> MergeMem["memoryMutex 合并 L2/L3 记忆并原子落盘"]
    MergeMem --> Broadcast["同簇兄弟对象沿用 L2 规则零成本批量修复"]
```

### 为什么不直接放任“全自由 Multi-Agent 群聊”？
数据库跨库 DDL/PL/SQL 迁移的核心指标是**确定性、安全红线和端到端耗时**，而不是开放式头脑风暴。因此本架构采用 **Orchestrator（确定性 C++ 编排器）+ 有界专业化 Sub-Agent（Tool ReAct / Converter / Critic）**：
- **控制权留在确定性编排层**：波次依赖、并发上限、LLM 调用预算（Token/Cost Cap）、安全护栏（`validateMigrationAiCandidate`）、目标库串行锁均由 C++ 代码硬性强制；
- **推理能力下沉给专门角色**：`Converter` 专注方言结构与 PL/SQL 语法改写；`Critic` 专注基于本地编译器诊断 + 真实报错/语义审查做对抗挑刺；`ReAct Tools` 专注只读按需取证。

---

## 2. 核心原理一：依赖感知拓扑波次与下游零成本回放

### 2.1 设计原理
传统单层错误列表的致命问题：若表 `sales.customers` 因 `DEFAULT (getdate())` 创建失败，下游依赖它的视图 `v_customer_orders` 和存储过程 `usp_top_customers` 会紧跟着报 `无效的表或视图名`（`MissingDependency`）。
- 若不区分因果关系直接把下游错误丢给 LLM：LLM 会误以为视图语法有问题，胡乱改写表名甚至幻觉造表；
- **改进方案（`planDependencyAwareErrorWaves`）**：
  1. **按阶段拆簇**：同一报错签名内，若成员属于不同迁移阶段（如表与视图），强制按 `migrationStageOrder()` 拆分，确保不同层级不会混在同一簇；
  2. **双来源构图**：
     - 显式静态依赖：`MigrationObjectPlan::dependsOn`；
     - 运行时报错反推：从 `MissingDependency` 报错文本中的 `[IDENT]` / `"IDENT"` / `relation ident` / `表或视图名[IDENT]` 提取缺失对象名，匹配同类任务中尚未成功创建的上游失败对象；
  3. **Kahn 拓扑分层 + 阶段兜底**：先按 `dependsOn` 进行 Kahn 入度分层得到 `Wave 0, Wave 1, ...`；同一波次内按 `migrationStageOrder`（序列/类型 → 基础表 → 索引/外键 → 视图 → 存储过程/函数/包 → 触发器）排列。若存在异常环形引用则退化回静态阶段序，绝不卡死；
  4. **下游零 LLM 回放（`enableDependencyReplay`）**：当 Wave `i` 成功修复了上游对象 `U` 后，进入 Wave `i+1` 时，若发现某个 `MissingDependency` 对象所依赖的标识符已在 `healedObjectKeys` / `healedObjectNamesLower` 中：
     - **先零模型调用直接按原目标 DDL 回放执行一次**；
     - 若通过 → 直接愈合（节省 100% Token）；
     - 若上游已通但暴露出下游本身的真语法错 → 报错立刻更新为新语法错，并无缝转入本波次 AI 修复通道。

---

## 3. 核心原理二：有界 Tool-Calling ReAct 闭环

### 3.1 从“状态机半 ReAct”升级到“原生 Tools ReAct”
Quesail 的 [ai_completion.hpp](file:///Users/a9/Projects/Quesail/include/quesail/ai_completion.hpp#L60) 与 [ai_protocol.cpp](file:///Users/a9/Projects/Quesail/src/core/ai_protocol.cpp#L124) 已经原生打通了 OpenAI Chat Completions / Responses API / Anthropic Messages 三套协议的 `tools` 定义下发与 `tool_calls` 响应回传。`runMigrationReActLoop()` 基于此提供**有界只读取证闭环**：

| 工具名 | 能力与职责 | 安全边界 |
| :--- | :--- | :--- |
| `migration_get_object_detail` | 查询指定对象的源 DDL、当前目标 DDL、`ConversionDisposition`、依赖与参考列表 | 只读内存，不连库 |
| `migration_search_schema` | 按关键词检索关联表结构与字段类型映射（`SchemaRagIndex` 风格） | 只读内存，限制 Top 8 匹配 |
| `migration_query_memory` | 检索 `L1` 决策、`L2` 已验证规则、`L3` 失败排除假设与 `L4` 知识库 | 只读，继承 `sanitize` 脱敏 |
| `migration_validate_ddl_syntax` | 调用 `validateMigrationAiCandidate()`（静态红线 + `quesail_sql_frontend` 本地编译器语法检查） | **零写库开销，直接拦截危险/语法错方案** |
| `migration_inspect_package_outline` | 解析大型 PL/SQL 包的 Spec、包级类型/游标/全局符号表与子程序清单 | 只读 CPU 计算 |
| `migration_inspect_source_sample` | 抽取源库样本 | **默认拒绝**：仅当 `allowSampleInspect == true` 且硬封顶 `<= 5` 行 + PII 脱敏 |

### 3.2 有界约束（避免失控与 Token 爆炸）
- **最大工具步数硬上限**：`maxToolSteps`（默认 `6`，最大 `10`），超步自动收敛为最后诊断总结，禁止无限 ReAct；
- **重复工具调用拦截**：记录 `(toolName, canonicalArgs)` 集合，防止模型陷入“反复用完全相同参数查同一张表”的死循环；
- **工具输出预算裁剪**：每次工具返回 JSON 截断保护（单次 `<= 6000` 字符），不把全库 DDL 塞爆上下文；
- **严格读写分离**：工具集**不提供任何写目标库的 `execute_ddl` 工具**，所有真实 DDL 落库必须回到 C++ 侧统一过静态守卫 + `execMutex` 串行锁。

---

## 4. 核心原理三：超大 PL/SQL 包拆解与双 Agent 对抗精修（Converter + Critic）

### 4.1 为什么单个模型一次改写超大 PL/SQL 包容易失败？
超过百行、含多个存储过程/函数、自定义 `TYPE ... IS TABLE OF`、包级游标和 `PRAGMA` 的 Oracle `PACKAGE` / `PACKAGE BODY`，直接整段丢给单次 LLM 请求通常会出现三个问题：
1. **符号上下文丢失**：Body 里的内部函数调用 Package Spec 里声明的异常、记录类型或包级变量，截断后出现签名/类型漂移；
2. **输出截断或半成品**：单次响应输出过长导致末尾缺少 `END <pkg_name>;`；
3. **缺少独立编译审查视角**：同一个角色既写又自检，极易放过隐蔽语义陷阱（例如把 T-SQL `@var` 漏改、在触发器里写了 `COMMIT`、或者遗漏达梦/PG 方言不兼容系统包调用）。

### 4.2 双 Agent 对抗闭环（Converter + Critic）

```mermaid
sequenceDiagram
    participant P as "decomposePlSqlPackage 拆解器"
    participant C as "Converter Agent (ReAct/LLM)"
    participant K as "Critic Agent (编译器+语义规则+可选LLM)"
    participant DB as "Target DB (execMutex)"

    P->>C: "传入 Spec 共享符号表 + 子程序清单 + L1-L4 记忆"
    loop "第 round = 1 .. maxAdversarialRounds (上限 2-3 轮)"
        C->>K: "产出 candidateDdl + 变更说明 + 可选 reusable_rule"
        K->>K: "1. 静态红线 & quesail_sql_frontend 语法预检"
        K->>DB: "2. 可选真实目标库编译探针 (execMutex)"
        K->>K: "3. 方言语义审查 (区分 Blocker vs Warning)"
        alt "无 Blocker 且目标编译通过"
            K-->>C: "APPROVED -> 收敛结束并沉淀 L2 规则"
        else "存在 Blocker 缺陷"
            K-->>C: "REVISE -> 回传精确 Blocker 清单 + 编译行号报错"
        end
    end
```

1. **PL/SQL 结构化拆解（`decomposePlSqlPackage`）**：
   - 自动提取 `PACKAGE` Spec、Body 头部、共享符号摘要（`TYPE` / `SUBTYPE` / `CURSOR` / `EXCEPTION` / 包级变量）以及每个顶层 `PROCEDURE` / `FUNCTION` 的源码区间与签名；
   - 优先保留包级共享符号上下文，再指导 Converter/ReAct 按需聚焦具体子程序边界，避免“盲改全局类型导致连锁失效”。
2. **Critic 的双重接地（Grounded Critic）**：
   - 绝不使用“纯靠嘴评论”的无依据 Critic；
   - 每一轮评审强制绑定：**静态安全护栏 + 本地 `quesail_sql_frontend` AST/词法语法检查 + 目标方言语义规则扫描 + 可选目标库真实编译结果（`SingleObjectExecutionResult`）**，只在真需要时叠加远端 Critic 模型审查高阶逻辑语义。
3. **收敛与防震荡机制（Anti-Oscillation Guardrails）**：
   - **Blocker / Warning 分级**：仅 `blockerIssues`（语法错、未转换源方言关键字、触发器内事务语句、目标库编译报错、安全护栏违规）会驱动下一轮重写；可读性/性能类 `warningIssues` 只展示给用户，**绝不触发反复微调死循环**；
   - **候选哈希震荡检测**：若第 `r` 轮产出的 `candidateDdl` 与前几轮的规范化 SHA-256 哈希完全重复，立即置位 `stoppedByOscillation = true` 并终止对抗；
   - **最优历史回溯（Best-So-Far Selection）**：若达到最大轮次（默认 2 轮）仍未零 Blocker 通过，返回**分数最高且通过安全守卫**的最佳候选供人工在预览区微调，而不是盲目取最后一轮劣化结果。

---

## 5. 核心原理四：并行深修多 Agent 协作模式（几十个存储过程场景）

### 5.1 为什么不能“多线程直接并发建库 + 并发写 memory.json”？
若简单给 30 个失败存储过程开 30 个线程“各跑各的”，在数据库与工程层面一定会踩四大雷：
1. **目标库数据字典锁 / 死锁（Catalog Lock Contention）**：多连接同时在 Oracle / 达梦 / PostgreSQL 执行 `CREATE OR REPLACE PROCEDURE`、`ALTER TABLE` 或交叉引用的包编译，极易触发 `ORA-04021`（timeout waiting to lock object）或 `AccessExclusiveLock` 死锁；
2. **`QSaveFile` 与内存数据结构竞争**：多线程同时向 `<taskId>.memory.json` 写 `L2`/`L3` 会引发文件句柄抢占与规则覆盖丢失；
3. **重复烧钱（Cluster Bypass）**：如果 30 个失败对象里有 25 个其实是同一类 `DEFAULT (getdate())` 报错，直接并发 25 个 Agent 等于浪费 25 倍成本和触发 API `429 Rate Limit`；
4. **线程栈溢出风险**：每个跑 `quesail_sql_frontend` SQL 编译预检的线程若使用 macOS 默认辅线程栈（仅 512 KB），在深层嵌套 PL/SQL 表达式下会发生栈溢出崩溃。

### 5.2 本系统的工程解法：**推理并行 + 执行串行 + 记忆合并 + 预算封顶**
- **Step 1：先聚类 + 先拓扑，再并发**：100 个同类报错对象只派出 **1 个** 代表 Worker，成功后立刻经 `L2` 规则批量修复其余 99 个对象；
- **Step 2：有界 Worker 线程池（`maxParallelAgents` 默认 3，上限 6）**：
  - 所有 Worker 线程强制显式设置 `thread->setStackSize(quesail::sql::compiler::workerStackBytes)`（8 MB 栈）；
  - Worker 在无锁并行阶段**只做耗时的远端 LLM / ReAct / Converter+Critic 推理与本地纯内存编译器检查**（使用只读任务记忆快照，不共享可变对象）；
- **Step 3：两把极短临界区互斥锁**：
  - `execMutex`：串行化目标数据库真实 DDL 执行与编译探针，彻底消除目录死锁与单连接并发线程安全问题；
  - `memoryMutex`：串行将成功促进的 `L2` 规则、新 `L3` 尝试记录写回共享 `MigrationTaskMemory` 并原子持久化到 `<taskId>.memory.json`，随后同一波次其他 Worker 能立刻命中最新 `L2` 经验；
- **Step 4：全局预算与取消安全**：
  - 通过 `std::atomic<int> llmCallsUsed` 硬控总模型请求数（`maxTotalLlmCalls` 默认 `40`），触顶立即止损并把剩余对象优雅转入待处理队列；
  - 每个波次结束必须 `thread->wait()` 汇合后再开启下一依赖波次，确保对象析构与任务取消零悬挂线程。

---

## 6. 落地开发必须注意的 8 个关键工程边界（CheckList）

| 风险点 | 潜在后果 | 本系统采用的控制措施 |
| :--- | :--- | :--- |
| **1. 目录锁与驱动线程冲突** | 多线程复用同一个 DB Session 或并发编译依赖包导致死锁/崩溃 | `execMutex` 串行化目标库真实执行；纯内存静态护栏与词法语法预检无锁并行 |
| **2. 辅线程栈大小不足** | macOS 下 `QThread` 默认 512KB 栈解析嵌套 PL/SQL 递归溢出 | 所有工作线程统一配置 `quesail::sql::compiler::workerStackBytes`（8 MB） |
| **3. 共享记忆竞态覆盖** | 并行 Worker 并发 `saveMigrationMemory()` 互相覆盖 `L2`/`L3` | Worker 只读快照推理，`memoryMutex` 串行合并与原子落盘 |
| **4. Critic 过度挑刺不收敛** | Critic 每轮提出不同风格建议导致 LLM 互搏震荡 | Critic 严格区分 `blocker` vs `warning`，哈希查重防震荡，轮次硬上限 `maxAdversarialRounds <= 3` |
| **5. 依赖未先修而盲修下游** | 下游视图因上游表失败报错，AI 改写出错愈合无望 | `planDependencyAwareErrorWaves()` 拓扑分层，先修上游表再 **0 LLM 成本**自动重放下游 |
| **6. 错误聚类失效导致 429 风暴** | 几十个同报错存储过程齐发模型请求触发限流 | 聚类去重在前、同簇代表制 + 有界并发（`1..6`）+ `maxTotalLlmCalls` 全局熔断 |
| **7. ReAct 工具泄密/越权写库** | AI 自行调用写库或泄露生产明文行数据 | ReAct 工具全只读+零直接写库工具；源库抽样默认关闭，仅授权后封顶 5 行 + PII 脱敏 |
| **8. 超大包截断丢符号** | 忽略 Package Spec 自定义类型导致 Body 修复签名漂移 | `decomposePlSqlPackage()` 抽取 Spec/共享符号摘要/子程序边界并随上下文携带 |
