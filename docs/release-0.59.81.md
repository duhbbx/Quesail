# Quesail 0.59.81

## 任务列表状态同步、AI 前置等价转换与跨方言过程体大小写对齐

- **修复任务列表状态与统计冻结问题**：保持 `currentTask_.taskId` 在对象扫描、`startMigration()` 与返回任务列表（`showTaskList()`）全程一致，避免被随机扫描 UUID 覆盖或重载旧快照；标题重名时自动去重容错，实时同步状态、更新时间、总体进度百分比（含失败数）以及已迁移对象/行数统计。
- **高风险对象 AI 前置等价转换（转警告放行）与状态留痕**：
  - Page 3 工具栏新增「AI 预转换需人工对象」，同时在配置了远程 AI 且处于受控自动模式下开始迁移时自动对 `ManualRequired` 存储过程/触发器/视图前置执行 `preConvertManualObjectsWithAi()`（Converter + Critic + 本地编译器预检），通过预检即降级为橙色警告并直接执行。
  - 修复多语句 `CREATE TYPE ...; / CREATE PROCEDURE ...` 脚本被 `validateMigrationAiCandidate()` 与 `splitExecutableStatements()` 误判或残留 `/` 行报错的问题。
  - 若 AI 修复多轮后仍需微调，同步保留最佳候选 DDL（`bestCandidateDdls`）与 AI 干预状态说明（`aiStatusByObjectKey`）至报告与异常修复队列。
- **跨方言例程/视图语句体标识符大小写与引号对齐**：新增 `alignBodyIdentifiersToTargetCase()` 词法重写器，按 `IdentifierCasePolicy` 对目标 Schema 限定引用、视图/表对象名及列/投影别名精准补齐引号与大小写（解决达梦 `Preserve` 模式下 `FROM "testaaa".v_customer_orders` 未加引号被折叠为大写报错的问题）。
- **回归测试**：在 `tests/migration_v2_test.cpp` 与 `tests/migration_agent_test.cpp` 新增 3 项测试覆盖任务列表状态持久化、达梦过程体大小写对齐与 `/` 拆分、以及 AI 前置预转换与最佳候选保留。
