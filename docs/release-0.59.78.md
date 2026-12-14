# Quesail 0.59.78

## Multi-Agent 协作、有界 ReAct 与依赖感知迁移自愈架构

- **设计文档**：新增 [migration-multi-agent-react.md](design/migration-multi-agent-react.md)，系统阐述拓扑波次调度、有界 Tool-Calling ReAct、超大 PL/SQL 包拆解与 `Converter + Critic` 对抗精修、有界并行深修池与 8 大工程边界。
- **依赖感知拓扑波次与零成本下游回放**：新增 `planDependencyAwareErrorWaves()`，依据 `dependsOn`、报错缺失对象名解析与 7 阶段权重对失败簇分波次排列；前置表/序列愈合后自动**零 LLM 调用**回放下游 `MissingDependency` 视图/例程。
- **原生有界 Tool-Calling ReAct 闭环**：基于 `AiCompletion::send(..., tools)` 新增 `makeBlockingRemoteToolAiInvoker()`、`migrationAgentToolDefinitions()`、`executeMigrationReActTool()` 与 `runMigrationReActLoop()`，开放 6 个只读/本地编译器检查工具并强制步数上限、参数去重与 6000 字符截断保护。
- **超大 PL/SQL 包拆解与 `Converter + Critic` 双 Agent 对抗精修**：新增 `decomposePlSqlPackage()`、`reviewMigrationCandidateAsCritic()` 与 `runAdversarialPackageOrRoutineMigration()`，按 `blocker` / `warning` 分级评审（绝不为风格偏好死循环），结合哈希防震荡早停与最优历史回溯；并在页面 3 工具栏新增「AI 对抗精修」入口。
- **有界并行深修池与线程安全控制**：新增 `runMultiAgentParallelRepair()`，按误差聚类先去重再分配至 1–6 个 8 MB 栈工作线程并行推理，同时通过 `execMutex` 串行化目标库真实 DDL 执行、通过 `memoryMutex` 合并 `L2`/`L3` 共享记忆与原子落盘，并通过 `maxTotalLlmCalls` 硬控总体调用预算；副驾驶面板同步支持配置并发 Agent 数与对抗精修开关。
- **测试覆盖**：在 [tests/migration_agent_test.cpp](tests/migration_agent_test.cpp)（`quesail-migration-agent`）新增 5 项测试（合计 21 项），全面覆盖依赖波次与零成本回放、ReAct 工具闭环与脱敏拒访、`PACKAGE` 拆解+对抗精修+防震荡、多线程并发执行串行锁与预算熔断以及桌面端控件集成。
